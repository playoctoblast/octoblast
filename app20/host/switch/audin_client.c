/* app20/host/switch/audin_client.c -- see audin_client.h (moved from the voice spike's spike_audin.c). */
#include "audin_client.h"

#include <string.h>

static bool swv_new_cmds(void) { return hosversionAtLeast(3, 0, 0); }

static u32 swv_buf_attr(bool nc) { return nc ? SfBufferAttr_HipcAutoSelect : SfBufferAttr_HipcMapAlias; }

Result swvAudinMgrOpen(SwvAudinMgr* m) {
    memset(m, 0, sizeof(*m));
    Result rc = smGetService(&m->srv, "audin:u");
    m->ok = R_SUCCEEDED(rc);
    return rc;
}

void swvAudinMgrClose(SwvAudinMgr* m) {
    if (m->ok) serviceClose(&m->srv);
    m->ok = false;
}

Result swvAudinList(SwvAudinMgr* m, bool filtered, char* names, s32 max, u32* count) {
    const bool nc = swv_new_cmds();
    if (!m->ok) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (filtered && !nc) return MAKERESULT(Module_Libnx, LibnxError_IncompatSysVer);
    if (max <= 0) return MAKERESULT(Module_Libnx, LibnxError_BadInput);
    memset(names, 0, (size_t)max * SWV_AUDIN_NAME_LEN);
    const u32 cmd = filtered ? 4 : (nc ? 2 : 0);
    u32 n = 0;
    Result rc = serviceDispatchOut(&m->srv, cmd, n,
        .buffer_attrs = { swv_buf_attr(nc) | SfBufferAttr_Out },
        .buffers = { { names, (size_t)max * SWV_AUDIN_NAME_LEN } },
    );
    if (R_SUCCEEDED(rc) && count) *count = n > (u32)max ? (u32)max : n;
    for (s32 i = 0; i < max; i++) names[(size_t)i * SWV_AUDIN_NAME_LEN + SWV_AUDIN_NAME_LEN - 1] = 0;
    return rc;
}

Result swvAudinOpen(SwvAudinMgr* m, const char* name, u32 rate, u32 channels, SwvAudinDev* d) {
    memset(d, 0, sizeof(*d));
    if (!m->ok) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    const bool nc = swv_new_cmds();
    char in_name[SWV_AUDIN_NAME_LEN];
    memset(in_name, 0, sizeof(in_name));
    if (name) strncpy(in_name, name, sizeof(in_name) - 1);

    const struct {
        u32 sample_rate;
        u32 channel_count;
        u64 reserved;
    } in = { rate, channels, 0 };
    struct {
        u32 sample_rate;
        u32 channel_count;
        u32 pcm_format;
        u32 state;
    } out;
    memset(&out, 0, sizeof(out));

    Result rc = serviceDispatchInOut(&m->srv, nc ? 3 : 1, in, out,
        .buffer_attrs = {
            swv_buf_attr(nc) | SfBufferAttr_In,
            swv_buf_attr(nc) | SfBufferAttr_Out,
        },
        .buffers = {
            { in_name, SWV_AUDIN_NAME_LEN },
            { d->name, SWV_AUDIN_NAME_LEN },
        },
        .in_send_pid = true,
        .in_num_handles = 1,
        .in_handles = { CUR_PROCESS_HANDLE },
        .out_num_objects = 1,
        .out_objects = &d->srv,
    );
    if (R_FAILED(rc)) return rc;
    d->open = true;
    d->name[SWV_AUDIN_NAME_LEN - 1] = 0;
    d->rate = out.sample_rate;
    d->channels = out.channel_count;
    d->pcm_format = out.pcm_format;
    d->state = out.state;

    Handle h = INVALID_HANDLE;
    rc = serviceDispatch(&d->srv, 4,
        .out_handle_attrs = { SfOutHandleAttr_HipcCopy },
        .out_handles = &h,
    );
    if (R_SUCCEEDED(rc)) {
        eventLoadRemote(&d->ev, h, true);
        d->ev_ok = true;
    } else {
        swvAudinClose(d);
    }
    return rc;
}

Result swvAudinStart(SwvAudinDev* d) {
    if (!d->open) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    return serviceDispatch(&d->srv, 1);
}

Result swvAudinStop(SwvAudinDev* d) {
    if (!d->open) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    return serviceDispatch(&d->srv, 2);
}

Result swvAudinState(SwvAudinDev* d, u32* state) {
    if (!d->open) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    u32 st = 0;
    Result rc = serviceDispatchOut(&d->srv, 0, st);
    if (R_SUCCEEDED(rc) && state) *state = st;
    return rc;
}

Result swvAudinAppend(SwvAudinDev* d, AudioInBuffer* b) {
    if (!d->open) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    const bool nc = swv_new_cmds();
    const u64 tag = (u64)(uintptr_t)b;
    return serviceDispatchIn(&d->srv, nc ? 8 : 3, tag,
        .buffer_attrs = { swv_buf_attr(nc) | SfBufferAttr_In },
        .buffers = { { b, sizeof(*b) } },
    );
}

Result swvAudinReleased(SwvAudinDev* d, AudioInBuffer** out, u32 max, u32* count) {
    if (!d->open) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    const bool nc = swv_new_cmds();
    u32 n = 0;
    Result rc = serviceDispatchOut(&d->srv, nc ? 9 : 5, n,
        .buffer_attrs = { swv_buf_attr(nc) | SfBufferAttr_Out },
        .buffers = { { out, (size_t)max * sizeof(AudioInBuffer*) } },
    );
    if (R_SUCCEEDED(rc) && count) *count = n > max ? max : n;
    return rc;
}

Result swvAudinBufferCount(SwvAudinDev* d, u32* count) {
    if (!d->open) return MAKERESULT(Module_Libnx, LibnxError_NotInitialized);
    if (hosversionBefore(4, 0, 0)) return MAKERESULT(Module_Libnx, LibnxError_IncompatSysVer);
    u32 n = 0;
    Result rc = serviceDispatchOut(&d->srv, 11, n);
    if (R_SUCCEEDED(rc) && count) *count = n;
    return rc;
}

void swvAudinClose(SwvAudinDev* d) {
    if (d->ev_ok) eventClose(&d->ev);
    if (d->open) serviceClose(&d->srv);
    d->ev_ok = false;
    d->open = false;
}
