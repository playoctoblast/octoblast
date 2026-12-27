// app20/host/switch/ldn/ldn_nx.cpp -- [v3.1 LDN-5] the console side of ldn_mode.h: the libnx ldn:u backend (the LDN spike's
// console-proven call sequences, switch20/tools/ldn_spike/source/main.c, S0 9 Nov 2026), nifm, the applet's auto-sleep, the
// controller count, the worker thread's core and the start-up facts. Compiled into the NRO only (__SWITCH__).
#if defined(__SWITCH__)

#include <switch.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <memory>
#include <mutex>

#include "auto_sleep_owner.h"   // [v3.1 SWSLEEP]
#include "ldn_mode.h"

extern "C" unsigned blt2_ldn_mitm_probe(unsigned* rc_svc, unsigned* rc_mitm);   // ldn_mitm_nx.c

namespace blt2::switch_host::ldn {

namespace {

void fill_security(const Security& s, LdnSecurityConfig* sc, LdnUserConfig* uc) {
  std::memset(sc, 0, sizeof *sc);
  sc->security_mode = LdnSecurityMode_Product;
  const size_t n = std::min<size_t>(s.passphrase.size(), sizeof sc->passphrase);
  sc->passphrase_size = static_cast<u16>(n);
  std::memcpy(sc->passphrase, s.passphrase.data(), n);
  std::memset(uc, 0, sizeof *uc);
  std::snprintf(uc->user_name, sizeof uc->user_name, "%s", s.user_name.c_str());
}

Network convert(const LdnNetworkInfo& ni) {
  Network n;
  n.intent.lcid = ni.network_id.intent_id.local_communication_id;
  n.intent.scene_id = ni.network_id.intent_id.scene_id;
  std::memcpy(n.bssid.data(), ni.common.bssid.addr, 6);
  n.channel = ni.common.channel;
  n.link_level = ni.common.link_level;
  n.node_count = ni.node_count;
  n.node_count_max = ni.node_count_max;
  n.nodes.resize(8);
  for (int i = 0; i < 8; ++i) {
    n.nodes[i].ip = ni.nodes[i].ip_addr.addr;
    n.nodes[i].connected = ni.nodes[i].is_connected != 0;
    n.nodes[i].name.assign(ni.nodes[i].user_name, strnlen(ni.nodes[i].user_name, sizeof ni.nodes[i].user_name));
  }
  const size_t adv = std::min<size_t>(ni.advertise_data_size, sizeof ni.advertise_data);
  n.advert.assign(ni.advertise_data, ni.advertise_data + adv);
  const auto* raw = reinterpret_cast<const uint8_t*>(&ni);
  n.raw.assign(raw, raw + sizeof ni);
  return n;
}

class NxApi final : public Api {
 public:
  ~NxApi() override {
    if (ev_ok_) eventClose(&ev_);
  }
  Rc initialize() override {
    const Rc rc = ldnInitialize(LdnServiceType_User);
    if (R_FAILED(rc)) return rc;
    ev_ok_ = R_SUCCEEDED(ldnGetStateChangeEvent(&ev_));
    return 0;
  }
  void exit() override {
    if (ev_ok_) eventClose(&ev_);
    ev_ok_ = false;
    ldnExit();
  }
  Rc state(State* out) override {
    LdnState s = LdnState_None;
    const Rc rc = ldnGetState(&s);
    if (R_SUCCEEDED(rc) && out) *out = static_cast<State>(static_cast<int>(s));
    return rc;
  }
  Rc open_access_point() override { return ldnOpenAccessPoint(); }
  Rc close_access_point() override { return ldnCloseAccessPoint(); }
  Rc set_advertise_data(const std::vector<uint8_t>& d) override {
    return ldnSetAdvertiseData(d.empty() ? nullptr : d.data(), d.size());
  }
  Rc create_network(const Intent& in, const Security& sec) override {
    LdnSecurityConfig sc;
    LdnUserConfig uc;
    fill_security(sec, &sc, &uc);
    LdnNetworkConfig nc;
    std::memset(&nc, 0, sizeof nc);
    nc.intent_id.local_communication_id = in.lcid;
    nc.intent_id.scene_id = in.scene_id;
    nc.channel = 0;   // retail overwrites it: automatic, 2.4 GHz 1/6/11 (S0: 6 or 11); 5 GHz Private is refused (2203-0099)
    nc.node_count_max = static_cast<s8>(sec.node_count_max);
    nc.local_communication_version = static_cast<s16>(sec.lcv);
    return ldnCreateNetwork(&sc, &uc, &nc);
  }
  Rc destroy_network() override { return ldnDestroyNetwork(); }
  Rc open_station() override { return ldnOpenStation(); }
  Rc close_station() override { return ldnCloseStation(); }
  Rc scan(const Intent& f, std::vector<Network>* out) override {
    LdnScanFilter flt;
    std::memset(&flt, 0, sizeof flt);
    flt.network_id.intent_id.local_communication_id = f.lcid;
    flt.network_id.intent_id.scene_id = f.scene_id;
    flt.flags = LdnScanFilterFlag_IntentId;
    if (buf_.size() != 0x18) buf_.resize(0x18);   // 0x18 * 0x480 bytes on the heap, never on the worker's stack
    s32 total = 0;
    const Rc rc = ldnScan(0, &flt, buf_.data(), static_cast<s32>(buf_.size()), &total);
    if (R_FAILED(rc)) return rc;
    out->clear();
    for (s32 i = 0; i < total && i < static_cast<s32>(buf_.size()); ++i) out->push_back(convert(buf_[i]));
    return 0;
  }
  Rc connect(const Network& n, const Security& sec) override {
    if (n.raw.size() != sizeof(LdnNetworkInfo)) return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    std::memcpy(&info_, n.raw.data(), sizeof info_);
    LdnSecurityConfig sc;
    LdnUserConfig uc;
    fill_security(sec, &sc, &uc);
    return ldnConnect(&sc, &uc, sec.lcv, 0, &info_);
  }
  Rc disconnect() override { return ldnDisconnect(); }
  Rc ipv4(uint32_t* ip, uint32_t* mask) override {
    LdnIpv4Address a;
    LdnSubnetMask m;
    std::memset(&a, 0, sizeof a);
    std::memset(&m, 0, sizeof m);
    const Rc rc = ldnGetIpv4Address(&a, &m);
    if (ip) *ip = R_SUCCEEDED(rc) ? a.addr : 0;
    if (mask) *mask = R_SUCCEEDED(rc) ? m.mask : 0;
    return rc;
  }
  Rc network_info(Network* out) override {
    std::memset(&info_, 0, sizeof info_);
    const Rc rc = ldnGetNetworkInfo(&info_);
    if (R_SUCCEEDED(rc) && out) *out = convert(info_);
    return rc;
  }
  Rc disconnect_reason(Reason* out) override {
    LdnDisconnectReason r = LdnDisconnectReason_None;
    const Rc rc = ldnGetDisconnectReason(&r);
    if (R_SUCCEEDED(rc) && out) *out = static_cast<Reason>(static_cast<int>(r));
    return rc;
  }
  bool take_state_event() override { return ev_ok_ && R_SUCCEEDED(eventWait(&ev_, 0)); }

 private:
  Event ev_{};
  bool ev_ok_ = false;
  std::vector<LdnNetworkInfo> buf_;
  LdnNetworkInfo info_{};
};

int npad_count() {
  static const HidNpadIdType ids[] = {HidNpadIdType_No1, HidNpadIdType_No2, HidNpadIdType_No3, HidNpadIdType_No4,
                                      HidNpadIdType_No5, HidNpadIdType_No6, HidNpadIdType_No7, HidNpadIdType_No8,
                                      HidNpadIdType_Handheld};
  int c = 0;
  for (HidNpadIdType id : ids) {
    if (hidGetNpadStyleSet(id) != 0) ++c;
  }
  return c;
}

const char* applet_name(AppletType t) {
  switch (t) {
    case AppletType_Application: return "Application";
    case AppletType_SystemApplication: return "SystemApplication";
    case AppletType_LibraryApplet: return "LibraryApplet";
    case AppletType_OverlayApplet: return "OverlayApplet";
    case AppletType_SystemApplet: return "SystemApplet";
    default: return "None";
  }
}

}  // namespace

std::unique_ptr<LdnMode> make_switch_mode(const std::string& static_hex, bool live,
                                          const std::function<void(const std::string&)>& log) {
  char b[320];
  const u32 hos = hosversionGet();
  u64 program_id = 0;
  const Result pid_rc = svcGetInfo(&program_id, InfoType_ProgramId, CUR_PROCESS_HANDLE, 0);
  u64 ams = 0;
  Result ams_rc = MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
  if (R_SUCCEEDED(splInitialize())) {
    ams_rc = splGetConfig(static_cast<SplConfigItem>(65000), &ams);   // ExosphereApiVersion (the spike's line)
    splExit();
  }
  std::snprintf(b, sizeof b, "[blt2][switch][ldn] system: HOS %u.%u.%u, Atmosphere %d %u.%u.%u (rc %s), program ID "
                "0x%016llX (rc %s), applet %s, controllers %d", HOSVER_MAJOR(hos), HOSVER_MINOR(hos), HOSVER_MICRO(hos),
                hosversionIsAtmosphere() ? 1 : 0, unsigned(ams >> 56) & 0xFFu, unsigned(ams >> 48) & 0xFFu,
                unsigned(ams >> 40) & 0xFFu, rc_text(ams_rc).c_str(), static_cast<unsigned long long>(program_id),
                rc_text(pid_rc).c_str(), applet_name(appletGetAppletType()), npad_count());
  log(b);
  unsigned rc_svc = 0, rc_mitm = 0;
  const unsigned mitm = blt2_ldn_mitm_probe(&rc_svc, &rc_mitm);
  const bool suspected = (mitm & 12u) != 0 || (mitm & 3u) == 3u;
  std::snprintf(b, sizeof b, "[blt2][switch][ldn] ldn_mitm: exefs.nsp=%u boot2.flag=%u has_service(ldnmitm)=%u (rc %s) "
                "has_mitm(ldn:u)=%u (rc %s) -> %s", mitm & 1u, (mitm >> 1) & 1u, (mitm >> 2) & 1u, rc_text(rc_svc).c_str(),
                (mitm >> 3) & 1u, rc_text(rc_mitm).c_str(), suspected ? "SUSPECTED" : "none");
  log(b);
  if (suspected) {
    log("[blt2][switch][ldn] UYARI: ldn_mitm acik gorunuyor; Kablosuz (LDN) odalari onunla calismaz. Kapatip konsolu "
        "yeniden baslatin. / WARNING: ldn_mitm looks installed and intercepts ldn:u; turn it off and restart the console "
        "(V31_LDN_PLAN R10)");
  }
  ModeConfig m;
  m.static_hex = static_hex;
  m.live = live;
  m.net_proto = app::kNetProto;
  m.mitm_suspected = suspected;   // [v3.1 LDN-7] the UI's card (L5-4), shown when Kablosuz is picked
  std::string why;
  m.lcid = lcid_policy(R_SUCCEEDED(pid_rc) ? program_id : 0, &why);
  LinkConfig lc = link_config(m);
  std::snprintf(b, sizeof b, "[blt2][switch][ldn] LCID %s; SceneId 0x%04X (room-class static %.8s...); "
                "local_communication_version %d (net proto); passphrase of the %s channel", why.c_str(), lc.intent.scene_id,
                static_hex.c_str(), lc.sec.lcv, live ? "live" : "TEST");
  log(b);

  const bool nifm_ok = R_SUCCEEDED(nifmInitialize(NifmServiceType_User));
  Sys sys;
  sys.now_us = [] { return armTicksToNs(armGetSystemTick()) / 1000u; };
  sys.log = log;
  // [v3.1 SWSLEEP] through the console's one auto-sleep owner (auto_sleep_owner.h): the room's hold and this one never
  // fight; the owner reads the value before, logs each change ([blt2][switch][sleep]) and puts the value back once
  // nothing holds it
  sys.auto_sleep = [](bool off) {
    auto_sleep::console().hold(auto_sleep::Holder::Ldn, off, off ? "a local play (LDN) network is open, ruling 130"
                                                               : "the local play (LDN) network closed");
  };
  sys.internet = [nifm_ok]() -> int {
    if (!nifm_ok) return -1;
    NifmInternetConnectionType t{};
    u32 strength = 0;
    NifmInternetConnectionStatus st{};
    if (R_FAILED(nifmGetInternetConnectionStatus(&t, &strength, &st))) return 0;   // no connection (S0: 2110-0113)
    return st == NifmInternetConnectionStatus_Connected ? 1 : 0;
  };
  sys.npads = [] { return npad_count(); };
  sys.worker_start = [log] {
    // off the emulation core (0) and the 2D worker's (1), below the relay server thread (0x2C), as lansrv's workers
    const Result r1 = svcSetThreadCoreMask(CUR_THREAD_HANDLE, 2, 1u << 2);
    const Result r2 = svcSetThreadPriority(CUR_THREAD_HANDLE, 0x3B);
    char line[160];
    std::snprintf(line, sizeof line, "[blt2][switch][ldn] worker thread on core %u (rc %s), prio 0x3B (rc %s)",
                  unsigned(svcGetCurrentProcessorNumber()), rc_text(r1).c_str(), rc_text(r2).c_str());
    log(line);
  };
  auto cleanup = [nifm_ok] {
    if (nifm_ok) nifmExit();
  };
  return std::make_unique<LdnMode>(std::make_unique<NxApi>(), std::move(sys), m, lc, LdnHost::ClientFactory{},
                                   std::move(cleanup));
}

}  // namespace blt2::switch_host::ldn

#endif  // __SWITCH__
