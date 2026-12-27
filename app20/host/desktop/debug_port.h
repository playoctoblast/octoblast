// app20/host/desktop/debug_port.h -- the app's automation port (track A): 127.0.0.1 TCP, one request line, one
// JSON reply line (the transport of wp2/src/debug_net, POSIX and Winsock, with a clean stop).
//
// Requests are queued; the MAIN thread takes them once per frame and answers them (some later: `shot` replies after
// the picture is written). A request line is either JSON {"cmd":"state", ...} or a plain verb line ("host",
// "ui lan", "shot room"). The verbs are documented in host_loop.h.
//
// This is the UI-mode port of the one binary (BLT2_APP_DEBUG_PORT / --debug-port). The real session keeps its own
// runner debug port (SessionConfig::debug_port, BLT2_RUNNER_DEBUG_PORT) for the CLI-mode tools, so the two never
// share a socket.
#pragma once

#include <atomic>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace blt2::host {

class DebugPort {
 public:
  struct Request {
    std::string line;
    std::promise<std::string> reply;
    bool answered = false;
    ~Request() { answer("{\"ok\":false,\"error\":\"dropped\"}"); }   // never a broken promise in the client thread
    void answer(const std::string& json) {
      if (answered) return;
      answered = true;
      reply.set_value(json);
    }
  };

  ~DebugPort() { stop(); }
  bool start(int port, std::string* error);   // binds 127.0.0.1:port only
  void stop();                                // closes every socket, joins the threads
  int port() const { return port_; }
  std::vector<std::shared_ptr<Request>> take();

 private:
  void listen_loop();
  void client_loop(intptr_t sock);
  intptr_t listen_ = -1;
  int port_ = 0;
  std::atomic<bool> stop_{false};
  std::thread listener_;
  std::mutex mu_;
  std::vector<std::shared_ptr<Request>> queue_;
  std::vector<std::thread> clients_;
  std::vector<intptr_t> client_socks_;
};

}  // namespace blt2::host
