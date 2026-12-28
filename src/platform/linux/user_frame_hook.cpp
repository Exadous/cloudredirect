#include "user_frame_hook.h"
#include "log.h"
#include "memory_protection.h"
#include "vtable_hook.h"

#include <atomic>
#include <cerrno>
#include <cstring>
#include <pthread.h>
#include <unistd.h>

namespace UserFrameHook {

// Same slot in every x86-64 and AArch64 client seen so far (1792618285 to 1797911173).
static constexpr size_t kFrameSlot = 39;
static constexpr size_t kBaseCallWindow = 0x80;

using FrameFn = uintptr_t(*)(void* user);

static std::atomic<FrameFn> g_original{nullptr};
static std::atomic<Callback> g_callback{nullptr};
static std::atomic<int> g_inCallback{0};
static void* g_user = nullptr;
static pthread_t g_thread{};
static void** g_vtable = nullptr;
static MemoryProtection g_protection;

bool CallsDirectly(const void* function, const void* target, size_t window) {
    const uintptr_t start = reinterpret_cast<uintptr_t>(function);
    const uintptr_t wanted = reinterpret_cast<uintptr_t>(target);
#if defined(__aarch64__)
    for (size_t i = 0; i + 4 <= window; i += 4) {
        uint32_t word = 0;
        if (!VtableHook::ReadMemory(reinterpret_cast<const void*>(start + i), &word, sizeof(word)))
            return false;
        if ((word >> 26) != 0x25) continue;  // bl
        const int64_t offset = static_cast<int64_t>(static_cast<int32_t>(word << 6) >> 6) * 4;
        if (start + i + offset == wanted) return true;
    }
#elif defined(__x86_64__)
    for (size_t i = 0; i + 5 <= window; ++i) {
        uint8_t code[5] = {};
        if (!VtableHook::ReadMemory(reinterpret_cast<const void*>(start + i), code, sizeof(code)))
            return false;
        if (code[0] != 0xE8) continue;  // call rel32
        int32_t offset = 0;
        memcpy(&offset, code + 1, sizeof(offset));
        if (start + i + 5 + offset == wanted) return true;
    }
#else
    (void)start; (void)wanted; (void)window;
#endif
    return false;
}

static uintptr_t HookedFrame(void* user) {
    // Only the callback is counted: Steam may exit from inside its own frame, and
    // Remove() must not wait for that.
    g_inCallback.fetch_add(1, std::memory_order_acquire);
    if (Callback callback = g_callback.load(std::memory_order_acquire);
        callback && user == g_user && pthread_equal(pthread_self(), g_thread))
        callback();
    g_inCallback.fetch_sub(1, std::memory_order_release);
    return g_original.load(std::memory_order_acquire)(user);
}

bool Install(void* user, void** userVtable, void** baseVtable, Callback callback) {
    if (g_vtable || !user || !userVtable || !baseVtable || !callback) return false;

    void* frame = nullptr;
    void* baseFrame = nullptr;
    if (!VtableHook::ReadMemory(&userVtable[kFrameSlot], &frame, sizeof(frame)) ||
        !VtableHook::ReadMemory(&baseVtable[kFrameSlot], &baseFrame, sizeof(baseFrame)) ||
        !frame || !baseFrame || frame == baseFrame ||
        !CallsDirectly(frame, baseFrame, kBaseCallWindow)) {
        LOG("[Stats] CUser frame function not recognized; new playtime waits for Steam's next request");
        return false;
    }

    if (!g_protection.Capture(&userVtable[kFrameSlot], sizeof(void*))) return false;
    g_vtable = userVtable;
    g_original.store(reinterpret_cast<FrameFn>(frame), std::memory_order_release);
    bool cleanOnFailure = false;
    if (!g_protection.MakeWritable(&cleanOnFailure)) {
        LOG("[Stats] CUser frame hook: page is not writable (errno=%d)", errno);
        if (cleanOnFailure) { g_vtable = nullptr; g_protection = {}; }
        else Remove();
        return false;
    }
    g_user = user;
    g_thread = pthread_self();
    g_callback.store(callback, std::memory_order_release);
    __atomic_store_n(&userVtable[kFrameSlot], reinterpret_cast<void*>(&HookedFrame), __ATOMIC_RELEASE);
    if (!g_protection.Restore()) {
        LOG("[Stats] CUser frame hook: could not restore page permissions; rolling back");
        Remove();
        return false;
    }
    LOG("[Stats] CUser frame hook installed");
    return true;
}

bool Remove() {
    g_callback.store(nullptr, std::memory_order_release);
    if (g_vtable) {
        if (g_protection.MakeWritable()) {
            void* expected = reinterpret_cast<void*>(&HookedFrame);
            __atomic_compare_exchange_n(&g_vtable[kFrameSlot], &expected,
                reinterpret_cast<void*>(g_original.load(std::memory_order_acquire)), false,
                __ATOMIC_RELEASE, __ATOMIC_RELAXED);
            if (!g_protection.Restore()) return false;
        } else if (errno != ENOMEM || !g_protection.AllPagesUnmapped()) {
            // Steam unmaps its client before the preload destructor runs; then
            // there is nothing left to restore.
            return false;
        }
        g_vtable = nullptr;
        g_protection = {};
    }
    for (int i = 0; i < 100 && g_inCallback.load(std::memory_order_acquire) > 0; ++i)
        usleep(10000);
    return g_inCallback.load(std::memory_order_acquire) == 0;
}

bool Active() { return g_callback.load(std::memory_order_acquire) != nullptr; }

} // namespace UserFrameHook
