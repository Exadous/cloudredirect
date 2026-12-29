// The CUser frame hook must deliver on the right thread and object only, refuse a
// slot it does not recognize, and leave Steam's vtable as it found it.
#include "user_frame_hook.h"

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

#define CHECK(expression) do { if (!(expression)) { \
    std::fprintf(stderr, "Failed at line %d: %s\n", __LINE__, #expression); std::exit(1); } } while (false)

static constexpr size_t kSlot = 39;
static constexpr size_t kSlots = 42;

static volatile int g_baseCalls = 0;
static volatile int g_frameCalls = 0;
static int g_callbacks = 0;
static void* g_lastUser = nullptr;
static bool g_removeInsideFrame = false;
static bool g_removed = false;

// Apart from each other, so that the search for the base call ends inside its function.
#define FAKE_STEAM_FUNCTION __attribute__((noinline, aligned(256))) static

FAKE_STEAM_FUNCTION uintptr_t BaseFrame(void*) { g_baseCalls = g_baseCalls + 1; return 1; }
FAKE_STEAM_FUNCTION uintptr_t Frame(void* user) {
    BaseFrame(user);
    g_frameCalls = g_frameCalls + 1;
    g_lastUser = user;
    if (g_removeInsideFrame) g_removed = UserFrameHook::Remove();
    return 0x1234;
}
FAKE_STEAM_FUNCTION uintptr_t FrameWithoutBase(void*) { g_frameCalls = g_frameCalls + 1; return 2; }
static void Callback() { ++g_callbacks; }

struct Table {
    void** slots;
    size_t size = static_cast<size_t>(sysconf(_SC_PAGESIZE));
    explicit Table(uintptr_t (*frame)(void*)) {
        slots = static_cast<void**>(mmap(nullptr, size, PROT_READ | PROT_WRITE,
                                         MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
        CHECK(slots != MAP_FAILED);
        for (size_t i = 0; i < kSlots; ++i) slots[i] = reinterpret_cast<void*>(&BaseFrame);
        slots[kSlot] = reinterpret_cast<void*>(frame);
        CHECK(mprotect(slots, size, PROT_READ) == 0);
    }
    ~Table() { if (slots) munmap(slots, size); }
    uintptr_t Call(void* user) const {
        return reinterpret_cast<uintptr_t (*)(void*)>(__atomic_load_n(&slots[kSlot], __ATOMIC_ACQUIRE))(user);
    }
    bool Holds(uintptr_t (*frame)(void*)) const { return slots[kSlot] == reinterpret_cast<void*>(frame); }
    bool ReadOnly() const {  // the kernel refuses to write into the page
        int fds[2];
        CHECK(pipe(fds) == 0 && write(fds[1], "x", 1) == 1);
        const bool refused = read(fds[0], slots, 1) < 0;
        close(fds[0]);
        close(fds[1]);
        return refused;
    }
};

int main() {
    int user = 0, otherUser = 0;
    Table base(&BaseFrame);

    // Unknown functions are left alone.
    for (auto* frame : {&BaseFrame, &FrameWithoutBase}) {
        Table table(frame);
        CHECK(!UserFrameHook::Install(&user, table.slots, base.slots, &Callback));
        CHECK(table.Holds(frame) && table.ReadOnly() && !UserFrameHook::Active());
    }
    Table table(&Frame);
    CHECK(!UserFrameHook::Install(&user, table.slots, nullptr, &Callback));
    CHECK(UserFrameHook::Remove());

    // Delivers for this user on this thread; Steam's function always runs.
    CHECK(UserFrameHook::Install(&user, table.slots, base.slots, &Callback));
    CHECK(UserFrameHook::Active() && !table.Holds(&Frame) && table.ReadOnly());
    CHECK(!UserFrameHook::Install(&user, table.slots, base.slots, &Callback));
    CHECK(table.Call(&user) == 0x1234 && g_callbacks == 1 && g_frameCalls == 1 && g_lastUser == &user);
    CHECK(table.Call(&otherUser) == 0x1234 && g_callbacks == 1 && g_frameCalls == 2 && g_lastUser == &otherUser);
    std::thread([&] { CHECK(table.Call(&user) == 0x1234); }).join();
    CHECK(g_callbacks == 1 && g_frameCalls == 3);

    // Removal restores the table and stops the callback.
    CHECK(UserFrameHook::Remove() && UserFrameHook::Remove());
    CHECK(!UserFrameHook::Active() && table.Holds(&Frame) && table.ReadOnly());
    CHECK(table.Call(&user) == 0x1234 && g_callbacks == 1);

    // Steam can exit from inside its own frame: removal must not wait for it.
    CHECK(UserFrameHook::Install(&user, table.slots, base.slots, &Callback));
    g_removeInsideFrame = true;
    const auto start = std::chrono::steady_clock::now();
    CHECK(table.Call(&user) == 0x1234 && g_removed && table.Holds(&Frame) && g_callbacks == 2);
    CHECK(std::chrono::steady_clock::now() - start < std::chrono::milliseconds(500));
    g_removeInsideFrame = false;

    // Steam unmaps its client before our cleanup runs.
    CHECK(UserFrameHook::Install(&user, table.slots, base.slots, &Callback));
    CHECK(munmap(table.slots, table.size) == 0);
    table.slots = nullptr;
    CHECK(UserFrameHook::Remove() && !UserFrameHook::Active());

    std::puts("CUser frame hook tests passed");
}
