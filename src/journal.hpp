#pragma once
#include <atomic>
#include <cstdint>
#include <deque>
#include <functional>
#include <json-c/json.h>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
namespace logs {
struct Entry {
  uint64_t id = 0, timestamp_us = 0;
  int priority = 6;
  std::string app, unit, pid, host, payload, cursor;
  size_t bytes() const;
};
std::optional<Entry> parse(std::string const &line);
class Store {
  mutable std::mutex mutex_;
  std::deque<Entry> entries_;
  size_t capacity_, bytes_limit_, bytes_ = 0;
  uint64_t sequence_ = 0, dropped_ = 0;
  std::atomic<uint64_t> revision_{0};
  std::function<void()> wake_;
  std::string epoch_, state_ = "starting", detail_;

public:
  explicit Store(size_t capacity = 0, size_t bytes_limit = 0,
                 std::function<void()> wake = {});
  uint64_t revision() const noexcept { return revision_.load(); }
  void push(Entry e);
  void status(std::string state, std::string detail = {});
  std::string page(uint64_t after, size_t limit,
                   std::string const &epoch) const;
};
class Collector {
  Store &store_;
  size_t history_;
  std::string executable_;
  std::jthread worker_;
  void run(std::stop_token stop);

public:
  Collector(Store &store, size_t history = SIZE_MAX,
            std::string executable = "journalctl");
  ~Collector();
  void stop();
};
} // namespace logs
