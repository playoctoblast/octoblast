// app20/host/switch/ldn/ldn_host.cpp -- see ldn_host.h.
#include "ldn_host.h"

#include <chrono>
#include <cstdio>

#include "ldn_discovery.h"   // advert_room_of

namespace blt2::switch_host::ldn {

LdnHost::LdnHost(Link& link, int proto, const ClassPrefix& cls, ClientFactory make_client, std::function<void()> thread_start,
                 int period_ms)
    : link_(link), proto_(proto), cls_(cls), make_client_(std::move(make_client)), thread_start_(std::move(thread_start)),
      period_ms_(period_ms) {}

LdnHost::~LdnHost() { stop_pump(); }

std::vector<uint8_t> LdnHost::advert_for(int lobby_port, const std::vector<app::RoomSummary>& rooms, int* dropped) const {
  Advert a;
  a.proto = proto_;
  a.class_prefix = cls_;
  a.lobby_port = static_cast<uint16_t>(lobby_port);
  for (const app::RoomSummary& r : rooms) a.rooms.push_back(advert_room_of(r));
  return encode_advert(a, dropped);
}

bool LdnHost::open(int lobby_port, std::string* ip, std::string* error) {
  stop_pump();   // a pump of an earlier server (it may have ended by itself)
  uint32_t a = 0;
  std::string err;
  if (!link_.host_open(advert_for(lobby_port, {}), &a, &err)) {
    if (error) *error = err;
    return false;
  }
  if (ip) *ip = ip_str(a);
  return true;
}

void LdnHost::started(int lobby_port, std::function<bool()> running) {
  stop_pump();
  {
    std::lock_guard<std::mutex> g(mu_);
    stop_ = false;
  }
  th_ = std::thread([this, lobby_port, running = std::move(running)]() { pump(lobby_port, running); });
}

void LdnHost::closed() {
  stop_pump();
  link_.host_close();
}

void LdnHost::stop_pump() {
  {
    std::lock_guard<std::mutex> g(mu_);
    stop_ = true;
  }
  cv_.notify_all();
  if (th_.joinable()) {
    if (th_.get_id() == std::this_thread::get_id()) th_.detach();   // never: the pump does not call back into us
    else th_.join();
  }
}

void LdnHost::pump(int port, std::function<bool()> running) {
  if (thread_start_) thread_start_();
  std::unique_ptr<app::LobbyClient> client = make_client_ ? make_client_() : app::make_tcp_lobby_client();
  const std::string addr = "127.0.0.1:" + std::to_string(port);
  std::vector<uint8_t> last;
  int wait_ms = 150;   // the first look right after the app's CreateRoom, then every period
  uint64_t fails = 0;
  for (;;) {
    {
      std::unique_lock<std::mutex> lk(mu_);
      if (cv_.wait_for(lk, std::chrono::milliseconds(wait_ms), [&] { return stop_; })) return;
    }
    wait_ms = period_ms_;
    if (running && !running()) {
      link_.log("host: the in-process server has stopped (idle exit): closing the network");
      link_.host_close();
      return;
    }
    app::ClientRequest req;
    req.kind = app::ClientRequest::Kind::ListRooms;
    const app::LobbyResult r = client->request_timeout(addr, port, req, 0, 800);
    if (!r.ok || r.response.kind != app::ServerResponse::Kind::RoomList) {
      if (++fails == 1 || fails % 30 == 0) {
        link_.log("host: the own server's room list failed (" + r.error.message + "); the advert stays as it was");
      }
      continue;
    }
    int dropped = 0;
    std::vector<uint8_t> bytes = advert_for(port, r.response.rooms, &dropped);
    if (bytes != last) {
      std::string rooms;
      for (const app::RoomSummary& s : r.response.rooms) {
        char b[160];
        std::snprintf(b, sizeof b, "%s%s \"%s\" %d/%d%s", rooms.empty() ? "" : ", ", s.room_id.c_str(), s.room_name.c_str(),
                      s.player_count, s.max_players, s.in_game ? " in game" : "");
        rooms += b;
      }
      char b[96];
      std::snprintf(b, sizeof b, " (%zu bytes%s)", bytes.size(), dropped ? ", rooms left out" : "");
      link_.log("host: advertise " + std::to_string(r.response.rooms.size()) + " room(s)" + (rooms.empty() ? "" : ": ") + rooms + b);
      last = bytes;
    }
    link_.host_advert(bytes);
  }
}

}  // namespace blt2::switch_host::ldn
