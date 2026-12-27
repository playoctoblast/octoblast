// ios/app/src/ios_voice.mm -- Q-IOS3: the microphone of the iPhone / iPad under the shared voice host (app20/host/desktop/voice_host.cpp).
//
// The host opens "the capture device" with SDL_OpenAudioDevice(name, 1, ...); ios_audio.mm hands those calls here (SDL's own iOS capture
// would set the category to record behind the shared output's back and knows no permission). The rules (permission at the first use, card,
// background, call, route, retries) are the phones' own android/src/voice_mic_session.*; the category's rules are ios_mic_port.h. Here is
// what only iOS can do: the permission, AVAudioSession and one RemoteIO unit that gives 48 kHz mono 16-bit samples.
//
// Category: playback until the microphone opens (the ring / silent switch never mutes the game and no permission is touched),
// playAndRecord + defaultToSpeaker + A2DP while it is open. A Bluetooth headset keeps the music profile: it plays, the device's own
// microphone talks (as on Android); its own microphone would need the hands-free profile, which turns the game's sound into a call's.
//
// Echo: the shared speexdsp canceller is the only one by default, for Android's reasons (docs/v35/AND-10.md section 3): its reference is the exact mix
// this device plays, it is measured by voice_tests, and a second canceller behind it degrades the voice. Apple's (the VoiceProcessingIO
// unit) is a TEST knob: BLT2_IOS_VOICE_PRESET=comm, with Ayarlar "Yankıyı engelle" off to hear it alone. Only a real device can judge it.
//
// THE SIMULATOR HAS NO CAPTURE CODE: TARGET_OS_SIMULATOR compiles SimSystem in place of DeviceSystem, whose "microphone" is the voice
// tests' synthetic signal (BLT2_VOICE_SIM_MIC, voice_host.cpp), because the simulator's input would be this Mac's microphone.
#include <SDL.h>

#include "android/src/voice_mic_session.h"
#include "ios_host.h"
#include "ios_mic_port.h"
#include "ui/voice_perm.h"
#include "voice/engine.h"
#include "voice/mic_test.h"

#import <AVFAudio/AVFAudio.h>
#import <AudioToolbox/AudioToolbox.h>
#import <UIKit/UIKit.h>

#include <TargetConditionals.h>

#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>

namespace {

using namespace octo_voice;
using octo_ios::IosMicPort;
using octo_ios::MicHold;
using octo_ios::MicSystem;
using octo_ios::OutputWatch;
using octo_ios::ReopenLimit;

constexpr SDL_AudioDeviceID kFakeCaptureId = 0x7A10;   // as Android's; SDL's own ids are small, the shared output's clients start at 0x7B01

int64_t now_ms() {
  using namespace std::chrono;
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

const char* knob(const char* name) {
#if defined(BLT2_CHANNEL_LIVE) && BLT2_CHANNEL_LIVE
  (void)name;
  return "";
#else
  const char* v = std::getenv(name);
  return v != nullptr ? v : "";
#endif
}

// the voice engine's receive line every 10 s, in the app's log (as android_voice.cpp)
[[maybe_unused]] const bool g_rx_sink = [] {
  blt2::voice::Engine::set_log_sink([](const char* line) { std::fprintf(stderr, "%s\n", line); });
  return true;
}();

dispatch_queue_t voice_queue() {   // the system's notifications and the ticker: closing or opening the microphone may block, the main thread steps the game
  static dispatch_queue_t q = dispatch_queue_create("octoblast.voice", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INITIATED, 0));
  return q;
}

std::string port_types(NSArray<AVAudioSessionPortDescription*>* ports) {
  std::string s;
  for (AVAudioSessionPortDescription* d in ports) s += (s.empty() ? "" : "+") + std::string(d.portType.UTF8String);
  return s.empty() ? "none" : s;
}

std::string session_line() {   // what the device session of the owner compares before, while and after talking
  AVAudioSession* s = AVAudioSession.sharedInstance;
  char b[300];
  std::snprintf(b, sizeof b, "category %s, options 0x%lx, out %s, in %s, volume %.2f, %.0f Hz", s.category.UTF8String, (unsigned long)s.categoryOptions,
                port_types(s.currentRoute.outputs).c_str(), port_types(s.currentRoute.inputs).c_str(), double(s.outputVolume), s.sampleRate);
  return b;
}

Route current_route() {
  NSArray<AVAudioSessionPortDescription*>* o = AVAudioSession.sharedInstance.currentRoute.outputs;
  return o.count > 0 ? octo_ios::route_of_port(o[0].portType.UTF8String) : Route::Unknown;
}

// ---- the audio session's category, the same on a device and in the simulator --------------------------------------------------------
class SessionSystem : public MicSystem {
 public:
  bool category(bool with_mic) override {
    AVAudioSession* s = AVAudioSession.sharedInstance;
    AVAudioSessionCategory cat = with_mic ? AVAudioSessionCategoryPlayAndRecord : AVAudioSessionCategoryPlayback;
    AVAudioSessionCategoryOptions opt = AVAudioSessionCategoryOptionMixWithOthers | AVAudioSessionCategoryOptionDuckOthers;
    if (with_mic) {
      opt |= AVAudioSessionCategoryOptionDefaultToSpeaker | AVAudioSessionCategoryOptionAllowBluetoothA2DP | AVAudioSessionCategoryOptionAllowAirPlay;
      if (std::strcmp(knob("BLT2_IOS_VOICE_BT"), "hfp") == 0) opt |= AVAudioSessionCategoryOptions(0x4);   // AllowBluetooth: the headset's own microphone
    }
    if ([s.category isEqualToString:cat] && s.categoryOptions == opt) return true;
    NSError* e = nil;
    if (with_mic) [s setAllowHapticsAndSystemSoundsDuringRecording:YES error:nil];   // or the touch buttons stop ticking while the microphone is open
    const BOOL ok = [s setCategory:cat mode:AVAudioSessionModeDefault options:opt error:&e];
    std::fprintf(stderr, "[ios] voice: %s%s\n", session_line().c_str(), ok ? "" : " (the category could not be set)");
    return ok;
  }
};

#if TARGET_OS_SIMULATOR
class SimSystem : public SessionSystem {
 public:
  explicit SimSystem(std::atomic<uint32_t>*) {}
  bool activate() override { return true; }   // not activated either: nothing of this Mac's audio input is asked for
  OpenStatus unit_open(const MicParams& p, FrameFn fn, void* user) override {
    const char* spec = std::getenv("BLT2_VOICE_SIM_MIC");
    stop_ = false;
    th_ = std::thread([this, p, fn, user, s = std::string(spec != nullptr && *spec != '\0' ? spec : "silence")] {
      blt2::voice::TestSignal sig(s);
      std::vector<int16_t> b(size_t(p.rate / 100) * size_t(p.channels));
      auto next = std::chrono::steady_clock::now();
      while (!stop_) {
        next += std::chrono::milliseconds(10);
        std::this_thread::sleep_until(next);
        sig.fill(b.data(), b.size());
        fn(user, b.data(), b.size());
        octo_ios::voice_captured();
      }
    });
    std::fprintf(stderr, "[ios] voice: SIMULATOR: a synthetic microphone runs, no input device was opened\n");
    return OpenStatus::Ok;
  }
  void unit_close() override {
    stop_ = true;
    if (th_.joinable()) th_.join();
  }

 private:
  std::atomic<bool> stop_{false};
  std::thread th_;
};
using System = SimSystem;
#else
class DeviceSystem : public SessionSystem {
 public:
  explicit DeviceSystem(std::atomic<uint32_t>* errors) : errors_(errors) {}
  bool activate() override {
    NSError* e = nil;
    if ([AVAudioSession.sharedInstance setActive:YES error:&e]) return true;
    std::fprintf(stderr, "[ios] voice: the audio session could not be activated (%ld)\n", long(e.code));
    return false;
  }
  OpenStatus unit_open(const MicParams& p, FrameFn fn, void* user) override {
    if (!AVAudioSession.sharedInstance.inputAvailable) return OpenStatus::NoDevice;
    fn_ = fn;
    user_ = user;
    channels_ = p.channels;
    AudioComponentDescription d{};
    d.componentType = kAudioUnitType_Output;
    d.componentSubType = p.preset == 1 ? kAudioUnitSubType_VoiceProcessingIO : kAudioUnitSubType_RemoteIO;
    d.componentManufacturer = kAudioUnitManufacturer_Apple;
    AudioComponent c = AudioComponentFindNext(nullptr, &d);
    if (c == nullptr || AudioComponentInstanceNew(c, &unit_) != noErr) {
      unit_ = nullptr;
      return OpenStatus::Failed;
    }
    const UInt32 on = 1, off = 0, max_frames = 4096;
    AudioStreamBasicDescription f{};
    f.mSampleRate = p.rate;
    f.mFormatID = kAudioFormatLinearPCM;
    f.mFormatFlags = kAudioFormatFlagIsSignedInteger | kAudioFormatFlagIsPacked;
    f.mBitsPerChannel = 16;
    f.mChannelsPerFrame = UInt32(p.channels);
    f.mFramesPerPacket = 1;
    f.mBytesPerFrame = f.mBytesPerPacket = UInt32(2 * p.channels);
    buf_.assign(size_t(max_frames) * size_t(p.channels), 0);
    AURenderCallbackStruct cb{&DeviceSystem::input_cb, this};
    OSStatus r = AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Input, 1, &on, sizeof on);
    // the voice processing unit needs its output side (it stays silent); the plain one only listens
    if (r == noErr && p.preset != 1) r = AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_EnableIO, kAudioUnitScope_Output, 0, &off, sizeof off);
    if (r == noErr) r = AudioUnitSetProperty(unit_, kAudioUnitProperty_StreamFormat, kAudioUnitScope_Output, 1, &f, sizeof f);
    if (r == noErr) r = AudioUnitSetProperty(unit_, kAudioUnitProperty_MaximumFramesPerSlice, kAudioUnitScope_Global, 0, &max_frames, sizeof max_frames);
    if (r == noErr) r = AudioUnitSetProperty(unit_, kAudioOutputUnitProperty_SetInputCallback, kAudioUnitScope_Global, 1, &cb, sizeof cb);
    if (r == noErr) r = AudioUnitInitialize(unit_);
    if (r == noErr) r = AudioOutputUnitStart(unit_);
    if (r != noErr) {
      std::fprintf(stderr, "[ios] voice: the input unit could not start (%d)\n", int(r));
      unit_close();
      return OpenStatus::Busy;
    }
    std::fprintf(stderr, "[ios] voice: input unit runs, %d Hz, %d ch, echo canceller %s; %s\n", p.rate, p.channels,
                 p.preset == 1 ? "Apple's (voice processing)" : "the shared one", session_line().c_str());
    return OpenStatus::Ok;
  }
  void unit_close() override {
    if (unit_ == nullptr) return;
    AudioOutputUnitStop(unit_);   // waits for a running callback
    AudioUnitUninitialize(unit_);
    AudioComponentInstanceDispose(unit_);
    unit_ = nullptr;
  }

 private:
  static OSStatus input_cb(void* self, AudioUnitRenderActionFlags* flags, const AudioTimeStamp* t, UInt32, UInt32 frames, AudioBufferList*) {
    auto* p = static_cast<DeviceSystem*>(self);
    if (size_t(frames) * size_t(p->channels_) > p->buf_.size()) return noErr;
    AudioBufferList l;
    l.mNumberBuffers = 1;
    l.mBuffers[0].mNumberChannels = UInt32(p->channels_);
    l.mBuffers[0].mDataByteSize = frames * UInt32(2 * p->channels_);
    l.mBuffers[0].mData = p->buf_.data();
    const OSStatus r = AudioUnitRender(p->unit_, flags, t, 1, frames, &l);
    if (r != noErr) {
      p->errors_->fetch_add(1);
      return r;
    }
    p->fn_(p->user_, p->buf_.data(), size_t(frames) * size_t(p->channels_));
    octo_ios::voice_captured();
    return noErr;
  }
  std::atomic<uint32_t>* errors_;
  AudioUnit unit_ = nullptr;
  FrameFn fn_ = nullptr;
  void* user_ = nullptr;
  int channels_ = 1;
  std::vector<int16_t> buf_;
};
using System = DeviceSystem;
#endif

// ---- the permission, the card, the app's page in Settings ------------------------------------------------------------------------------
void permission_answer(bool granted);

class IosPlatform : public MicPlatform {
 public:
  AskState ask_state() override {   // iOS asks once in the app's life; a refusal can only be changed in Settings
    if (@available(iOS 17.0, *)) {
      switch (AVAudioApplication.sharedInstance.recordPermission) {
        case AVAudioApplicationRecordPermissionGranted: return AskState::Granted;
        case AVAudioApplicationRecordPermissionDenied: return AskState::DeniedForever;
        default: return AskState::NotAsked;
      }
    }
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
    switch (AVAudioSession.sharedInstance.recordPermission) {
      case AVAudioSessionRecordPermissionGranted: return AskState::Granted;
      case AVAudioSessionRecordPermissionDenied: return AskState::DeniedForever;
      default: return AskState::NotAsked;
    }
#pragma clang diagnostic pop
  }
  void request_permission() override {
    dispatch_async(dispatch_get_main_queue(), ^{
      std::fprintf(stderr, "[ios] voice: the system asks for the microphone now\n");
      void (^done)(BOOL) = ^(BOOL granted) { permission_answer(granted == YES); };
      if (@available(iOS 17.0, *)) {
        [AVAudioApplication requestRecordPermissionWithCompletionHandler:done];
      } else {
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        [AVAudioSession.sharedInstance requestRecordPermission:done];
#pragma clang diagnostic pop
      }
    });
  }
  void open_settings() override {
    dispatch_async(dispatch_get_main_queue(), ^{
      std::fprintf(stderr, "[ios] voice: opens the app's page in Settings\n");
      if (*knob("BLT2_NO_EXTERNAL_OPEN") == '\0')
        [UIApplication.sharedApplication openURL:[NSURL URLWithString:UIApplicationOpenSettingsURLString] options:@{} completionHandler:nil];
    });
  }
  void set_card(Card c) override { blt2::ui::ui_voice_perm_card().store(int(c)); }
  void log(const std::string& line) override { std::fprintf(stderr, "[ios] voice: %s\n", line.c_str()); }
};

struct Glue {
  std::atomic<uint32_t> errors{0};
  IosPlatform plat;
  System sys{&errors};
  IosMicPort port{sys};
  MicSession session{port, plat};
};
std::atomic<Glue*> g_glue{nullptr};   // null until the voice is first used: no category change, no permission question before that
MicHold g_hold;                       // voice_queue only
OutputWatch g_capture;                // counts the microphone's callbacks
ReopenLimit g_limit;                  // Q-IOS5
dispatch_source_t g_timer;
int64_t g_line_at = 0;
uint32_t g_errors_seen = 0;

Glue* glue() {
  static std::mutex m;
  std::lock_guard<std::mutex> l(m);
  Glue* g = g_glue.load();
  if (g == nullptr) {
    g = new Glue();   // never destroyed: the queue may use it until the process ends
    g->session.on_route(current_route(), 0);
    g_glue.store(g);
  }
  return g;
}

void permission_answer(bool granted) {
  dispatch_async(voice_queue(), ^{
    glue()->session.on_permission_result(granted, now_ms());
    if (granted) blt2::ui::ui_voice_perm_changes().fetch_add(1);   // the host tries again while the player still talks or has "Hep açık" on
  });
}

// Q-IOS5: the running microphone is gone. Opened again (voice_mic_session's retry), or closed for good with the message the other
// platforms show when a microphone does not open
void mic_lost(Glue* g) {
  if (g_limit.again(now_ms())) return g->session.on_port_error(PortError::Disconnected);
  std::fprintf(stderr, "[ios] voice: the microphone was lost again and again: it stays closed until the next press\n");
  dispatch_async(voice_queue(), ^{
    g->session.request_close(now_ms());
    blt2::ui::ui_mic_gave_up().store(true);
  });
}

void tick() {
  const int w = blt2::ui::ui_voice_perm_wish().exchange(0);
  if (w > 0 && w <= 4) glue()->session.on_wish(Wish(w), now_ms());
  Glue* g = g_glue.load();
  if (g == nullptr) return;
  const int64_t t = now_ms();
  const bool runs = g->port.is_open() && !g_hold.held();
  const uint32_t e = g->errors.load();
  if (g_capture.still(runs, t) || (runs && e - g_errors_seen > 20)) mic_lost(g);   // dead
  g_errors_seen = e;
  g->session.tick(t);
  if (runs && t - g_line_at >= 10000) {
    g_line_at = t;
    std::fprintf(stderr, "[ios] voice: while talking: %s\n", session_line().c_str());
  }
}

void hold_changed() {
  if (Glue* g = g_glue.load()) g->session.set_background(g_hold.held(), now_ms());
}

}  // namespace

SDL_AudioDeviceID octo_ios_capture_open(const SDL_AudioSpec* desired, SDL_AudioSpec* obtained) {
  if (desired == nullptr || desired->format != AUDIO_S16SYS || desired->callback == nullptr) {
    SDL_SetError("octoblast: the microphone gives 16-bit samples to a callback");
    return 0;
  }
  Glue* g = glue();
  g_limit.opened();
  MicParams p;
  p.rate = desired->freq > 0 ? desired->freq : 48000;
  p.channels = desired->channels > 0 ? desired->channels : 1;
  p.preset = std::strcmp(knob("BLT2_IOS_VOICE_PRESET"), "comm") == 0 ? 1 : 0;
  struct Sink {
    SDL_AudioCallback cb;
    void* user;
  };
  static Sink sink;   // one capture device at a time (the host's device worker owns it)
  sink = {desired->callback, desired->userdata};
  __block bool held = false;   // the app may be hidden or in a call since before the voice's first use
  dispatch_sync(voice_queue(), ^{
    held = g_hold.held();
    if (held) g->session.set_background(true, now_ms());
  });
  const OpenStatus s = g->session.request_open(
      p,
      [](void* u, const int16_t* pcm, size_t n) {
        const Sink* k = static_cast<const Sink*>(u);
        k->cb(k->user, reinterpret_cast<Uint8*>(const_cast<int16_t*>(pcm)), int(n * sizeof(int16_t)));
      },
      &sink, now_ms());
  if (s != OpenStatus::Ok) {
    SDL_SetError(s == OpenStatus::Permission ? "octoblast: no microphone permission" : "octoblast: the microphone could not be opened");
    return 0;
  }
  if (obtained != nullptr) {
    *obtained = *desired;
    obtained->size = uint32_t(desired->samples) * uint32_t(p.channels) * 2u;
  }
  return kFakeCaptureId;
}

bool octo_ios_capture_owns(SDL_AudioDeviceID dev) { return dev == kFakeCaptureId; }

void octo_ios_capture_close() {
  if (Glue* g = g_glue.load()) g->session.request_close(now_ms());
}

namespace octo_ios {

void voice_captured() { g_capture.callback(); }

void voice_output_opened() {   // SDL set its own category and restarted the audio session: a running microphone starts again (voice_mic_session's retry)
  Glue* g = g_glue.load();
  if (g != nullptr && g->port.is_open()) mic_lost(g);
}

void voice_hidden(bool hidden) {
  dispatch_async(voice_queue(), ^{
    if (hidden ? g_hold.hidden(true) : g_hold.active()) hold_changed();
  });
  if (!hidden) audio_interrupted(false);
}

void voice_start() {
  NSNotificationCenter* nc = NSNotificationCenter.defaultCenter;
  [nc addObserverForName:AVAudioSessionInterruptionNotification object:nil queue:nil usingBlock:^(NSNotification* n) {
    const bool began = [n.userInfo[AVAudioSessionInterruptionTypeKey] unsignedIntegerValue] == AVAudioSessionInterruptionTypeBegan;
    // told late, at the return from a suspension: nothing takes the sound now, and no "ended" follows
    if (began && [n.userInfo[AVAudioSessionInterruptionReasonKey] unsignedIntegerValue] == 1 /* AppWasSuspended */) return;
    std::fprintf(stderr, "[ios] audio: interruption %s\n", began ? "began (a call, Siri, an alarm)" : "ended");
    audio_interrupted(began);
    dispatch_async(voice_queue(), ^{
      if (g_hold.interrupted(began)) hold_changed();
    });
  }];
  [nc addObserverForName:AVAudioSessionRouteChangeNotification object:nil queue:nil usingBlock:^(NSNotification* n) {
    const unsigned long why = [n.userInfo[AVAudioSessionRouteChangeReasonKey] unsignedIntegerValue];
    if (why == AVAudioSessionRouteChangeReasonCategoryChange) return;   // our own switch
    dispatch_async(voice_queue(), ^{
      std::fprintf(stderr, "[ios] audio: route change (reason %lu): %s\n", why, session_line().c_str());
      if (Glue* g = g_glue.load()) g->session.on_route(current_route(), now_ms());
    });
  }];
  [nc addObserverForName:AVAudioSessionMediaServicesWereResetNotification object:nil queue:nil usingBlock:^(NSNotification*) {
    std::fprintf(stderr, "[ios] audio: the system's audio server restarted\n");
    audio_lost();
    if (Glue* g = g_glue.load()) mic_lost(g);
  }];
  g_timer = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, voice_queue());
  dispatch_source_set_timer(g_timer, dispatch_time(DISPATCH_TIME_NOW, 0), 200 * NSEC_PER_MSEC, 50 * NSEC_PER_MSEC);
  dispatch_source_set_event_handler(g_timer, ^{ tick(); });
  dispatch_resume(g_timer);
}

}  // namespace octo_ios
