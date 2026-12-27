// app20/lansrv/tests/chan_exchange.h -- SEC-2: a test client for the B2L/3 lobby channel (POSIX sockets). One request
// line on one connection, as an app's first contact sends it: KEYQ, HS1, REQ. Returns the response line with its
// newline, "ERR n" for a channel refusal, "" when the server closed without an answer.
#pragma once

#if !defined(_WIN32)
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include <algorithm>
#include <string>

#include "app/lobby_chan.h"

namespace lansrv_test {

namespace lc = blt2::app::lchan;

inline bool chan_read_frame(int s, uint8_t* kind, std::string* body) {
  std::string h;
  char b[4096];
  while (h.size() < lc::kHdr) {
    const ssize_t n = ::recv(s, b, lc::kHdr - h.size(), 0);
    if (n <= 0) return false;
    h.append(b, static_cast<size_t>(n));
  }
  size_t len = 0;
  if (!lc::parse_header(reinterpret_cast<const uint8_t*>(h.data()), h.size(), kind, &len)) return false;
  body->clear();
  while (body->size() < len) {
    const ssize_t n = ::recv(s, b, std::min(sizeof b, len - body->size()), 0);
    if (n <= 0) return false;
    body->append(b, static_cast<size_t>(n));
  }
  return true;
}

// SEC-2: one request line through B2L/3 on one connection (KEYQ, HS1, REQ, as a first contact of the app does): the
// response line with its newline, "ERR n" for a channel refusal, "" when the server closed without an answer.
inline std::string chan_exchange(uint16_t port, const std::string& line) {
  int s = ::socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in a{};
  a.sin_family = AF_INET;
  a.sin_port = htons(port);
  a.sin_addr.s_addr = htonl(0x7F000001);
  timeval tv{3, 0};
  setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  if (::connect(s, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) {
    ::close(s);
    return "CONNECT FAILED";
  }
  std::string out;
  uint8_t kind = 0;
  std::string body;
  const std::string text = !line.empty() && line.back() == '\n' ? line.substr(0, line.size() - 1) : line;
  const std::string keyq = lc::frame(lc::kKeyq, "");
  ::send(s, keyq.data(), keyq.size(), 0);
  lc::Key32 pub{}, eph{};
  lc::ClientHs hs;
  lc::ClientSession cs;
  std::string hs1, req;
  uint64_t ctr = 0;
  if (!chan_read_frame(s, &kind, &body) || kind != lc::kKeys || body.size() < 33) goto done;
  std::copy(body.begin() + 1, body.begin() + 33, pub.begin());
  if (!lc::random_bytes(eph.data(), eph.size()) || !lc::client_hs1(pub, eph, &hs1, &hs)) goto done;
  hs1 = lc::frame(lc::kHs1, hs1);
  ::send(s, hs1.data(), hs1.size(), 0);
  if (!chan_read_frame(s, &kind, &body)) goto done;
  if (kind == lc::kErr) {
    out = "ERR " + std::to_string(body.empty() ? 0 : uint8_t(body[0]));
    goto done;
  }
  if (kind != lc::kHs2 || !lc::client_hs2(hs, body, &cs)) goto done;
  if (!lc::seal_request(cs, text, &req, &ctr)) {
    // too large for a request frame: announce it anyway (the server refuses by the header)
    req = lc::header(lc::kReq, 65535) + std::string(65535, '\0');
  }
  ::send(s, req.data(), req.size(), 0);
  if (!chan_read_frame(s, &kind, &body)) goto done;
  if (kind == lc::kErr) {
    out = "ERR " + std::to_string(body.empty() ? 0 : uint8_t(body[0]));
  } else if (kind == lc::kResp) {
    std::string plain;
    if (lc::open_response(cs, ctr, body, &plain)) out = plain + "\n";
  }
done:
  ::close(s);
  return out;
}

}  // namespace lansrv_test
#endif
