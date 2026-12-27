/* app20/host/switch/audin_client.h -- [v3-switch-voice] the Switch voice host's audin:u client (PLAN 8.1 ruling 71;
 * docs/V3_SWITCH_VOICE.md, plan docs/V3_SWITCH_VOICE_PLAN.md 4.5). Moved unchanged in behaviour from the voice spike
 * (tools/voice_spike/spike_audin.*, branch exp/v3-switch-voice-spike; console session 1 ran it, 3 Nov). Switch only.
 * Only the capture owner thread (voice_capture_owner.h) calls these functions.
 *
 * Why not libnx's audin.c: audinInitialize() always opens the DEFAULT input ("BuiltInHeadset", the headset jack) and
 * fails as a whole when that cannot be opened, so a console with only a USB microphone could neither list nor open
 * anything. This client lists first and opens the device it is told to. The IPC is libnx's own (the same command ids,
 * buffer kinds and arguments as libnx's audin.c, checked against its object code): IAudioInManager 0/2 ListAudioIns(Auto),
 * 4 ListAudioInsAutoFiltered [3.0.0+], 1/3 OpenAudioIn(Auto); IAudioIn 0 GetAudioInState, 1 Start, 2 Stop,
 * 3/8 AppendAudioInBuffer(Auto), 4 RegisterBufferEvent, 5/9 GetReleasedAudioInBuffers(Auto),
 * 11 GetAudioInBufferCount [4.0.0+]. The tag of a buffer is its AudioInBuffer's address, as in libnx.
 * C, because libnx's dispatch macros are C (designated initialisers in compound literals). */
#pragma once

#include <switch.h>

#ifdef __cplusplus
extern "C" {
#endif

#define SWV_AUDIN_NAME_LEN 0x100

typedef struct {
    Service srv;
    bool ok;
} SwvAudinMgr;

typedef struct {
    Service srv;
    Event ev;
    bool open;
    bool ev_ok;
    char name[SWV_AUDIN_NAME_LEN];  /* the name the service returned */
    u32 rate;
    u32 channels;
    u32 pcm_format;                 /* PcmFormat */
    u32 state;                      /* AudioInState at open */
} SwvAudinDev;

Result swvAudinMgrOpen(SwvAudinMgr* m);
void swvAudinMgrClose(SwvAudinMgr* m);
/* names: max * SWV_AUDIN_NAME_LEN bytes. filtered = ListAudioInsAutoFiltered (3.0.0+; an error before). */
Result swvAudinList(SwvAudinMgr* m, bool filtered, char* names, s32 max, u32* count);
/* rate / channels as libnx passes them (48000, 0x20000 = its default); opens the IAudioIn and its buffer event */
Result swvAudinOpen(SwvAudinMgr* m, const char* name, u32 rate, u32 channels, SwvAudinDev* d);
Result swvAudinStart(SwvAudinDev* d);
Result swvAudinStop(SwvAudinDev* d);
Result swvAudinState(SwvAudinDev* d, u32* state);
Result swvAudinAppend(SwvAudinDev* d, AudioInBuffer* b);
/* up to max released buffers (their tags = AudioInBuffer addresses) into out; count = how many */
Result swvAudinReleased(SwvAudinDev* d, AudioInBuffer** out, u32 max, u32* count);
Result swvAudinBufferCount(SwvAudinDev* d, u32* count);
void swvAudinClose(SwvAudinDev* d);

#ifdef __cplusplus
}
#endif
