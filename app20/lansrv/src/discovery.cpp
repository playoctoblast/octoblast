// app20/lansrv/src/discovery.cpp -- see discovery.h (port of net/blt2-net/src/discovery.rs).
#include "discovery.h"

#include <cctype>
#include <cstring>

#include "lobby.h"  // utf8_valid, NET_PROTO

namespace lansrv {

namespace {
const char* const MAGIC = "BLT2_DISCOVER_V1";
const char* const MAGIC_V2 = "BLT2_DISCOVER_V2";

std::string trim_ws(const std::string& s) {
  // str::trim; a probe is ASCII, and any other whitespace makes the compare below fail in both versions
  size_t a = 0, b = s.size();
  auto ws = [](unsigned char c) { return c == ' ' || (c >= 0x09 && c <= 0x0D); };
  while (a < b && ws(static_cast<unsigned char>(s[a]))) ++a;
  while (b > a && ws(static_cast<unsigned char>(s[b - 1]))) --b;
  return s.substr(a, b - a);
}
}  // namespace

bool is_discovery(const uint8_t* data, size_t n) {
  static const char P[] = "BLT2_DISCOVER";
  return n >= sizeof(P) - 1 && std::memcmp(data, P, sizeof(P) - 1) == 0;
}

Discovery::Discovery(std::string ip, uint16_t p) : advertise_ip(std::move(ip)), port(p), limit_(1024, 5.0, 5.0) {}

std::optional<std::string> Discovery::handle(uint64_t now, Ip4 src, const uint8_t* data, size_t n, size_t rooms) {
  if (!ip4_is_private(src) || !limit_.allow(now, src)) {
    ++refused;
    return std::nullopt;
  }
  const std::string raw(reinterpret_cast<const char*>(data), n);
  if (!utf8_valid(raw)) return std::nullopt;
  const std::string text = trim_ws(raw);
  if (text == MAGIC) {
    ++replies;
    return "BLT2_SERVER=" + advertise_ip + ":" + std::to_string(port);
  }
  if (text.compare(0, std::strlen(MAGIC_V2), MAGIC_V2) == 0) {
    const std::string rest = trim_ws(text.substr(std::strlen(MAGIC_V2)));
    std::string nonce;
    for (unsigned char c : rest) {
      if (nonce.size() >= 16) break;
      if (std::isalnum(c) && c < 0x80) nonce.push_back(static_cast<char>(c));
    }
    ++replies;
    return "{\"v\":2,\"nonce\":\"" + nonce + "\",\"lobby\":" + std::to_string(port) + ",\"relay\":" + std::to_string(port) +
           ",\"proto\":" + std::to_string(NET_PROTO) + ",\"mode\":\"lan\",\"rooms\":" + std::to_string(rooms) + "}";
  }
  return std::nullopt;
}

}  // namespace lansrv
