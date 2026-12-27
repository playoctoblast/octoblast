// app20/host/windows/own_key_win.cpp -- [3.7 Z-ANAHTAR] Windows: the key in Credential Manager, the request with WinHTTP (host/desktop/own_key_host.h).
//
// Credential Manager keeps a generic credential encrypted for this Windows user on this computer (CRED_PERSIST_LOCAL_MACHINE: it does not roam). It
// belongs to the user, not to the program's file, so an update of the app keeps it. The player can see and remove it in Windows' own list.
//
// WinHTTP: the system checks the certificate, TLS 1.2 or newer, no redirect is followed, no cookies, no automatic sign-in. The calls are asynchronous
// so that a cancel ends them at once.
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef UNICODE
#define UNICODE
#endif
#include <windows.h>
#include <wincred.h>
#include <winhttp.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <mutex>

#include "host/desktop/own_key_host.h"

#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 0x00000800
#endif
#ifndef WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3
#define WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3 0x00002000
#endif
#ifndef WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY
#define WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY 4
#endif

namespace blt2::host {

namespace {

using Reply = app::OwnKeyReply;

std::wstring wide(const std::string& s) {
  const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), nullptr, 0);
  std::wstring w(size_t(std::max(n, 0)), L'\0');
  if (n > 0) MultiByteToWideChar(CP_UTF8, 0, s.data(), int(s.size()), &w[0], n);
  return w;
}
std::string narrow(const std::wstring& w) {   // header values: ASCII
  std::string s;
  for (wchar_t c : w) s += c > 0 && c < 127 ? char(c) : '?';
  return s;
}

// One call's state. The callback runs on WinHTTP's threads and only notes what came; it lives until the request handle's HANDLE_CLOSING
struct Wire {
  HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr), closed = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  std::mutex mu;
  DWORD what = 0, error = 0, size = 0;
  bool sending = false;     // the connection stands and the request goes out
  ~Wire() {
    CloseHandle(ev);
    CloseHandle(closed);
  }
};

void CALLBACK on_wire(HINTERNET, DWORD_PTR ctx, DWORD status, LPVOID info, DWORD len) {
  Wire* w = reinterpret_cast<Wire*>(ctx);
  if (w == nullptr) return;
  if (status == WINHTTP_CALLBACK_STATUS_HANDLE_CLOSING) {
    SetEvent(w->closed);
    return;
  }
  std::lock_guard<std::mutex> g(w->mu);
  switch (status) {
    case WINHTTP_CALLBACK_STATUS_SENDING_REQUEST: w->sending = true; return;
    case WINHTTP_CALLBACK_STATUS_REQUEST_ERROR: w->error = static_cast<WINHTTP_ASYNC_RESULT*>(info)->dwError; break;
    case WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE:
    case WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE: break;
    case WINHTTP_CALLBACK_STATUS_READ_COMPLETE: w->size = len; break;
    default: return;
  }
  w->what = status;
  SetEvent(w->ev);
}

struct Handle {
  HINTERNET h = nullptr;
  explicit Handle(HINTERNET x) : h(x) {}
  ~Handle() {
    if (h != nullptr) WinHttpCloseHandle(h);
  }
  Handle(const Handle&) = delete;
  Handle& operator=(const Handle&) = delete;
};

std::string header(HINTERNET r, const wchar_t* name) {
  wchar_t b[64];
  DWORD n = sizeof b - sizeof(wchar_t);
  if (!WinHttpQueryHeaders(r, WINHTTP_QUERY_CUSTOM, name, b, &n, WINHTTP_NO_HEADER_INDEX)) return {};
  return narrow(std::wstring(b, n / sizeof(wchar_t)));
}

class WinOwnKey final : public app::OwnKeyHost {
 public:
  Kept load(const std::string& scope, std::string* key) override {
    PCREDENTIALW c = nullptr;
    if (!CredReadW(name(scope).c_str(), CRED_TYPE_GENERIC, 0, &c)) {
      const DWORD e = GetLastError();
      if (e == ERROR_NOT_FOUND) return Kept::None;
      std::fprintf(stderr, "[own_key] credential: read %lu\n", static_cast<unsigned long>(e));
      return Kept::Error;
    }
    key->assign(reinterpret_cast<const char*>(c->CredentialBlob), c->CredentialBlobSize);
    SecureZeroMemory(c->CredentialBlob, c->CredentialBlobSize);
    CredFree(c);
    return Kept::Here;
  }
  bool save(const std::string& scope, const std::string& key) override {
    std::wstring target = name(scope), user = L"claude-api-key";
    std::string blob = key;
    CREDENTIALW c{};
    c.Type = CRED_TYPE_GENERIC;
    c.TargetName = &target[0];
    c.UserName = &user[0];
    c.CredentialBlob = reinterpret_cast<LPBYTE>(&blob[0]);
    c.CredentialBlobSize = DWORD(blob.size());
    c.Persist = CRED_PERSIST_LOCAL_MACHINE;
    const BOOL ok = CredWriteW(&c, 0);
    if (!ok) std::fprintf(stderr, "[own_key] credential: write %lu\n", static_cast<unsigned long>(GetLastError()));
    SecureZeroMemory(&blob[0], blob.size());
    return ok != 0;
  }
  bool erase(const std::string& scope) override {
    if (CredDeleteW(name(scope).c_str(), CRED_TYPE_GENERIC, 0)) return true;
    return GetLastError() == ERROR_NOT_FOUND;
  }
  std::string clipboard() override { return own_key_clipboard(); }
  std::string istem() override { return own_key_istem(); }

  Reply call(const app::OwnKeyAsk& ask, const std::string& key, const std::atomic<bool>& cancel) override {
    Reply r;
    const std::string api = own_key_api();
    const size_t sep = api.find("://");
    if (sep == std::string::npos) return r;
    const bool secure = api.compare(0, sep, "https") == 0;
    std::string host = api.substr(sep + 3);
    INTERNET_PORT port = secure ? 443 : 80;
    if (const size_t c = host.find(':'); c != std::string::npos) {
      port = INTERNET_PORT(std::atoi(host.c_str() + c + 1));
      host.resize(c);
    }
    Wire w;   // before the handles: they go first
    Handle s(WinHttpOpen(L"octoblast-spiker/1", secure ? WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY : WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, WINHTTP_FLAG_ASYNC));
    if (s.h == nullptr) return r;
    DWORD tls = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2 | WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_3;
    if (!WinHttpSetOption(s.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls, sizeof tls)) {   // a Windows without TLS 1.3
      tls = WINHTTP_FLAG_SECURE_PROTOCOL_TLS1_2;
      if (!WinHttpSetOption(s.h, WINHTTP_OPTION_SECURE_PROTOCOLS, &tls, sizeof tls)) return r;
    }
    const int ms = int(ask.timeout_s * 1000);
    WinHttpSetTimeouts(s.h, 15000, 15000, ms, ms);
    Handle c(WinHttpConnect(s.h, wide(host).c_str(), port, 0));
    if (c.h == nullptr) return r;
    HINTERNET q = WinHttpOpenRequest(c.h, wide(ask.method).c_str(), wide(ask.path).c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, secure ? WINHTTP_FLAG_SECURE : 0);
    if (q == nullptr) return r;
    r = talk(q, w, ask, key, cancel);
    // the callback must not outlive `w`
    if (WinHttpCloseHandle(q)) WaitForSingleObject(w.closed, 10000);
    return r;
  }

 private:
  static std::wstring name(const std::string& scope) { return wide(scope + " - Claude"); }

  static Reply talk(HINTERNET q, Wire& w, const app::OwnKeyAsk& ask, const std::string& key, const std::atomic<bool>& cancel) {
    Reply r;
    DWORD_PTR ctx = reinterpret_cast<DWORD_PTR>(&w);
    DWORD never = WINHTTP_OPTION_REDIRECT_POLICY_NEVER, off = WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS | WINHTTP_DISABLE_AUTHENTICATION;
    const bool set = WinHttpSetOption(q, WINHTTP_OPTION_CONTEXT_VALUE, &ctx, sizeof ctx) && WinHttpSetOption(q, WINHTTP_OPTION_REDIRECT_POLICY, &never, sizeof never) &&
                     WinHttpSetOption(q, WINHTTP_OPTION_DISABLE_FEATURE, &off, sizeof off) &&
                     WinHttpSetStatusCallback(q, on_wire, WINHTTP_CALLBACK_FLAG_ALL_COMPLETIONS | WINHTTP_CALLBACK_FLAG_SEND_REQUEST | WINHTTP_CALLBACK_FLAG_HANDLES, 0) != WINHTTP_INVALID_STATUS_CALLBACK;
    if (!set) {
      SetEvent(w.closed);   // no callback, or none that knows `w`
      return r;
    }
    const ULONGLONG until = GetTickCount64() + ULONGLONG(ask.timeout_s * 1000);
    // waits for the next completion; false: an error, the time is up or a cancel (r.kind says which)
    const auto next = [&](DWORD want) {
      for (;;) {
        if (cancel.load()) return r.kind = Reply::Kind::Cancelled, false;
        if (WaitForSingleObject(w.ev, 50) == WAIT_OBJECT_0) break;
        if (GetTickCount64() > until) {
          std::lock_guard<std::mutex> g(w.mu);
          return r.kind = w.sending ? Reply::Kind::Lost : Reply::Kind::Unsent, false;
        }
      }
      std::lock_guard<std::mutex> g(w.mu);
      if (w.what == want) return true;
      std::fprintf(stderr, "[own_key] https: error %lu\n", static_cast<unsigned long>(w.error));
      r.kind = w.error == ERROR_WINHTTP_SECURE_FAILURE ? Reply::Kind::Cert : w.sending ? Reply::Kind::Lost : Reply::Kind::Unsent;
      return false;
    };
    std::wstring head = wide("Authorization: Bearer " + key + "\r\nanthropic-version: 2026-10-21\r\nContent-Type: application/json\r\nAccept: application/json\r\n");
    const DWORD n = DWORD(ask.body.size());
    void* body = n > 0 ? const_cast<char*>(ask.body.data()) : WINHTTP_NO_REQUEST_DATA;
    const BOOL sent = WinHttpSendRequest(q, head.c_str(), DWORD(-1), body, n, n, ctx);
    SecureZeroMemory(&head[0], head.size() * sizeof(wchar_t));
    if (!sent) return r;
    if (!next(WINHTTP_CALLBACK_STATUS_SENDREQUEST_COMPLETE)) return r;
    r.kind = Reply::Kind::Lost;
    if (!WinHttpReceiveResponse(q, nullptr) || !next(WINHTTP_CALLBACK_STATUS_HEADERS_AVAILABLE)) return r;
    DWORD status = 0, size = sizeof status;
    if (!WinHttpQueryHeaders(q, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX)) return r;
    static thread_local char buf[16384];
    for (;;) {
      if (!WinHttpReadData(q, buf, sizeof buf, nullptr) || !next(WINHTTP_CALLBACK_STATUS_READ_COMPLETE)) return r;
      const DWORD got = w.size;
      if (got == 0) break;
      if (r.body.size() + got > (4u << 20)) return r;
      r.body.append(buf, got);
    }
    r.kind = Reply::Kind::Http;
    r.status = int(status);
    r.retry_after = header(q, L"retry-after");
    r.should_retry = header(q, L"x-should-retry");
    return r;
  }
};

}  // namespace

std::shared_ptr<app::OwnKeyHost> make_system_own_key() { return std::make_shared<WinOwnKey>(); }

}  // namespace blt2::host
