#include "live_playtime.h"
#include "arch.h"
#if defined(__aarch64__)
#include "a64_resolver.h"
#endif
#include "log.h"
#include "memory_protection.h"
#include "protobuf.h"
#include "user_frame_hook.h"
#include "vtable_hook.h"

#include <atomic>
#include <cstring>
#include <csetjmp>
#include <csignal>
#include <mutex>
#include <queue>
#include <sys/mman.h>
#include <unistd.h>

namespace LivePlaytime {

#if CR_LINUX_LP64
// 64-bit clients (x86-64 and AArch64): no detours. Steam's GetLastPlayedTimes job sends through the
// CClientUnifiedServiceTransport embedded in CUser and then calls the writer
//   uint32 writer(CUser*, Game** games, int count)
// which, per game, calls CUser::SetAppLastPlayedTime (callback 1020070) and,
// when playtime_forever is present, updates the minutes-played record
// (callback 1020046). We reach the same writer:
//   - writer:  found by pattern (the setter's "cmp esi,0x301" + "mov esi,1020070";
//              the writer is the setter caller that also loads 1020046). AArch64
//              uses the same anchors ("cmp w1,#0x301", w1 = 1020070 / 1020046
//              at the calls) through the register tracker in a64_resolver.h.
//   - CUser:   the slot-5 transport `this` seen for Player.ClientGetLastPlayedTimes
//              lies inside CUser; walk back to the object whose RTTI is "5CUser"
//   - layout:  the writer reads only plain fields of each Game; their offsets are
//              confirmed against Steam's own parsed startup response before use
// Until all three are known, nothing is written.

// CPlayer_GetLastPlayedTimes_Response: RepeatedPtrField<Game> games.
static constexpr size_t RESP_OFF_GAMES_COUNT = 0x18;   // int current_size
static constexpr size_t RESP_OFF_GAMES_REP   = 0x20;   // Rep* (elements at +8)
// CPlayer_GetLastPlayedTimes_Response_Game fields the writer reads.
static constexpr size_t GAME_OFF_HASBITS = 0x10;   // bit 0x8: playtime_forever present
static constexpr size_t GAME_OFF_APPID   = 0x18;
static constexpr size_t GAME_OFF_LAST    = 0x1C;   // last_playtime
static constexpr size_t GAME_OFF_2WEEKS  = 0x20;   // playtime_2weeks
static constexpr size_t GAME_OFF_FOREVER = 0x24;   // playtime_forever
static constexpr size_t GAME_FAKE_SIZE   = 0x100;  // zeroed; covers every offset read
static constexpr uint32_t HASBIT_FOREVER = 0x8;

using WriterFn64 = uint32_t(*)(void* user, void** games, int count);

static WriterFn64 g_writer64 = nullptr;
static uintptr_t g_scBase = 0;
static void** g_baseUserVtable = nullptr;
static size_t g_scSize = 0;
static std::atomic<uintptr_t> g_user64{0};
static std::atomic<bool> g_userScanDone{false};
static std::atomic<bool> g_layoutChecked{false};
static std::atomic<bool> g_layoutOk{false};
static std::atomic<uint32_t> g_hasBits{0};

static bool InSteamclient(uintptr_t p) {
    return p >= g_scBase && p < g_scBase + g_scSize;
}

template <typename T>
static bool ReadAt(uintptr_t addr, T& out) {
    return VtableHook::ReadMemory(reinterpret_cast<const void*>(addr), &out, sizeof(T));
}

#if defined(__x86_64__)
static const uint8_t* Find(const uint8_t* p, const uint8_t* end,
                           const uint8_t* needle, size_t len) {
    for (; p + len <= end; ++p)
        if (p[0] == needle[0] && memcmp(p, needle, len) == 0) return p;
    return nullptr;
}

// Functions are 16-byte aligned and preceded by int3 padding.
static const uint8_t* FuncStart(const uint8_t* p, const uint8_t* lo, size_t maxBack) {
    for (const uint8_t* q = p - 1; q >= lo && q + maxBack >= p; --q) {
        if (*q == 0xCC) {
            const uint8_t* start = q + 1;
            return ((uintptr_t)start & 0xF) == 0 ? start : nullptr;
        }
    }
    return nullptr;
}
#endif

bool Resolve(uintptr_t base, size_t size, ParseFromArrayFn) {
    std::vector<VtableHook::MappedRange> ranges;
    uintptr_t cachedBase = 0;
    size_t cachedSize = 0;
    if (!VtableHook::GetCachedSteamclient(cachedBase, cachedSize, ranges) || ranges.empty()) {
        LOG("[Stats] LivePlaytime: steamclient ranges unavailable -- live push disabled");
        return false;
    }
    g_scBase = base ? base : cachedBase;
    g_scSize = size ? size : cachedSize;

#if defined(__aarch64__)
    std::vector<LinuxA64::Range> a64;
    for (const auto& r : ranges)
        a64.push_back({r.start, r.end, r.executable, r.writable});
    LinuxA64::PlaytimeWriter found;
    if (!LinuxA64::FindPlaytimeWriter(a64, found)) {
        LOG("[Stats] LivePlaytime: SetAppLastPlayedTime/writer not found uniquely -- live push disabled");
        return false;
    }
    const auto* setter = reinterpret_cast<const uint8_t*>(found.setter);
    const auto* writer = reinterpret_cast<const uint8_t*>(found.writer);
#else

    static const uint8_t kCmpEsi301[]  = {0x81, 0xFE, 0x01, 0x03, 0x00, 0x00};  // cmp esi,0x301
    static const uint8_t kCbLastPlayed[] = {0xBE, 0xA6, 0x90, 0x0F, 0x00};      // mov esi,1020070
    static const uint8_t kCbMinutes[]    = {0xBE, 0x8E, 0x90, 0x0F, 0x00};      // mov esi,1020046

    // 1) CUser::SetAppLastPlayedTime: early "cmp esi,0x301" + callback 1020070.
    const uint8_t* setter = nullptr;
    int setterHits = 0;
    for (const auto& r : ranges) {
        if (!r.executable) continue;
        const uint8_t* lo = (const uint8_t*)r.start;
        const uint8_t* hi = (const uint8_t*)r.end;
        for (const uint8_t* p = lo; (p = Find(p, hi, kCmpEsi301, sizeof(kCmpEsi301))); ++p) {
            const uint8_t* winEnd = (p + 0x140 < hi) ? p + 0x140 : hi;
            if (!Find(p, winEnd, kCbLastPlayed, sizeof(kCbLastPlayed))) continue;
            const uint8_t* start = FuncStart(p, lo, 0x40);
            if (!start) continue;
            if (start != setter) { setter = start; ++setterHits; }
        }
    }
    if (setterHits != 1) {
        LOG("[Stats] LivePlaytime: SetAppLastPlayedTime not found uniquely (%d) -- live push disabled",
            setterHits);
        return false;
    }

    // 2) Writer: the setter caller that also posts callback 1020046 shortly after.
    const uint8_t* writer = nullptr;
    int writerHits = 0;
    for (const auto& r : ranges) {
        if (!r.executable) continue;
        const uint8_t* lo = (const uint8_t*)r.start;
        const uint8_t* hi = (const uint8_t*)r.end;
        for (const uint8_t* p = lo; p + 5 <= hi; ++p) {
            if (*p != 0xE8) continue;
            int32_t rel;
            memcpy(&rel, p + 1, 4);
            if (p + 5 + rel != setter) continue;
            const uint8_t* winEnd = (p + 0x240 < hi) ? p + 0x240 : hi;
            if (!Find(p, winEnd, kCbMinutes, sizeof(kCbMinutes))) continue;
            const uint8_t* start = FuncStart(p, lo, 0x100);
            if (!start || start[0] != 0x41 || start[1] != 0x57) continue;  // push r15
            if (start != writer) { writer = start; ++writerHits; }
        }
    }
    if (writerHits != 1) {
        LOG("[Stats] LivePlaytime: playtime writer not found uniquely (%d) -- live push disabled",
            writerHits);
        return false;
    }
#endif

    g_writer64 = reinterpret_cast<WriterFn64>(const_cast<uint8_t*>(writer));
    g_baseUserVtable = VtableHook::FindVtableByRTTIName("9CBaseUser", g_scBase, g_scSize);
    LOG("[Stats] LivePlaytime: SetAppLastPlayedTime @ +0x%zx, writer @ +0x%zx",
        (size_t)((uintptr_t)setter - g_scBase), (size_t)((uintptr_t)writer - g_scBase));
    return true;
}

// No detour on 64-bit clients: CUser comes from NoteTransport().
bool InstallUserCapture() { return g_writer64 != nullptr; }
bool RemoveUserCapture() { return UserFrameHook::Remove(); }

static void ApplyQueued();

void NoteTransport(void* transport) {
    if (!g_writer64 || !transport) return;
    if (g_userScanDone.exchange(true, std::memory_order_acq_rel)) return;
    static const char kName[] = "5CUser";
    const uintptr_t t = reinterpret_cast<uintptr_t>(transport);
    for (uintptr_t k = 0; k <= 0x4000 && k <= t; k += 8) {
        uintptr_t obj = t - k, vt = 0, ti = 0, namePtr = 0;
        if (!ReadAt(obj, vt) || !InSteamclient(vt)) continue;
        if (!ReadAt(vt - 8, ti) || !InSteamclient(ti)) continue;
        if (!ReadAt(ti + 8, namePtr) || !InSteamclient(namePtr)) continue;
        char name[sizeof(kName)] = {};
        if (!VtableHook::ReadMemory(reinterpret_cast<const void*>(namePtr), name, sizeof(name)))
            continue;
        if (memcmp(name, kName, sizeof(kName)) != 0) continue;
        g_user64.store(obj, std::memory_order_release);
        LOG("[Stats] LivePlaytime: CUser at transport-0x%zx", (size_t)k);
        UserFrameHook::Install(reinterpret_cast<void*>(obj), reinterpret_cast<void**>(vt),
                               g_baseUserVtable, &ApplyQueued);
        return;
    }
    LOG("[Stats] LivePlaytime: no CUser found behind the service transport -- live push disabled");
}

void VerifyLayout(void* response, const std::vector<uint8_t>& ourGames) {
    if (!g_writer64 || !response || g_layoutChecked.load(std::memory_order_acquire)) return;

    struct Expect { uint32_t last, twoWeeks, forever; };
    std::vector<std::pair<uint32_t, Expect>> expected;
    for (const auto& f : PB::Parse(ourGames.data(), ourGames.size())) {
        if (f.fieldNum != 1 || f.wireType != PB::LengthDelimited) continue;
        auto g = PB::Parse(f.data, f.dataLen);
        auto* app = PB::FindField(g, 1);
        if (!app) continue;
        auto val = [&](uint32_t n) -> uint32_t {
            auto* x = PB::FindField(g, n);
            return x ? (uint32_t)x->varintVal : 0;
        };
        expected.push_back({(uint32_t)app->varintVal, {val(2), val(3), val(4)}});
    }
    if (expected.empty()) return;

    const uintptr_t resp = reinterpret_cast<uintptr_t>(response);
    int32_t count = 0;
    uintptr_t rep = 0;
    if (!ReadAt(resp + RESP_OFF_GAMES_COUNT, count) || !ReadAt(resp + RESP_OFF_GAMES_REP, rep) ||
        count <= 0 || count > 100000 || !rep) {
        LOG("[Stats] LivePlaytime: layout check failed (games count=%d) -- live push disabled", count);
        g_layoutChecked.store(true, std::memory_order_release);
        return;
    }
    for (int32_t i = 0; i < count; ++i) {
        uintptr_t game = 0;
        uint32_t hb = 0, app = 0, last = 0, twoWeeks = 0, forever = 0;
        if (!ReadAt(rep + 8 + (uintptr_t)i * 8, game) || !game) continue;
        if (!ReadAt(game + GAME_OFF_APPID, app)) continue;
        for (const auto& [appId, e] : expected) {
            if (app != appId) continue;
            if (!ReadAt(game + GAME_OFF_HASBITS, hb) || !ReadAt(game + GAME_OFF_LAST, last) ||
                !ReadAt(game + GAME_OFF_2WEEKS, twoWeeks) || !ReadAt(game + GAME_OFF_FOREVER, forever))
                continue;
            const bool ok = last == e.last && twoWeeks == e.twoWeeks && forever == e.forever &&
                            (hb & HASBIT_FOREVER) != 0;
            g_layoutChecked.store(true, std::memory_order_release);
            if (ok) {
                g_hasBits.store(hb, std::memory_order_relaxed);
                g_layoutOk.store(true, std::memory_order_release);
                LOG("[Stats] LivePlaytime: Game layout confirmed on app %u (has-bits 0x%x)", app, hb);
            } else {
                LOG("[Stats] LivePlaytime: Game layout mismatch on app %u (last %u/%u, 2wks %u/%u, "
                    "total %u/%u, has-bits 0x%x) -- live push disabled", app, last, e.last,
                    twoWeeks, e.twoWeeks, forever, e.forever, hb);
            }
            return;
        }
    }
}

bool Ready() {
    return g_writer64 && g_user64.load(std::memory_order_acquire) != 0 &&
           g_layoutOk.load(std::memory_order_acquire);
}

// Crash guard, as on i386: a fault inside the writer skips the update.
static sigjmp_buf g_jmp64;
static volatile sig_atomic_t g_inCall64 = 0;
static void CrashHandler64(int sig) {
    if (g_inCall64) siglongjmp(g_jmp64, sig);
    raise(sig);
}

void Apply(const std::vector<uint8_t>& respBody) {
    if (respBody.empty() || !Ready()) return;

    struct alignas(16) FakeGame { uint8_t bytes[GAME_FAKE_SIZE]; };
    std::vector<FakeGame> games;
    for (const auto& f : PB::Parse(respBody.data(), respBody.size())) {
        if (f.fieldNum != 1 || f.wireType != PB::LengthDelimited) continue;
        auto g = PB::Parse(f.data, f.dataLen);
        auto* app = PB::FindField(g, 1);
        if (!app || app->varintVal == 0) continue;
        auto val = [&](uint32_t n) -> uint32_t {
            auto* x = PB::FindField(g, n);
            return x ? (uint32_t)x->varintVal : 0;
        };
        FakeGame fg{};
        auto put = [&](size_t off, uint32_t v) { memcpy(fg.bytes + off, &v, sizeof(v)); };
        put(GAME_OFF_HASBITS, g_hasBits.load(std::memory_order_relaxed));
        put(GAME_OFF_APPID, (uint32_t)app->varintVal);
        put(GAME_OFF_LAST, val(2));
        put(GAME_OFF_2WEEKS, val(3));
        put(GAME_OFF_FOREVER, val(4));
        games.push_back(fg);
    }
    if (games.empty()) return;
    std::vector<void*> ptrs;
    ptrs.reserve(games.size());
    for (auto& g : games) ptrs.push_back(g.bytes);

    struct sigaction sa = {}, oldSegv = {}, oldBus = {};
    sa.sa_handler = CrashHandler64;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESETHAND;
    sigaction(SIGSEGV, &sa, &oldSegv);
    sigaction(SIGBUS, &sa, &oldBus);
    g_inCall64 = 1;
    if (sigsetjmp(g_jmp64, 1) == 0) {
        g_writer64(reinterpret_cast<void*>(g_user64.load(std::memory_order_acquire)),
                   ptrs.data(), (int)ptrs.size());
        g_inCall64 = 0;
        LOG("[Stats] LivePlaytime::Apply: pushed %zu game(s) to live client map", ptrs.size());
    } else {
        g_inCall64 = 0;
        g_layoutOk.store(false, std::memory_order_release);  // never retry a faulting layout
        LOG("[Stats] LivePlaytime::Apply crashed in steamclient writer -- live push disabled");
    }
    sigaction(SIGSEGV, &oldSegv, nullptr);
    sigaction(SIGBUS, &oldBus, nullptr);
}

static std::queue<std::vector<uint8_t>> g_queue64;
static std::mutex g_queueMutex64;

void Queue(const std::vector<uint8_t>& respBody) {
    if (respBody.empty()) return;
    std::lock_guard<std::mutex> lock(g_queueMutex64);
    g_queue64.push(respBody);
}

static void ApplyQueued() {
    if (!Ready()) return;
    std::vector<std::vector<uint8_t>> batch;
    {
        std::lock_guard<std::mutex> lock(g_queueMutex64);
        while (!g_queue64.empty()) {
            batch.push_back(std::move(g_queue64.front()));
            g_queue64.pop();
        }
    }
    for (auto& body : batch)
        Apply(body);
}

// An idle Steam sends nothing for minutes, so the frame hook delivers. Without
// it, updates wait for Steam's next service request as before.
void DrainOnNetThread() {
    if (!UserFrameHook::Active()) ApplyQueued();
}
#else
void NoteTransport(void*) {}
void VerifyLayout(void*, const std::vector<uint8_t>&) {}

// Resolved steamclient.so entry points (file offsets from IDA, base added at
// runtime; sig-scanned below).
//   sub_182F530  writer:   (CUser*, Game** games, int count) -> syncTime
//   sub_182F840  wrapper:  (CUser*, Response_msg*) -> calls writer (games@+20,count@+12)
//   sub_2AC91C0  msg ctor: zeroes the CProtoBufMsg wrapper
//   sub_2ACA490  msg init: allocates the inner MessageLite body at wrapper[8]
//   sub_2AC8970  msg dtor
//   sub_1132CD0  registry int write (CUser+2648 obj, 3, key, val)
//   off_2E15B4C  CProtoBufMsg<...Response> typed wrapper vtable
//   off_2EA3FFC  CPlayer_GetLastPlayedTimes_Response descriptor
using WriterFn   = int(*)(int pUser, int games, int count);
using WrapperFn  = int(*)(int pUser, int respMsg);
using MsgCtorFn  = void(*)(int self, int a2, int a3);
using MsgInitFn  = void(*)(int self);
using MsgDtorFn  = void(*)(int self);

static uintptr_t g_base = 0;
static ParseFromArrayFn g_parseFromArray = nullptr;
static WrapperFn  g_wrapper = nullptr;   // sub_182F840
static MsgCtorFn  g_msgCtor = nullptr;
static MsgInitFn  g_msgInit = nullptr;
static MsgDtorFn  g_msgDtor = nullptr;
static uintptr_t  g_respWrapperVt = 0;   // base + 0x2E15B4C
static uintptr_t  g_respDescriptor = 0;  // base + 0x2EA3FFC

// Inner CPlayer_GetLastPlayedTimes_Response (32-bit): games array ptr @ +20,
// element count @ +12. CProtoBufMsg wrapper: inner body at wrapper[8].
static constexpr size_t RESP_OFF_GAMES_ARRAY = 20;
static constexpr size_t RESP_OFF_GAMES_COUNT = 12;
static constexpr size_t WRAP_INNER_SLOT      = 8;   // wrapper[8] = m_pProtoBufBody
static constexpr size_t WRAP_DWORDS          = 12;  // wrapper allocation (msg ctor writes up to +0x1C)

// Captured CUser pointer (recorded by the writer-entry detour).
static std::atomic<int> g_pUser{0};

// Signature scan; PIC call/add displacements are wildcarded.
struct Sig { const uint8_t* bytes; const uint8_t* mask; size_t len; };

// writer sub_182F530:  E8 ?? ?? ?? ?? 05 ?? ?? ?? ?? 55 89 E5 57 56 53 83 EC 3C 8B 4D 10 89 45 D0 85 C9 0F 8E
static const uint8_t kWriterB[] = {0xE8,0,0,0,0, 0x05,0,0,0,0, 0x55,0x89,0xE5,0x57,0x56,0x53,0x83,0xEC,0x3C,0x8B,0x4D,0x10,0x89,0x45,0xD0,0x85,0xC9,0x0F,0x8E};
static const uint8_t kWriterM[] = {1,0,0,0,0, 1,0,0,0,0, 1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1,1};

// Wrapper sub_182F840 loads games@[a2+20]/count@[a2+12]; Apply() inlines those,
// so only the writer + message helpers are sig-scanned.

// msg ctor sub_2AC91C0: 57 56 53 8B 74 24 10 E8 ?? ?? ?? ?? 81 C3 ?? ?? ?? ?? 83 EC 08 C7 46 04 00 00 00 00
static const uint8_t kCtorB[] = {0x57,0x56,0x53,0x8B,0x74,0x24,0x10,0xE8,0,0,0,0,0x81,0xC3,0,0,0,0,0x83,0xEC,0x08,0xC7,0x46,0x04,0,0,0,0};
static const uint8_t kCtorM[] = {1,1,1,1,1,1,1,1,0,0,0,0,1,1,0,0,0,0,1,1,1,1,1,1,0,0,0,0};

// msg init sub_2ACA490: 56 53 E8 ?? ?? ?? ?? 81 C3 ?? ?? ?? ?? 83 EC 04 8B 74 24 10 8B 46 20 85 C0 74 22
static const uint8_t kInitB[] = {0x56,0x53,0xE8,0,0,0,0,0x81,0xC3,0,0,0,0,0x83,0xEC,0x04,0x8B,0x74,0x24,0x10,0x8B,0x46,0x20,0x85,0xC0,0x74,0x22};
static const uint8_t kInitM[] = {1,1,1,0,0,0,0,1,1,0,0,0,0,1,1,1,1,1,1,1,1,1,1,1,1,1,1};

// msg dtor sub_2AC8970: 57 56 E8 ?? ?? ?? ?? 81 C6 ?? ?? ?? ?? 53 8B 5C 24 10 8B 53 28
static const uint8_t kDtorB[] = {0x57,0x56,0xE8,0,0,0,0,0x81,0xC6,0,0,0,0,0x53,0x8B,0x5C,0x24,0x10,0x8B,0x53,0x28};
static const uint8_t kDtorM[] = {1,1,1,0,0,0,0,1,1,0,0,0,0,1,1,1,1,1,1,1,1};

static void* ScanSig(uintptr_t base, size_t size, const uint8_t* b, const uint8_t* m, size_t len) {
    if (size < len) return nullptr;
    const uint8_t* s = (const uint8_t*)base;
    const uint8_t* end = s + size - len;
    for (; s <= end; ++s) {
        bool ok = true;
        for (size_t i = 0; i < len; ++i)
            if (m[i] && s[i] != b[i]) { ok = false; break; }
        if (ok) return (void*)s;
    }
    return nullptr;
}

// Crash guard: a layout mismatch in the parse/writer calls faults to SIGSEGV;
// convert it to a skipped update instead of a crash.
static sigjmp_buf g_jmp;
static volatile sig_atomic_t g_inCall = 0;
static void CrashHandler(int sig) {
    if (g_inCall) siglongjmp(g_jmp, sig);
    raise(sig);
}
class CallGuard {
public:
    CallGuard() {
        struct sigaction sa = {};
        sa.sa_handler = CrashHandler;
        sigemptyset(&sa.sa_mask);
        sa.sa_flags = SA_RESETHAND;
        sigaction(SIGSEGV, &sa, &m_segv);
        sigaction(SIGBUS, &sa, &m_bus);
        g_inCall = 1;
    }
    ~CallGuard() {
        g_inCall = 0;
        sigaction(SIGSEGV, &m_segv, nullptr);
        sigaction(SIGBUS, &m_bus, nullptr);
    }
private:
    struct sigaction m_segv = {};
    struct sigaction m_bus = {};
};

// CUser-capture detour on the writer entry. Writer (__cdecl) prologue:
//   +0x00 call get_pc_thunk; +0x05 add eax,delta   (PIC)
//   +0x0A push ebp; +0x0B mov ebp,esp
//   +0x0D push edi; +0x0E push esi; +0x0F push ebx; +0x10 sub esp,0x3C
// Detour at +0x0D (frame established, a1=CUser at [ebp+8]); the stolen bytes are
// position-independent and run in the trampoline before resuming.
static constexpr size_t WRITER_PROLOGUE = 0x0D; // detour point offset
static constexpr size_t WRITER_STOLEN   = 6;    // 57 56 53 83 EC 3C
static constexpr size_t WRITER_RESUME   = WRITER_PROLOGUE + WRITER_STOLEN;

static std::atomic<bool> g_captureInstalled{false};
static uint8_t* g_writerStart = nullptr;
static uint8_t* g_hookPoint = nullptr;
static uint8_t  g_savedBytes[16];
static size_t   g_savedLen = 0;
static MemoryProtection g_protection;
static uint8_t* g_trampoline = nullptr;

// Recorded on the writer's natural entry. ebp+8 = a1 = CUser.
extern "C" void LivePlaytime_CaptureUser(int pUser) {
    if (pUser && !g_pUser.load(std::memory_order_acquire)) {
        g_pUser.store(pUser, std::memory_order_release);
        LOG("[Stats] Captured CUser=%p for live playtime updates", (void*)(uintptr_t)pUser);
    }
}

// Trampoline: run stolen bytes, then read CUser from [ebp+8] and call the
// capture hook, then resume. ebp is already valid at the hook point.
//   <stolen: push edi; push esi; push ebx; sub esp,0x3C>
//   pushad
//   push dword [ebp+8]        ; a1 = CUser
//   mov  eax, LivePlaytime_CaptureUser
//   call eax
//   add  esp, 4
//   popad
//   push <resume>
//   ret
static bool BuildTrampoline(uint8_t* hookPoint) {
    long ps = sysconf(_SC_PAGESIZE);
    g_trampoline = (uint8_t*)mmap(nullptr, ps, PROT_READ | PROT_WRITE | PROT_EXEC,
                                  MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (g_trampoline == MAP_FAILED) { g_trampoline = nullptr; return false; }

    uint8_t* p = g_trampoline;
    auto emit = [&](std::initializer_list<uint8_t> b) { for (uint8_t x : b) *p++ = x; };
    auto emit32 = [&](uint32_t v) { *p++=v&0xFF; *p++=(v>>8)&0xFF; *p++=(v>>16)&0xFF; *p++=(v>>24)&0xFF; };

    memcpy(p, hookPoint, WRITER_STOLEN);  // stolen prologue insns
    p += WRITER_STOLEN;

    emit({0x60});                                   // pushad
    emit({0xFF, 0x75, 0x08});                       // push dword [ebp+8]  (CUser)
    emit({0xB8}); emit32((uint32_t)(uintptr_t)&LivePlaytime_CaptureUser); // mov eax, hook
    emit({0xFF, 0xD0});                             // call eax
    emit({0x83, 0xC4, 0x04});                       // add esp, 4
    emit({0x61});                                   // popad

    uintptr_t resume = (uintptr_t)g_writerStart + WRITER_RESUME;
    emit({0x68}); emit32((uint32_t)resume);         // push resume
    emit({0xC3});                                   // ret
    return true;
}

// Resolve vtable and descriptor from RTTI + code analysis (survives Steam updates).
// 1. Find RTTI typestring for CProtoBufMsg<...Response> in .rodata
// 2. Scan .data.rel.ro for typeinfo (ptr to typestring at offset +4)
// 3. Scan .data.rel.ro for vtable header ({0, typeinfo_ptr}) -> vptr = header + 8
// 4. Find wrapper function that stores the vptr, extract descriptor from wrapper[1] store
static bool ResolveVtableAndDescriptor(uintptr_t base, size_t size) {
    // Step 1: find the RTTI name string
    static const char kRttiName[] = "12CProtoBufMsgI35CPlayer_GetLastPlayedTimes_ResponseE";
    const uint8_t* s = (const uint8_t*)base;
    const uint8_t* end = s + size - sizeof(kRttiName);
    uintptr_t nameAddr = 0;
    for (const uint8_t* p = s; p <= end; ++p) {
        if (memcmp(p, kRttiName, sizeof(kRttiName) - 1) == 0) {
            nameAddr = (uintptr_t)p;
            break;
        }
    }
    if (!nameAddr) {
        LOG("[Stats] LivePlaytime: RTTI name string not found");
        return false;
    }

    // Step 2: find typeinfo (scan for 4-byte pointer to nameAddr)
    uintptr_t tiAddr = 0;
    uint32_t nameVal = (uint32_t)nameAddr;
    for (const uint8_t* p = s; p <= end - 3; p += 4) {
        if (*(const uint32_t*)p == nameVal) {
            tiAddr = (uintptr_t)p - 4; // typeinfo = { vptr_to_typeinfo_class, name_ptr }
            break;
        }
    }
    if (!tiAddr) {
        LOG("[Stats] LivePlaytime: typeinfo not found for RTTI name at %p", (void*)nameAddr);
        return false;
    }

    // Step 3: find vtable header ({offset_to_top=0, typeinfo_ptr=tiAddr})
    uint32_t tiVal = (uint32_t)tiAddr;
    uintptr_t vptr = 0;
    for (const uint8_t* p = s + 4; p <= end - 3; p += 4) {
        if (*(const uint32_t*)p == tiVal && *(const uint32_t*)(p - 4) == 0) {
            vptr = (uintptr_t)p + 4; // skip past typeinfo_ptr -> first vfunc slot
            break;
        }
    }
    if (!vptr) {
        LOG("[Stats] LivePlaytime: vtable not found for typeinfo at %p", (void*)tiAddr);
        return false;
    }
    g_respWrapperVt = vptr;
    LOG("[Stats] LivePlaytime: RTTI-resolved vptr=%p (typeinfo=%p)", (void*)vptr, (void*)tiAddr);

    // Step 4: find descriptor pointer. The CProtoBufMsg wrapper stores
    // [0]=wrapper_vptr, [1]=&raw_response_vptr. Resolve the raw Response class's
    // vptr from its RTTI, then scan .data.rel.ro for a pointer to it.
    static const char kRawRttiName[] = "35CPlayer_GetLastPlayedTimes_Response";
    uintptr_t rawNameAddr = 0;
    for (const uint8_t* p = s; p <= end - sizeof(kRawRttiName); ++p) {
        if (memcmp(p, kRawRttiName, sizeof(kRawRttiName) - 1) == 0) {
            // Distinguish from the CProtoBufMsg wrapper's RTTI
            if (p > s && *(p - 1) == 'I') continue; // "...I35CPlayer..." is the wrapper
            rawNameAddr = (uintptr_t)p;
            break;
        }
    }
    if (!rawNameAddr) {
        LOG("[Stats] LivePlaytime: raw Response RTTI name not found");
        return false;
    }

    // Find raw typeinfo (pointer to rawNameAddr at offset +4 of typeinfo)
    uint32_t rawNameVal = (uint32_t)rawNameAddr;
    uintptr_t rawTiAddr = 0;
    for (const uint8_t* p = s; p <= end - 3; p += 4) {
        if (*(const uint32_t*)p == rawNameVal) {
            rawTiAddr = (uintptr_t)p - 4;
            break;
        }
    }
    if (!rawTiAddr) {
        LOG("[Stats] LivePlaytime: raw Response typeinfo not found");
        return false;
    }

    // Find raw vtable header ({0, rawTiAddr}) -> raw vptr = header + 8
    uint32_t rawTiVal = (uint32_t)rawTiAddr;
    uintptr_t rawVptr = 0;
    for (const uint8_t* p = s + 4; p <= end - 3; p += 4) {
        if (*(const uint32_t*)p == rawTiVal && *(const uint32_t*)(p - 4) == 0) {
            rawVptr = (uintptr_t)p + 4;
            break;
        }
    }
    if (!rawVptr) {
        LOG("[Stats] LivePlaytime: raw Response vtable not found");
        return false;
    }

    // Descriptor = pointer in .data.rel.ro whose value is rawVptr
    uint32_t rawVptrVal = (uint32_t)rawVptr;
    uintptr_t descAddr = 0;
    for (const uint8_t* p = s; p <= end - 3; p += 4) {
        if (*(const uint32_t*)p == rawVptrVal && (uintptr_t)p != (rawVptr - 8 + 4)) {
            // Skip the vtable header itself (which also contains rawVptr-8's neighborhood)
            descAddr = (uintptr_t)p;
            break;
        }
    }
    if (!descAddr) {
        LOG("[Stats] LivePlaytime: descriptor pointer not found for raw vptr %p", (void*)rawVptr);
        return false;
    }
    g_respDescriptor = descAddr;
    LOG("[Stats] LivePlaytime: RTTI-resolved descriptor=%p (rawVptr=%p)", (void*)descAddr, (void*)rawVptr);
    return true;
}

bool Resolve(uintptr_t base, size_t size, ParseFromArrayFn parse) {
    g_base = base;
    g_parseFromArray = parse;

    void* writer = ScanSig(base, size, kWriterB, kWriterM, sizeof(kWriterB));
    void* ctor   = ScanSig(base, size, kCtorB,   kCtorM,   sizeof(kCtorB));
    void* init   = ScanSig(base, size, kInitB,   kInitM,   sizeof(kInitB));
    void* dtor   = ScanSig(base, size, kDtorB,   kDtorM,   sizeof(kDtorB));

    if (!writer || !ctor || !init || !dtor) {
        LOG("[Stats] LivePlaytime: signature scan incomplete (writer=%p ctor=%p init=%p dtor=%p) -- live UI updates disabled",
            writer, ctor, init, dtor);
        return false;
    }

    g_writerStart = (uint8_t*)writer;
    g_msgCtor = (MsgCtorFn)ctor;
    g_msgInit = (MsgInitFn)init;
    g_msgDtor = (MsgDtorFn)dtor;

    if (!ResolveVtableAndDescriptor(base, size)) {
        LOG("[Stats] LivePlaytime: vtable/descriptor resolution failed -- live UI updates disabled");
        return false;
    }

    LOG("[Stats] LivePlaytime resolved: writer=%p ctor=%p init=%p dtor=%p",
        writer, ctor, init, dtor);
    return true;
}

bool InstallUserCapture() {
    if (!g_writerStart) return false;
    bool expected = false;
    if (!g_captureInstalled.compare_exchange_strong(expected, true)) return true;

    g_hookPoint = g_writerStart + WRITER_PROLOGUE;
    if (!BuildTrampoline(g_hookPoint)) {
        g_captureInstalled.store(false);
        return false;
    }
    g_savedLen = WRITER_STOLEN;
    memcpy(g_savedBytes, g_hookPoint, g_savedLen);
    if (!g_protection.Capture(g_hookPoint, g_savedLen) || !g_protection.MakeWritable()) {
        RemoveUserCapture();
        return false;
    }
    int32_t rel = (int32_t)((uintptr_t)g_trampoline - ((uintptr_t)g_hookPoint + 5));
    g_hookPoint[0] = 0xE9;
    memcpy(g_hookPoint + 1, &rel, 4);
    for (size_t i = 5; i < g_savedLen; ++i) g_hookPoint[i] = 0x90; // nop pad
    __builtin___clear_cache((char*)g_hookPoint, (char*)g_hookPoint + g_savedLen);
    if (!g_protection.Restore()) {
        RemoveUserCapture();
        return false;
    }
    LOG("[Stats] LivePlaytime CUser-capture detour installed at %p", g_hookPoint);
    return true;
}

bool RemoveUserCapture() {
    if (!g_captureInstalled.load(std::memory_order_acquire)) return true;
    if (g_protection.count) {
        if (!g_protection.MakeWritable()) {
            if (errno == ENOMEM && g_protection.AllPagesUnmapped()) {
                g_protection = {};
                g_captureInstalled.store(false, std::memory_order_release);
                return true;
            }
            return false;
        }
        memcpy(g_hookPoint, g_savedBytes, g_savedLen);
        __builtin___clear_cache((char*)g_hookPoint, (char*)g_hookPoint + g_savedLen);
        if (!g_protection.Restore()) return false;
    }
    g_protection = {};
    g_captureInstalled.store(false, std::memory_order_release);
    return true;
}

bool Ready() {
    return g_msgCtor && g_msgInit && g_msgDtor && g_parseFromArray &&
           g_pUser.load(std::memory_order_acquire) != 0;
}

void Apply(const std::vector<uint8_t>& respBody) {
    if (respBody.empty() || !Ready()) return;
    int pUser = g_pUser.load(std::memory_order_acquire);

    // CProtoBufMsg<CPlayer_GetLastPlayedTimes_Response> on the stack (sub_182F8A0):
    // ctor zeroes it, [0]=typed vtable, [1]=descriptor, init allocates the inner
    // MessageLite body at wrapper[8].
    uint32_t wrapper[WRAP_DWORDS] = {0};

    CallGuard guard;
    if (sigsetjmp(g_jmp, 1) != 0) {
        LOG("[Stats] LivePlaytime::Apply crashed in steamclient call -- skipped");
        return;
    }

    g_msgCtor((int)(uintptr_t)wrapper, 0, 0);
    wrapper[0] = (uint32_t)g_respWrapperVt;
    wrapper[1] = (uint32_t)g_respDescriptor;
    g_msgInit((int)(uintptr_t)wrapper);

    int inner = (int)wrapper[WRAP_INNER_SLOT];
    if (!inner) {
        LOG("[Stats] LivePlaytime::Apply: inner body alloc failed");
        return;
    }

    if (!g_parseFromArray((void*)(uintptr_t)inner, respBody.data(), (int)respBody.size())) {
        LOG("[Stats] LivePlaytime::Apply: ParseFromArray failed (%zu bytes)", respBody.size());
        g_msgDtor((int)(uintptr_t)wrapper);
        return;
    }

    // sub_182F840: v = *(inner+20); if (v) v += 4; writer(pUser, v, *(inner+12)).
    int arrayBase = *(int*)((uint8_t*)(uintptr_t)inner + RESP_OFF_GAMES_ARRAY);
    int count     = *(int*)((uint8_t*)(uintptr_t)inner + RESP_OFF_GAMES_COUNT);
    int games     = arrayBase ? (arrayBase + 4) : 0;

    if (games && count > 0) {
        auto writer = (WriterFn)(g_writerStart);
        writer(pUser, games, count);
        LOG("[Stats] LivePlaytime::Apply: pushed %d game(s) to live client map", count);
    } else {
        LOG("[Stats] LivePlaytime::Apply: no games parsed (count=%d)", count);
    }

    g_msgDtor((int)(uintptr_t)wrapper);
}

// ── Net-thread-safe queue ──────────────────────────────────────────────────
static std::queue<std::vector<uint8_t>> g_queue;
static std::mutex g_queueMutex;

void Queue(const std::vector<uint8_t>& respBody) {
    if (respBody.empty()) return;
    std::lock_guard<std::mutex> lock(g_queueMutex);
    g_queue.push(respBody);
}

void DrainOnNetThread() {
    if (!Ready()) return;
    std::vector<std::vector<uint8_t>> batch;
    {
        std::lock_guard<std::mutex> lock(g_queueMutex);
        while (!g_queue.empty()) {
            batch.push_back(std::move(g_queue.front()));
            g_queue.pop();
        }
    }
    for (auto& body : batch)
        Apply(body);
}

#endif // i386

} // namespace LivePlaytime
