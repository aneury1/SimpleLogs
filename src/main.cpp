#include "journal.hpp"
#include "live.hpp"
#include "ui.hpp"
#include <cerrno>
#include <charconv>
#include <cstdlib>
#include <iostream>
#include <memory>
#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/rand.h>
#include <pthread.h>
#include <signal.h>
#include <simple_server/websocket/simple_server_websocket_connection.h>
#include <sstream>
#include <strings.h>
#include <sys/eventfd.h>
#include <unistd.h>
#include <vector>
namespace http = simple_server::http;
namespace ws = simple_server::websocket;
namespace {
int wake_fd = -1;
}
int simplelogs_wake_fd() noexcept { return wake_fd; }
void wake_stream() noexcept {
  uint64_t one = 1;
  while (write(wake_fd, &one, sizeof(one)) < 0 && errno == EINTR) {
  }
}
std::string stream_token() {
  unsigned char bytes[32];
  if (RAND_bytes(bytes, sizeof(bytes)) != 1)
    throw std::runtime_error("Cannot generate stream token");
  std::string out;
  const char *hex = "0123456789abcdef";
  for (auto b : bytes) {
    out += hex[b >> 4];
    out += hex[b & 15];
  }
  return out;
}
uint64_t number(std::string const &s) {
  uint64_t v = 0;
  auto [p, e] = std::from_chars(s.data(), s.data() + s.size(), v);
  if (e != std::errc{} || p != s.data() + s.size())
    throw std::invalid_argument("invalid number: " + s);
  return v;
}
http::Response *
response(std::string body, std::string type = "text/plain; charset=utf-8",
         http::http_response_code code = http::http_response_code::OK) {
  auto *r = new http::Response;
  r->status_code = code;
  r->body = std::move(body);
  r->headers["Content-Type"] = std::move(type);
  r->headers["Cache-Control"] = "no-store";
  r->headers["X-Content-Type-Options"] = "nosniff";
  r->headers["Referrer-Policy"] = "no-referrer";
  r->headers["X-Frame-Options"] = "DENY";
  r->headers["Content-Security-Policy"] =
      "default-src 'none'; script-src 'unsafe-inline'; style-src "
      "'unsafe-inline'; connect-src 'self'; img-src 'self' data:; base-uri "
      "'none'; frame-ancestors 'none'";
  return r;
}
std::string basic(std::string const &raw) {
  std::string out(4 * ((raw.size() + 2) / 3) + 1, '\0');
  auto n = EVP_EncodeBlock(reinterpret_cast<unsigned char *>(out.data()),
                           reinterpret_cast<const unsigned char *>(raw.data()),
                           static_cast<int>(raw.size()));
  out.resize(n);
  return "Basic " + out;
}
int main(int argc, char **argv) {
  try {
    if (argc < 2 || std::string(argv[1]) == "--help") {
      std::cout
          << "Usage: simplelogs PORT [--history all|N] [--capacity N] "
             "[--memory-mb N] (0 = unlimited capacity/memory)\nOptional auth: "
             "SIMPLELOGS_PASSWORD (user: logs, or SIMPLELOGS_USER).\n";
      return argc < 2 ? 1 : 0;
    }
    auto port = number(argv[1]);
    if (port < 1 || port > 65535)
      throw std::invalid_argument("port must be 1..65535");
    size_t history = SIZE_MAX, capacity = 0, mb = 0;
    for (int i = 2; i < argc; i += 2) {
      if (i + 1 >= argc)
        throw std::invalid_argument("missing option value");
      std::string a = argv[i];
      if (a == "--history" && std::string(argv[i + 1]) == "all") {
        history = SIZE_MAX;
        continue;
      }
      auto v = number(argv[i + 1]);
      if (a == "--history" && v <= SIZE_MAX)
        history = v;
      else if (a == "--capacity" && v <= SIZE_MAX)
        capacity = v;
      else if (a == "--memory-mb" && v <= SIZE_MAX / 1024 / 1024)
        mb = v;
      else
        throw std::invalid_argument("invalid option: " + a);
    }
    std::string auth;
    if (auto *pw = getenv("SIMPLELOGS_PASSWORD"); pw && *pw) {
      std::string user =
          getenv("SIMPLELOGS_USER") ? getenv("SIMPLELOGS_USER") : "logs";
      if (user.empty() || user.find(':') != user.npos ||
          user.size() + std::string(pw).size() > 4096)
        throw std::invalid_argument("invalid auth configuration");
      auth = basic(user + ":" + pw);
    } else
      std::cerr << "WARNING: no authentication; restrict access to a trusted "
                   "network.\n";
    sigset_t signals;
    sigemptyset(&signals);
    sigaddset(&signals, SIGINT);
    sigaddset(&signals, SIGTERM);
    pthread_sigmask(SIG_BLOCK, &signals, nullptr);
    wake_fd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    if (wake_fd < 0)
      throw std::runtime_error("Unable to create journal eventfd");
    auto store =
        std::make_shared<logs::Store>(capacity, mb * 1024 * 1024, wake_stream);
    auto token = stream_token();
    std::unique_ptr<ws::websocket_server> server;
    logs::LiveHub hub(*store, token, [&](int fd, std::string const &msg) {
      return server->send_message(fd, msg);
    });
    // Destroy the server (and join its event loop) before the hub on
    // exceptions.
    struct StopServer {
      std::unique_ptr<ws::websocket_server> &s;
      ~StopServer() {
        if (s) {
          s->stop();
          s->wait();
        }
      }
    } guard{server};
    server = std::make_unique<ws::websocket_server>();
    auto protect = [auth](http::Request *req) -> http::Response * {
      if (!auth.empty()) {
        bool ok = false;
        for (auto const &[k, v] : req->headers)
          if (strcasecmp(k.c_str(), "Authorization") == 0 &&
              v.size() == auth.size() &&
              CRYPTO_memcmp(v.data(), auth.data(), auth.size()) == 0)
            ok = true;
        if (!ok) {
          auto *r = response("Authentication required", "text/plain",
                             http::http_response_code::Unauthorized);
          r->headers["WWW-Authenticate"] =
              "Basic realm=\"SimpleLogs\", charset=\"UTF-8\"";
          return r;
        }
      }
      if (req->method != "GET" && req->method != "HEAD")
        return response("Method not allowed", "text/plain",
                        http::http_response_code::MethodNotAllowed);
      return nullptr;
    };
    server->set_websocket_path("/ws/logs");
    server->on_message([&](ws::websocket_message msg) {
      if (msg.type_of_message == 1)
        hub.message(msg.connection, msg.toString());
    });
    server->on_close([&](int fd) { hub.close(fd); });
    server->on_tick([&] { hub.tick(); });
    server->add_route_handler(
        "/api/stream-token", [protect, token](http::Request *r) {
          if (auto *e = protect(r))
            return e;
          return response("{\"token\":\"" + token + "\"}",
                          "application/json; charset=utf-8");
        });
    server->add_route_handler("/", [protect](http::Request *r) {
      if (auto *e = protect(r))
        return e;
      return response(std::string(logs::ui), "text/html; charset=utf-8");
    });
    auto logs_handler = [store, protect](http::Request *r) {
      if (auto *e = protect(r))
        return e;
      try {
        auto &p = r->query_params;
        auto after = p.count("after") ? number(p.at("after")) : 0;
        auto limit = p.count("limit") ? number(p.at("limit")) : 500;
        std::string epoch = p.count("epoch") ? p.at("epoch") : "";
        return response(
            store->page(after, std::min<uint64_t>(limit, 100), epoch),
            "application/json; charset=utf-8");
      } catch (std::exception const &e) {
        return response(std::string("Invalid log request: ") + e.what(),
                        "text/plain", http::http_response_code::BadRequest);
      }
    };
    server->add_route_handler("/api/logs", logs_handler);
    server->add_route_handler(
        "/api/health", [store, protect](http::Request *r) {
          if (auto *e = protect(r))
            return e;
          return response(store->page(UINT64_MAX, 1, ""),
                          "application/json; charset=utf-8");
        });
    server->start(static_cast<uint16_t>(port), "0.0.0.0");
    std::cout << "SimpleLogs: http://127.0.0.1:" << port
              << " (0.0.0.0), WebSocket /ws/logs\n"
              << std::flush;
    logs::Collector collector(*store, history);
    int sig = 0;
    sigwait(&signals, &sig);
    collector.stop();
    server->stop();
    server->wait();
    close(wake_fd);
    wake_fd = -1;
    return 0;
  } catch (std::exception const &e) {
    std::cerr << "simplelogs: " << e.what() << '\n';
    return 1;
  }
}
