// app20/session copy of wp2/src/platform_runner.cpp (U3_PLAN 3: moved unchanged, except the A1 additions marked "U3 A1").
// platform_runner.cpp: melonDS Platform:: implementation of the 2.0 TEST
// runner (WP2), from the E3/E6 harness's platform_headless.cpp.
//
// Deliberately inert: no host clock reaches the core except through
// GetMSCount/GetUSCount (only used by host-side code: LocalMP timeouts and
// logging), MP/Net are null stubs, firmware and RTC writes are dropped, no
// camera/mic/addons. WP2 change: cartridge saves go to the frontend's
// write-back (save_file.cpp; dropped with --save-readonly).
#include "Platform.h"
#include "SPI_Firmware.h"
#include "save_file.h"

#include <chrono>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <sys/stat.h>
#if defined(__ANDROID__)
#include <dlfcn.h>   // [AND-OS]
#endif
#if defined(__APPLE__)
#include <TargetConditionals.h>   // [IOS-OS]
#endif
#if defined(__APPLE__) && TARGET_OS_IOS
#include <pthread/qos.h>   // [IOS-OS] D1: the core's soft-2D worker threads run at user-interactive QoS
#endif

namespace melonDS::Platform
{

int g_LogLevel = 1; // 0 = debug, 1 = info, 2 = warn, 3 = error

void SignalStop(StopReason reason, void*)
{
    std::fprintf(stderr, "[platform] SignalStop(%d)\n", (int)reason);
}

static FILE* AsFile(FileHandle* f) { return reinterpret_cast<FILE*>(f); }

static const char* ModeString(FileMode mode, bool exists)
{
    // Mirrors frontend/qt_sdl/Platform.cpp semantics closely enough.
    if (mode & FileMode::Append)
        return (mode & FileMode::Read) ? "a+b" : "ab";
    if (mode & FileMode::Write)
    {
        if ((mode & FileMode::Preserve) && exists)
            return "r+b";
        return (mode & FileMode::Read) ? "w+b" : "wb";
    }
    return "rb";
}

std::string GetLocalFilePath(const std::string& filename) { return filename; }

FileHandle* OpenFile(const std::string& path, FileMode mode)
{
    struct stat st;
    bool exists = stat(path.c_str(), &st) == 0;
    if ((mode & FileMode::Write) && (mode & FileMode::NoCreate) && !exists)
        return nullptr;
    FILE* f = std::fopen(path.c_str(), ModeString(mode, exists));
    return reinterpret_cast<FileHandle*>(f);
}

FileHandle* OpenLocalFile(const std::string& path, FileMode mode) { return OpenFile(path, mode); }

bool FileExists(const std::string& name)
{
    struct stat st;
    return stat(name.c_str(), &st) == 0;
}
bool LocalFileExists(const std::string& name) { return FileExists(name); }
bool CheckFileWritable(const std::string&) { return false; }
bool CheckLocalFileWritable(const std::string&) { return false; }
bool CloseFile(FileHandle* file) { return std::fclose(AsFile(file)) == 0; }
bool IsEndOfFile(FileHandle* file) { return std::feof(AsFile(file)) != 0; }
bool FileReadLine(char* str, int count, FileHandle* file) { return std::fgets(str, count, AsFile(file)) != nullptr; }
u64 FilePosition(FileHandle* file) { return (u64)std::ftell(AsFile(file)); }
bool FileSeek(FileHandle* file, s64 offset, FileSeekOrigin origin)
{
    int o = origin == FileSeekOrigin::Start ? SEEK_SET : origin == FileSeekOrigin::Current ? SEEK_CUR : SEEK_END;
    return std::fseek(AsFile(file), (long)offset, o) == 0;
}
void FileRewind(FileHandle* file) { std::rewind(AsFile(file)); }
u64 FileRead(void* data, u64 size, u64 count, FileHandle* file) { return std::fread(data, size, count, AsFile(file)); }
bool FileFlush(FileHandle* file) { return std::fflush(AsFile(file)) == 0; }
u64 FileWrite(const void* data, u64 size, u64 count, FileHandle* file) { return std::fwrite(data, size, count, AsFile(file)); }
u64 FileWriteFormatted(FileHandle* file, const char* fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    int r = std::vfprintf(AsFile(file), fmt, args);
    va_end(args);
    return r < 0 ? 0 : (u64)r;
}
u64 FileLength(FileHandle* file)
{
    FILE* f = AsFile(file);
    long pos = std::ftell(f);
    std::fseek(f, 0, SEEK_END);
    long len = std::ftell(f);
    std::fseek(f, pos, SEEK_SET);
    return (u64)len;
}

void Log(LogLevel level, const char* fmt, ...)
{
    if ((int)level < g_LogLevel)
        return;
    va_list args;
    va_start(args, fmt);
    std::vfprintf(stderr, fmt, args);
    va_end(args);
}

// ---- threads / sync (the soft 3D renderer is run unthreaded; these exist for completeness)
struct Thread { std::thread t; };
#if defined(__APPLE__) && TARGET_OS_IOS
// [IOS-OS] IOS-0 finding D1: a child thread created by std::thread runs at the default QoS on iOS (the P-cores are not guaranteed, a
// 60 fps duty cost ~3x the unpaced frame). The core's workers (soft 2D) ask for user-interactive, like the emulation thread
// (emu_prio::apply). Other platforms keep the plain std::thread below.
Thread* Thread_Create(std::function<void()> func)
{
    return new Thread{std::thread([f = std::move(func)]() {
        pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
        f();
    })};
}
#else
Thread* Thread_Create(std::function<void()> func) { return new Thread{std::thread(std::move(func))}; }
#endif
void Thread_Free(Thread* thread) { if (thread->t.joinable()) thread->t.detach(); delete thread; }
void Thread_Wait(Thread* thread) { if (thread->t.joinable()) thread->t.join(); }

struct Semaphore { std::mutex m; std::condition_variable cv; int count = 0; };
Semaphore* Semaphore_Create() { return new Semaphore(); }
void Semaphore_Free(Semaphore* s) { delete s; }
void Semaphore_Reset(Semaphore* s) { std::lock_guard<std::mutex> l(s->m); s->count = 0; }
void Semaphore_Wait(Semaphore* s)
{
    std::unique_lock<std::mutex> l(s->m);
    s->cv.wait(l, [s] { return s->count > 0; });
    s->count--;
}
bool Semaphore_TryWait(Semaphore* s, int timeout_ms)
{
    std::unique_lock<std::mutex> l(s->m);
    if (timeout_ms == 0)
    {
        if (s->count <= 0) return false;
        s->count--;
        return true;
    }
    if (!s->cv.wait_for(l, std::chrono::milliseconds(timeout_ms), [s] { return s->count > 0; }))
        return false;
    s->count--;
    return true;
}
void Semaphore_Post(Semaphore* s, int count)
{
    { std::lock_guard<std::mutex> l(s->m); s->count += count; }
    s->cv.notify_all();
}

struct Mutex { std::mutex m; };
Mutex* Mutex_Create() { return new Mutex(); }
void Mutex_Free(Mutex* m) { delete m; }
void Mutex_Lock(Mutex* m) { m->m.lock(); }
void Mutex_Unlock(Mutex* m) { m->m.unlock(); }
bool Mutex_TryLock(Mutex* m) { return m->m.try_lock(); }

void Sleep(u64 usecs) { std::this_thread::sleep_for(std::chrono::microseconds(usecs)); }
u64 GetMSCount()
{
    return (u64)std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}
u64 GetUSCount()
{
    return (u64)std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

// ---- persistence: the cartridge save goes to the frontend (save_file.cpp);
// firmware and RTC writes are dropped (generated firmware, fixed RTC)
void WriteNDSSave(const u8* savedata, u32 savelen, u32, u32, void*) { blt2_save_note_write(savedata, savelen); }
void WriteGBASave(const u8*, u32, u32, u32, void*) {}
void WriteFirmware(const Firmware&, u32, u32, void*) {}
void WriteDateTime(int, int, int, int, int, int, void*) {}

// ---- null MP / Net (layer A will intercept PXI tag 10 in E6; nothing reaches emulated Wifi)
void MP_Begin(void*) {}
void MP_End(void*) {}
int MP_SendPacket(u8*, int, u64, void*) { return 0; }
int MP_RecvPacket(u8*, u64*, void*) { return 0; }
int MP_SendCmd(u8*, int, u64, void*) { return 0; }
int MP_SendReply(u8*, int, u64, u16, void*) { return 0; }
int MP_SendAck(u8*, int, u64, void*) { return 0; }
int MP_RecvHostPacket(u8*, u64*, void*) { return 0; }
u16 MP_RecvReplies(u8*, u64, u16, void*) { return 0; }
int Net_SendPacket(u8*, int, void*) { return 0; }
int Net_RecvPacket(u8*, void*) { return 0; }

void Camera_Start(int, void*) {}
void Camera_Stop(int, void*) {}
void Camera_CaptureFrame(int, u32* frame, int width, int height, bool, void*)
{
    std::memset(frame, 0, (size_t)width * height * sizeof(u32));
}

void Mic_Start(void*) {}
void Mic_Stop(void*) {}
int Mic_ReadInput(s16*, int, void*) { return 0; }

AACDecoder* AAC_Init() { return nullptr; }
void AAC_DeInit(AACDecoder*) {}
bool AAC_Configure(AACDecoder*, int, int) { return false; }
bool AAC_DecodeFrame(AACDecoder*, const void*, int, void*, int) { return false; }

bool Addon_KeyDown(KeyType, void*) { return false; }
void Addon_RumbleStart(u32, void*) {}
void Addon_RumbleStop(void*) {}
float Addon_MotionQuery(MotionQueryType, void*) { return 0.0f; }

#if defined(__ANDROID__)
// [AND-OS] real dynamic loading on Android only: the core's ARMJIT_Memory constructor (built whenever the JIT is compiled in, fastmem
// on or off) loads libandroid.so here for ASharedMemory_create (API 26), the DS memory's backing store; the /dev/ashmem fallback is
// not reachable from an app on Android 10+. Same three calls as android/bench/platform_android.cpp (AND-1, which ran on the Redmi A5).
// Quiet: the one failure line goes to stderr (logcat), nothing on success. Every other platform keeps the stubs below.
DynamicLibrary* DynamicLibrary_Load(const char* lib)
{
    void* h = dlopen(lib, RTLD_NOW | RTLD_LOCAL);
    if (!h) std::fprintf(stderr, "[platform] dlopen(%s) failed: %s\n", lib, dlerror());
    return reinterpret_cast<DynamicLibrary*>(h);
}
void DynamicLibrary_Unload(DynamicLibrary* lib) { if (lib) dlclose(reinterpret_cast<void*>(lib)); }
void* DynamicLibrary_LoadFunction(DynamicLibrary* lib, const char* name)
{
    return lib ? dlsym(reinterpret_cast<void*>(lib), name) : nullptr;
}
#else
DynamicLibrary* DynamicLibrary_Load(const char*) { return nullptr; }
void DynamicLibrary_Unload(DynamicLibrary*) {}
void* DynamicLibrary_LoadFunction(DynamicLibrary*, const char*) { return nullptr; }
#endif

} // namespace melonDS::Platform
