#include "journal.hpp"
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <unistd.h>
using namespace logs;
void check(bool v, const char *s) {
  if (!v)
    throw std::runtime_error(s);
}
int main() {
  try {
    auto e = parse(
        R"({"__REALTIME_TIMESTAMP":"1760000000123456","__CURSOR":"a","SYSLOG_IDENTIFIER":"motor","_SYSTEMD_UNIT":"motor.service","PRIORITY":"3","MESSAGE":"ERROR \"quoted\"\nsecond"})");
    check(e.has_value(), "parse");
    check(e->app == "motor" && e->priority == 3 &&
              e->payload.find('\n') != std::string::npos,
          "fields");
    check(!parse("invalid"), "invalid json");
    check(!parse("{}"), "missing timestamp");
    auto b = parse(
        R"({"__REALTIME_TIMESTAMP":"1","__CURSOR":"b","_COMM":"kernel","MESSAGE":[65,0,255]})");
    check(b && b->payload == "A\\x00\\xFF", "binary payload");
    Store s(2);
    s.push(*e);
    s.push(*e);
    s.push(*b);
    auto page = s.page(0, 1, "");
    check(page.find("\"next\":2") != std::string::npos &&
              page.find("\"more\":true") != std::string::npos,
          "pagination");
    s.push(*e);
    check(s.page(1, 10, "").find("\"gap\":true") != std::string::npos, "gap");
    check(s.page(4, 10, "old").find("\"reset\":true") != std::string::npos,
          "epoch");
    Store tiny(10, 1);
    tiny.push(*e);
    check(tiny.page(0, 10, "").find("\"retained\":0") != std::string::npos,
          "memory bound");
    // Default retention is unlimited, including records older than the former
    // 2,000-entry history.
    Store full;
    for (int i = 0; i < 51000; ++i)
      full.push(*e);
    check(full.page(0, 1, "").find("\"first\":1") != std::string::npos,
          "all history retained");
    check(full.page(50999, 10, "").find("\"next\":51000") != std::string::npos,
          "large incremental page");
    auto long_payload = std::string(40000, 'x');
    auto long_record = parse(
        "{\"__REALTIME_TIMESTAMP\":\"3\",\"__CURSOR\":\"c\",\"MESSAGE\":\"" +
        long_payload + "\"}");
    check(long_record && long_record->payload == long_payload,
          "long payload not truncated");
    auto path = std::filesystem::temp_directory_path() /
                ("simplelogs-test-" + std::to_string(getpid()));
    {
      std::ofstream f(path);
      f << "#!/bin/sh\ncase \"$*\" in *after-cursor*) printf '%s\\n' "
           "'{\"__REALTIME_TIMESTAMP\":\"2\",\"__CURSOR\":\"two\",\"MESSAGE\":"
           "\"second\"}'; exec sleep 30;; *--lines=all*) printf '%s\\n' "
           "'{\"__REALTIME_TIMESTAMP\":\"1\",\"__CURSOR\":\"one\",\"MESSAGE\":"
           "\"first\"}';; *) exit 5;; esac\n";
    }
    std::filesystem::permissions(path, std::filesystem::perms::owner_all);
    Store stream;
    {
      Collector c(stream, SIZE_MAX, path.string());
      for (int i = 0;
           i < 60 && stream.page(0, 10, "").find("second") == std::string::npos;
           ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
      check(stream.page(0, 10, "").find("second") != std::string::npos,
            "restart from cursor");
      c.stop();
    }
    std::filesystem::remove(path);
    std::cout << "All core tests passed\n";
    return 0;
  } catch (std::exception const &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
