#include "journal.hpp"
#include <algorithm>
#include <cerrno>
#include <charconv>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <memory>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>
extern char **environ;
using namespace std::chrono_literals;
namespace logs {
namespace {
using Json = std::unique_ptr<json_object, decltype(&json_object_put)>;
Json own(json_object *j) { return Json(j, json_object_put); }
std::string value(json_object *obj, const char *key) {
  json_object *v = nullptr;
  if (!json_object_object_get_ex(obj, key, &v) || !v)
    return {};
  if (json_object_is_type(v, json_type_string))
    return {json_object_get_string(v),
            static_cast<size_t>(json_object_get_string_len(v))};
  if (json_object_is_type(v, json_type_array)) {
    std::string out;
    for (size_t i = 0; i < json_object_array_length(v); ++i) {
      auto *item = json_object_array_get_idx(v, i);
      if (json_object_is_type(item, json_type_int)) {
        auto n = json_object_get_int(item);
        if (n < 0 || n > 255)
          return "[invalid binary field]";
        if (n >= 32 && n < 127)
          out += static_cast<char>(n);
        else {
          const char *h = "0123456789ABCDEF";
          out += "\\x";
          out += h[n >> 4];
          out += h[n & 15];
        }
      } else if (json_object_is_type(item, json_type_string)) {
        if (!out.empty())
          out += " | ";
        out += json_object_get_string(item);
      }
    }
    return out;
  }
  if (json_object_is_type(v, json_type_int))
    return json_object_get_string(v);
  return {};
}
uint64_t number(std::string const &s, uint64_t fallback = 0) {
  uint64_t n;
  auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), n);
  return e == std::errc{} && p == s.data() + s.size() ? n : fallback;
}
void put(json_object *j, const char *k, std::string const &s) {
  json_object_object_add(
      j, k, json_object_new_string_len(s.data(), static_cast<int>(s.size())));
}
void put(json_object *j, const char *k, uint64_t n) {
  json_object_object_add(j, k, json_object_new_uint64(n));
}
void flag(json_object *j, const char *k, bool b) {
  json_object_object_add(j, k, json_object_new_boolean(b));
}

} // namespace
size_t Entry::bytes() const {
  return sizeof(Entry) + app.size() + unit.size() + pid.size() + host.size() +
         payload.size() + cursor.size();
}
std::optional<Entry> parse(std::string const &line) {
  auto j = own(json_tokener_parse(line.c_str()));
  if (!j || !json_object_is_type(j.get(), json_type_object))
    return {};
  Entry e;
  e.timestamp_us = number(value(j.get(), "__REALTIME_TIMESTAMP"));
  e.cursor = value(j.get(), "__CURSOR");
  if (!e.timestamp_us || e.cursor.empty())
    return {};
  e.unit = value(j.get(), "_SYSTEMD_UNIT");
  if (e.unit.empty())
    e.unit = value(j.get(), "_SYSTEMD_USER_UNIT");
  e.app = value(j.get(), "SYSLOG_IDENTIFIER");
  if (e.app.empty())
    e.app = value(j.get(), "_COMM");
  if (e.app.empty())
    e.app = e.unit;
  if (e.app.empty())
    e.app = "unknown";
  e.pid = value(j.get(), "_PID");
  e.host = value(j.get(), "_HOSTNAME");
  e.payload = value(j.get(), "MESSAGE");
  e.priority = static_cast<int>(
      std::min<uint64_t>(7, number(value(j.get(), "PRIORITY"), 6)));
  return e;
}
Store::Store(size_t capacity, size_t bytes_limit, std::function<void()> wake)
    : capacity_(capacity), bytes_limit_(bytes_limit), wake_(std::move(wake)),
      epoch_(std::to_string(
                 std::chrono::system_clock::now().time_since_epoch().count()) +
             "-" + std::to_string(getpid())) {}
void Store::push(Entry e) {
  {
    std::lock_guard lock(mutex_);
    e.id = ++sequence_;
    bytes_ += e.bytes();
    entries_.push_back(std::move(e));
    while ((capacity_ && entries_.size() > capacity_) ||
           (bytes_limit_ && bytes_ > bytes_limit_)) {
      bytes_ -= entries_.front().bytes();
      entries_.pop_front();
      ++dropped_;
    }
    ++revision_;
  }
  if (wake_)
    wake_();
}
void Store::status(std::string state, std::string detail) {
  {
    std::lock_guard lock(mutex_);
    if (state_ == state && detail_ == detail)
      return;
    state_ = std::move(state);
    detail_ = std::move(detail);
    ++revision_;
  }
  if (wake_)
    wake_();
}
std::string Store::page(uint64_t after, size_t limit,
                        std::string const &epoch) const {
  auto root = own(json_object_new_object());
  auto *list = json_object_new_array();
  json_object_object_add(root.get(), "entries", list);
  std::vector<Entry> page;
  {
    std::lock_guard lock(mutex_);
    bool reset = !epoch.empty() && epoch != epoch_;
    if (reset || after > sequence_) {
      reset = true;
      after = 0;
    }
    uint64_t first = entries_.empty() ? sequence_ + 1 : entries_.front().id;
    bool gap = after > 0 && after < first - 1;
    put(root.get(), "epoch", epoch_);
    put(root.get(), "first", first);
    put(root.get(), "last", sequence_);
    put(root.get(), "retained", entries_.size());
    put(root.get(), "dropped", dropped_);
    put(root.get(), "state", state_);
    put(root.get(), "detail", detail_);
    flag(root.get(), "gap", gap);
    flag(root.get(), "reset", reset);
    uint64_t next = std::max(after, first - 1);
    size_t bytes = 0;
    for (size_t i = static_cast<size_t>(next - (first - 1));
         i < entries_.size(); ++i) {
      auto const &e = entries_[i];
      if (page.size() >= std::clamp<size_t>(limit, 1, 1000) ||
          (!page.empty() && bytes + e.bytes() > 1024 * 1024))
        break;
      page.push_back(e);
      bytes += e.bytes();
      next = e.id;
    }
    put(root.get(), "next", next);
    flag(root.get(), "more", next < sequence_);
  }
  for (auto const &e : page) {
    auto *j = json_object_new_object();
    put(j, "id", e.id);
    put(j, "timestamp_us", e.timestamp_us);
    put(j, "priority", static_cast<uint64_t>(e.priority));
    put(j, "app", e.app);
    put(j, "unit", e.unit);
    put(j, "pid", e.pid);
    put(j, "host", e.host);
    put(j, "payload", e.payload);
    json_object_array_add(list, j);
  }
  return json_object_to_json_string_ext(root.get(), JSON_C_TO_STRING_PLAIN);
}
Collector::Collector(Store &s, size_t history, std::string executable)
    : store_(s), history_(history), executable_(std::move(executable)),
      worker_([this](std::stop_token st) { run(st); }) {}
Collector::~Collector() { stop(); }
void Collector::stop() {
  worker_.request_stop();
  if (worker_.joinable())
    worker_.join();
}
void Collector::run(std::stop_token stop) {
  std::string cursor;
  unsigned failures = 0;
  while (!stop.stop_requested()) {
    int fd[2];
    if (pipe2(fd, O_CLOEXEC) != 0) {
      store_.status("retrying", strerror(errno));
      std::this_thread::sleep_for(1s);
      continue;
    }
    int errfd[2];
    if (pipe2(errfd, O_CLOEXEC) != 0) {
      close(fd[0]);
      close(fd[1]);
      store_.status("retrying", strerror(errno));
      std::this_thread::sleep_for(1s);
      continue;
    }
    std::vector<std::string> args = {executable_, "--follow", "--no-pager",
                                     "--output=json", "--all"};
    if (cursor.empty()) {
      args.emplace_back(history_ == SIZE_MAX
                            ? "--lines=all"
                            : "--lines=" + std::to_string(history_));
    } else {
      args.emplace_back("--after-cursor=" + cursor);
      args.emplace_back("--lines=all");
    }
    std::vector<char *> argv;
    for (auto &a : args)
      argv.push_back(a.data());
    argv.push_back(nullptr);
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, fd[1], STDOUT_FILENO);
    posix_spawn_file_actions_addclose(&actions, fd[0]);
    posix_spawn_file_actions_addclose(&actions, fd[1]);
    posix_spawn_file_actions_adddup2(&actions, errfd[1], STDERR_FILENO);
    posix_spawn_file_actions_addclose(&actions, errfd[0]);
    posix_spawn_file_actions_addclose(&actions, errfd[1]);
    posix_spawnattr_t attr;
    posix_spawnattr_init(&attr);
    sigset_t empty;
    sigemptyset(&empty);
    posix_spawnattr_setsigmask(&attr, &empty);
    posix_spawnattr_setflags(&attr, POSIX_SPAWN_SETSIGMASK);
    pid_t child;
    int rc = posix_spawnp(&child, executable_.c_str(), &actions, &attr,
                          argv.data(), environ);
    posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&actions);
    close(fd[1]);
    close(errfd[1]);
    if (rc) {
      close(fd[0]);
      close(errfd[0]);
      store_.status("retrying", strerror(rc));
    } else {
      store_.status("following");
      std::string line, diagnostic;
      bool received = false;
      char buf[8192];
      bool stderr_open = true;
      while (!stop.stop_requested()) {
        pollfd p[2] = {{fd[0], POLLIN, 0},
                       {stderr_open ? errfd[0] : -1, POLLIN, 0}};
        int r = poll(p, 2, 250);
        if (r < 0 && errno == EINTR)
          continue;
        if (r < 0)
          break;
        if (!r)
          continue;
        if (p[1].revents) {
          auto n = read(errfd[0], buf, sizeof(buf));
          if (n > 0) {
            diagnostic.append(buf, static_cast<size_t>(n));
            if (diagnostic.size() > 8192)
              diagnostic.erase(0, diagnostic.size() - 8192);
            store_.status("following", diagnostic);
          } else if (n == 0)
            stderr_open = false;
        }
        if (!p[0].revents)
          continue;
        auto n = read(fd[0], buf, sizeof(buf));
        if (n < 0 && errno == EINTR)
          continue;
        if (n <= 0)
          break;
        for (ssize_t i = 0; i < n; ++i) {
          char c = buf[i];
          if (c == '\n') {
            if (auto e = parse(line)) {
              if (e->cursor != cursor) {
                cursor = e->cursor;
                store_.push(std::move(*e));
              }
              received = true;
            } else if (!line.empty()) {
              store_.status(
                  "following",
                  "Invalid journal JSON record; check journalctl output");
            }
            line.clear();
          } else
            line += c;
        }
      }
      close(fd[0]);
      close(errfd[0]);
      kill(child, SIGTERM);
      int status = 0;
      bool reaped = false;
      for (int i = 0; i < 10; ++i) {
        auto w = waitpid(child, &status, WNOHANG);
        if (w == child || (w < 0 && errno == ECHILD)) {
          reaped = true;
          break;
        }
        std::this_thread::sleep_for(50ms);
      }
      if (!reaped) {
        kill(child, SIGKILL);
        while (waitpid(child, &status, 0) < 0 && errno == EINTR) {
        }
      }
      if (stop.stop_requested())
        break;
      if (received)
        failures = 0;
      else
        ++failures;
      if (failures >= 3 && !cursor.empty()) {
        cursor.clear();
        failures = 0;
        store_.status(
            "retrying",
            "Cursor reset after repeated journal failures; history may repeat");
      } else
        store_.status("retrying",
                      diagnostic.empty()
                          ? "journalctl exited; check journal permissions"
                          : diagnostic);
    }
    for (int i = 0; i < 10 && !stop.stop_requested(); ++i)
      std::this_thread::sleep_for(100ms);
  }
  store_.status("stopped");
}
} // namespace logs
