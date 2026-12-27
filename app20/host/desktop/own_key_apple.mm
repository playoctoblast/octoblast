// app20/host/desktop/own_key_apple.mm -- [3.7 Z-ANAHTAR] macOS and iOS: the key in the Keychain, the request with NSURLSession (own_key_host.h).
//
// macOS. The app is signed ad hoc, so the system's data-protection keychain (which needs a team's entitlement) is not open to it; the key lies in the
// login keychain as a generic password whose access list holds this very copy of the app. A new version is another copy to the system: it would ask for
// the Mac's password in a dialog. The app never lets that dialog come (user interaction is off around every call): the answer is then "Locked", the page
// says that the key has to be pasted once more, and saving replaces the old item.
// iOS. The Keychain belongs to the app's identifier and survives updates; "WhenUnlockedThisDeviceOnly": in no backup that another device can read.
//
// NSURLSession: an ephemeral session (no cookies, no cache, no stored credentials), the system's own check of the certificate, TLS 1.2 or newer, a
// redirect is never followed. Nothing of the key or of an NSError's text is printed.
#import <Foundation/Foundation.h>
#import <Security/Security.h>
#include <TargetConditionals.h>

#include <chrono>
#include <mutex>

#include "host/desktop/own_key_host.h"

@interface OctoOwnKeyCall : NSObject <NSURLSessionDataDelegate>
@property(nonatomic) dispatch_semaphore_t done;
@property(nonatomic) NSMutableData* got;
@property(nonatomic) NSHTTPURLResponse* answer;
@property(nonatomic) NSError* error;
@property(nonatomic) BOOL asked;      // the connection stands and the request's bytes began to go
@property(nonatomic) BOOL tooMuch;
@end

@implementation OctoOwnKeyCall
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task willPerformHTTPRedirection:(NSHTTPURLResponse*)response
        newRequest:(NSURLRequest*)request completionHandler:(void (^)(NSURLRequest*))completionHandler {
  completionHandler(nil);   // the 3xx itself is the answer
}
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didSendBodyData:(int64_t)sent totalBytesSent:(int64_t)total totalBytesExpectedToSend:(int64_t)want {
  if (total > 0) self.asked = YES;
}
- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveResponse:(NSURLResponse*)response
    completionHandler:(void (^)(NSURLSessionResponseDisposition))completionHandler {
  self.asked = YES;
  if ([response isKindOfClass:NSHTTPURLResponse.class]) self.answer = (NSHTTPURLResponse*)response;
  completionHandler(NSURLSessionResponseAllow);
}
- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task didReceiveData:(NSData*)data {
  if (self.got.length + data.length > 4u << 20) {
    self.tooMuch = YES;
    [task cancel];
    return;
  }
  [self.got appendData:data];
}
- (void)URLSession:(NSURLSession*)session dataTask:(NSURLSessionDataTask*)task willCacheResponse:(NSCachedURLResponse*)proposed
    completionHandler:(void (^)(NSCachedURLResponse*))completionHandler {
  completionHandler(nil);
}
- (void)URLSession:(NSURLSession*)session task:(NSURLSessionTask*)task didCompleteWithError:(NSError*)error {
  self.error = error;
  dispatch_semaphore_signal(self.done);
}
@end

namespace blt2::host {

namespace {

using Reply = app::OwnKeyReply;

NSString* str(const std::string& s) { return [[NSString alloc] initWithBytes:s.data() length:s.size() encoding:NSUTF8StringEncoding]; }

NSMutableDictionary* item(const std::string& scope) {
  NSMutableDictionary* q = [NSMutableDictionary dictionary];
  q[(__bridge id)kSecClass] = (__bridge id)kSecClassGenericPassword;
  q[(__bridge id)kSecAttrService] = str(scope + " - Claude");
  q[(__bridge id)kSecAttrAccount] = @"claude-api-key";
  return q;
}

#if TARGET_OS_OSX
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"   // the login keychain's own switch; there is no newer one for it
// no dialog of the keychain while one of these lives (the switch is the process's own, so one at a time)
class Quiet {
 public:
  Quiet() : lk_(mu()) {
    SecKeychainGetUserInteractionAllowed(&before_);
    SecKeychainSetUserInteractionAllowed(false);
  }
  ~Quiet() { SecKeychainSetUserInteractionAllowed(before_); }

 private:
  static std::mutex& mu() {
    static std::mutex m;
    return m;
  }
  std::lock_guard<std::mutex> lk_;
  Boolean before_ = true;
};
// An item another version of the app stored: SecItemDelete refuses it (its owner is other code), the login keychain's own call removes it without asking.
// Only the item of exactly our service and account
OSStatus drop_foreign(const std::string& service, const std::string& account) {
  SecKeychainItemRef it = nullptr;
  OSStatus s = SecKeychainFindGenericPassword(nullptr, UInt32(service.size()), service.data(), UInt32(account.size()), account.data(), nullptr, nullptr, &it);
  if (s != errSecSuccess || it == nullptr) return s;
  s = SecKeychainItemDelete(it);
  CFRelease(it);
  return s;
}
#pragma clang diagnostic pop
#else
struct Quiet {
  Quiet() {}
};
#endif

constexpr const char* kAccount = "claude-api-key";
std::string service_of(const std::string& scope) { return scope + " - Claude"; }
OSStatus drop(const std::string& scope, NSDictionary* q) {
  OSStatus s = SecItemDelete((__bridge CFDictionaryRef)q);
#if TARGET_OS_OSX
  if (s != errSecSuccess && s != errSecItemNotFound) s = drop_foreign(service_of(scope), kAccount);
#endif
  return s;
}

bool is_cert(NSInteger c) {   // the system refused the other side's certificate, or TLS with it, before a byte of the request
  switch (c) {
    case NSURLErrorSecureConnectionFailed:
    case NSURLErrorServerCertificateHasBadDate:
    case NSURLErrorServerCertificateUntrusted:
    case NSURLErrorServerCertificateHasUnknownRoot:
    case NSURLErrorServerCertificateNotYetValid:
    case NSURLErrorClientCertificateRejected:
    case NSURLErrorClientCertificateRequired:
    case NSURLErrorAppTransportSecurityRequiresSecureConnection: return true;
    default: return false;
  }
}

class AppleOwnKey final : public app::OwnKeyHost {
 public:
  Kept load(const std::string& scope, std::string* key) override {
    @autoreleasepool {
      Quiet q;
      NSMutableDictionary* a = item(scope);
      a[(__bridge id)kSecReturnData] = @YES;
      a[(__bridge id)kSecMatchLimit] = (__bridge id)kSecMatchLimitOne;
      CFTypeRef out = nullptr;
      const OSStatus s = SecItemCopyMatching((__bridge CFDictionaryRef)a, &out);
      if (s == errSecItemNotFound) return Kept::None;
      if (s == errSecInteractionNotAllowed || s == errSecAuthFailed || s == errSecUserCanceled) return Kept::Locked;
      if (s != errSecSuccess || out == nullptr) {
        std::fprintf(stderr, "[own_key] keychain: read %d\n", int(s));
        return Kept::Error;
      }
      NSData* d = (__bridge_transfer NSData*)out;
      key->assign(static_cast<const char*>(d.bytes), d.length);
      return Kept::Here;
    }
  }
  bool save(const std::string& scope, const std::string& key) override {
    @autoreleasepool {
      Quiet q;
      NSMutableDictionary* a = item(scope);
      drop(scope, a);
      a[(__bridge id)kSecValueData] = [NSData dataWithBytes:key.data() length:key.size()];
      a[(__bridge id)kSecAttrLabel] = str(scope + " - Claude");
#if TARGET_OS_IPHONE
      a[(__bridge id)kSecAttrAccessible] = (__bridge id)kSecAttrAccessibleWhenUnlockedThisDeviceOnly;
#endif
      const OSStatus s = SecItemAdd((__bridge CFDictionaryRef)a, nullptr);
      if (s != errSecSuccess) std::fprintf(stderr, "[own_key] keychain: add %d\n", int(s));
      return s == errSecSuccess;
    }
  }
  bool erase(const std::string& scope) override {
    @autoreleasepool {
      Quiet q;
      const OSStatus s = drop(scope, item(scope));
      if (s != errSecSuccess && s != errSecItemNotFound) std::fprintf(stderr, "[own_key] keychain: delete %d\n", int(s));
      return s == errSecSuccess || s == errSecItemNotFound;
    }
  }
  std::string clipboard() override { return own_key_clipboard(); }
  std::string istem() override { return own_key_istem(); }

  Reply call(const app::OwnKeyAsk& ask, const std::string& key, const std::atomic<bool>& cancel) override {
    Reply r;
    @autoreleasepool {
      const std::string api = own_key_api();
      NSURL* url = api.empty() ? nil : [NSURL URLWithString:str(api + ask.path)];
      if (url == nil) return r;
      NSURLSessionConfiguration* conf = NSURLSessionConfiguration.ephemeralSessionConfiguration;
      conf.HTTPCookieStorage = nil;
      conf.HTTPShouldSetCookies = NO;
      conf.URLCache = nil;
      conf.URLCredentialStorage = nil;
      conf.requestCachePolicy = NSURLRequestReloadIgnoringLocalCacheData;
      conf.TLSMinimumSupportedProtocolVersion = tls_protocol_version_TLSv12;
      conf.timeoutIntervalForRequest = ask.timeout_s;
      conf.timeoutIntervalForResource = ask.timeout_s;
      conf.waitsForConnectivity = NO;
      OctoOwnKeyCall* d = [OctoOwnKeyCall new];
      d.done = dispatch_semaphore_create(0);
      d.got = [NSMutableData data];
      NSOperationQueue* line = [NSOperationQueue new];
      line.maxConcurrentOperationCount = 1;
      NSURLSession* s = [NSURLSession sessionWithConfiguration:conf delegate:d delegateQueue:line];
      NSMutableURLRequest* q = [NSMutableURLRequest requestWithURL:url];
      q.HTTPMethod = str(ask.method);
      q.HTTPShouldHandleCookies = NO;
      if (!ask.body.empty()) q.HTTPBody = [NSData dataWithBytes:ask.body.data() length:ask.body.size()];
      [q setValue:str("Bearer " + key) forHTTPHeaderField:@"Authorization"];
      [q setValue:@"2026-10-21" forHTTPHeaderField:@"anthropic-version"];
      [q setValue:@"application/json" forHTTPHeaderField:@"Content-Type"];
      [q setValue:@"application/json" forHTTPHeaderField:@"Accept"];
      [q setValue:@"octoblast-spiker/1" forHTTPHeaderField:@"User-Agent"];
      NSURLSessionDataTask* t = [s dataTaskWithRequest:q];
      [t resume];
      bool cut = false;
      while (dispatch_semaphore_wait(d.done, dispatch_time(DISPATCH_TIME_NOW, 50 * NSEC_PER_MSEC)) != 0)
        if (!cut && cancel.load()) {
          cut = true;
          [t cancel];
        }
      [s invalidateAndCancel];
      if (cut) {
        r.kind = Reply::Kind::Cancelled;
      } else if (d.error == nil && d.answer != nil) {
        r.kind = Reply::Kind::Http;
        r.status = int(d.answer.statusCode);
        r.body.assign(static_cast<const char*>(d.got.bytes), d.got.length);
        if (NSString* v = [d.answer valueForHTTPHeaderField:@"retry-after"]) r.retry_after = v.UTF8String;
        if (NSString* v = [d.answer valueForHTTPHeaderField:@"x-should-retry"]) r.should_retry = v.UTF8String;
      } else if (d.asked || d.tooMuch) {
        r.kind = Reply::Kind::Lost;
      } else {
        const bool ours = d.error != nil && [d.error.domain isEqualToString:NSURLErrorDomain];
        r.kind = ours && is_cert(d.error.code) ? Reply::Kind::Cert : Reply::Kind::Unsent;
      }
      // the number alone: an error's text can name the address and more
      if (r.kind != Reply::Kind::Http && !cut) std::fprintf(stderr, "[own_key] https: error %ld\n", d.error != nil ? long(d.error.code) : 0L);
    }
    return r;
  }
};

}  // namespace

std::shared_ptr<app::OwnKeyHost> make_system_own_key() { return std::make_shared<AppleOwnKey>(); }

}  // namespace blt2::host
