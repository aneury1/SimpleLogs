#include "live.hpp"
#include <cassert>
#include <iostream>
#include <poll.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <vector>
int main() {
  int fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
  assert(fd >= 0);
  logs::Store store(0, 0, [&] {
    uint64_t one = 1;
    assert(write(fd, &one, sizeof(one)) == sizeof(one));
  });
  using Message = std::pair<int, std::string>;
  std::vector<Message> messages;
  logs::LiveHub hub(store, "test-secret", [&](int id, std::string const &msg) {
    messages.emplace_back(id, msg);
    return true;
  });
  auto push = [&](std::string text) {
    logs::Entry e;
    e.payload = std::move(text);
    e.app = "test";
    e.timestamp_us = 1;
    store.push(std::move(e));
  };
  hub.message(1, "subscribe invalid 0 initial");
  assert(messages.back().second.find("rejected") != std::string::npos);
  messages.clear();
  hub.message(2, "subscribe test-secret 0 initial");
  hub.tick();
  assert(messages.size() == 1 && messages.back().first == 2);
  auto initial = messages.back().second;
  hub.message(2, "ack");
  messages.clear();
  hub.tick();
  assert(messages.empty());
  push("hello");
  pollfd p{fd, POLLIN, 0};
  assert(poll(&p, 1, 0) == 1);
  uint64_t count;
  assert(read(fd, &count, sizeof(count)) == sizeof(count));
  hub.tick();
  assert(messages.size() == 1 &&
         messages.back().second.find("hello") != std::string::npos);
  assert(messages.back().second.find("\"id\":1") != std::string::npos);
  push("next");
  hub.tick();
  assert(messages.size() == 1);
  hub.message(2, "ack");
  hub.tick();
  assert(messages.size() == 2 &&
         messages.back().second.find("next") != std::string::npos);
  assert(messages.back().second.find("hello") == std::string::npos);
  auto *j = json_tokener_parse(messages.back().second.c_str());
  json_object *value = nullptr;
  assert(json_object_object_get_ex(j, "epoch", &value));
  std::string epoch = json_object_get_string(value);
  json_object_put(j);
  hub.close(2);
  messages.clear();
  push("while disconnected");
  hub.message(3, "subscribe test-secret 2 " + epoch);
  hub.tick();
  assert(messages.size() == 1 &&
         messages.back().second.find("while disconnected") !=
             std::string::npos);
  assert(messages.back().second.find("hello") == std::string::npos);
  hub.message(3, "ack");
  messages.clear();
  hub.message(4, "subscribe test-secret 3 stale-epoch");
  hub.tick();
  assert(std::any_of(messages.begin(), messages.end(), [](auto const &m) {
    return m.first == 4 && m.second.find("\"reset\":true") != std::string::npos;
  }));
  hub.close(4);
  messages.clear();
  // A record larger than the upstream frame limit is transferred losslessly in
  // chunks.
  push(std::string(1300000, 'x') + "THE END");
  std::string decoded;
  bool final = false;
  while (!final) {
    size_t before = messages.size();
    hub.tick();
    assert(messages.size() == before + 1);
    auto *part = json_tokener_parse(messages.back().second.c_str());
    json_object *chunk = nullptr, *end = nullptr;
    assert(json_object_object_get_ex(part, "chunk", &chunk) &&
           json_object_object_get_ex(part, "final", &end));
    std::string encoded = json_object_get_string(chunk);
    std::string bytes(encoded.size(), '\0');
    int n =
        EVP_DecodeBlock(reinterpret_cast<unsigned char *>(bytes.data()),
                        reinterpret_cast<const unsigned char *>(encoded.data()),
                        encoded.size());
    assert(n >= 0);
    if (encoded.ends_with("=="))
      n -= 2;
    else if (encoded.ends_with("="))
      --n;
    bytes.resize(n);
    decoded += bytes;
    final = json_object_get_boolean(end);
    json_object_put(part);
    hub.message(3, "ack");
  }
  assert(decoded.find(std::string(1300000, 'x') + "THE END") !=
         std::string::npos);
  close(fd);
  std::cout << "Live hub: eventfd wake, authenticated subscription, immediate "
               "dispatch, ACK backpressure, reconnect, epoch reset and large "
               "record chunking passed\n";
}
