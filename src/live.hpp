#pragma once
#include "journal.hpp"
#include <algorithm>
#include <charconv>
#include <chrono>
#include <memory>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <unordered_map>
namespace logs {
// All Hub methods run on the WebSocket event-loop thread. Store is thread-safe.
// Acknowledgments bound each connection to one in-flight frame. No collector
// waits for a browser; the retained journal is the source of truth for
// catch-up.
class LiveHub {
  using Clock = std::chrono::steady_clock;
  struct Client {
    uint64_t after = 0, generation = 0;
    std::string epoch, page;
    size_t offset = 0;
    bool pending = false, first = true, more = false;
    Clock::time_point sent{};
  };
  Store &store_;
  std::string token_;
  std::function<bool(int, const std::string &)> send_;
  std::unordered_map<int, Client> clients_;
  static std::string b64(std::string_view input) {
    std::string out(4 * ((input.size() + 2) / 3) + 1, '\0');
    int n =
        EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()),
                        reinterpret_cast<const unsigned char *>(input.data()),
                        static_cast<int>(input.size()));
    out.resize(n);
    return out;
  }
  void frame(int id, Client &c) {
    constexpr size_t chunk = 192 * 1024;
    std::string text;
    if (c.offset == 0 && c.page.size() <= chunk) {
      text = std::move(c.page);
      c.page.clear();
    } else {
      auto n = std::min(chunk, c.page.size() - c.offset);
      text = "{\"chunk\":\"" +
             b64(std::string_view(c.page).substr(c.offset, n)) +
             "\",\"final\":";
      c.offset += n;
      bool final = c.offset == c.page.size();
      text += final ? "true}" : "false}";
      if (final) {
        c.page.clear();
        c.offset = 0;
      }
    }
    if (!send_(id, text))
      throw std::runtime_error("WebSocket send rejected");
    c.pending = true;
    c.sent = Clock::now();
  }

public:
  LiveHub(Store &store, std::string token,
          std::function<bool(int, const std::string &)> send)
      : store_(store), token_(std::move(token)), send_(std::move(send)) {}
  void close(int id) { clients_.erase(id); }
  void message(int id, std::string const &msg) {
    if (msg == "ack") {
      if (auto it = clients_.find(id); it != clients_.end())
        it->second.pending = false;
      return;
    }
    std::istringstream input(msg);
    std::string verb, token, after, epoch, extra;
    if (msg.size() > 256 || !(input >> verb >> token >> after >> epoch) ||
        (input >> extra) || verb != "subscribe" ||
        token.size() != token_.size() ||
        CRYPTO_memcmp(token.data(), token_.data(), token_.size()) != 0) {
      // No journal data may be sent until the protected HTTP token is
      // presented.
      close(id);
      send_(id, "{\"error\":\"Subscription rejected\"}");
      return;
    }
    uint64_t n = 0;
    auto [p, ec] =
        std::from_chars(after.data(), after.data() + after.size(), n);
    if (ec != std::errc{} || p != after.data() + after.size() ||
        epoch.size() > 64 || clients_.count(id)) {
      close(id);
      send_(id, "{\"error\":\"Invalid subscription\"}");
      return;
    }
    Client c;
    c.after = n;
    c.epoch = epoch == "initial" ? "" : epoch;
    clients_.emplace(id, std::move(c));
  }
  void tick() {
    auto now = Clock::now();
    for (auto it = clients_.begin(); it != clients_.end();) {
      auto &[id, c] = *it;
      try {
        if (c.pending) {
          if (now - c.sent > std::chrono::seconds(30)) {
            it = clients_.erase(it);
            continue;
          }
        } else if (!c.page.empty())
          frame(id, c);
        else {
          auto gen = store_.revision();
          if (c.first || c.more || gen != c.generation ||
              now - c.sent >= std::chrono::seconds(10)) {
            c.page = store_.page(c.after, 1000, c.epoch);
            std::unique_ptr<json_object, decltype(&json_object_put)> j(
                json_tokener_parse(c.page.c_str()), json_object_put);
            json_object *next = nullptr, *epoch = nullptr, *more = nullptr;
            if (!j || !json_object_object_get_ex(j.get(), "next", &next) ||
                !json_object_object_get_ex(j.get(), "epoch", &epoch) ||
                !json_object_object_get_ex(j.get(), "more", &more))
              throw std::runtime_error("Invalid journal page");
            c.after = json_object_get_uint64(next);
            c.epoch = json_object_get_string(epoch);
            c.more = json_object_get_boolean(more);
            c.generation = gen;
            c.first = false;
            frame(id, c);
          }
        }
        ++it;
      } catch (...) {
        send_(id, "{\"error\":\"Stream interrupted; reconnect\"}");
        it = clients_.erase(it);
      }
    }
  }
};
} // namespace logs
