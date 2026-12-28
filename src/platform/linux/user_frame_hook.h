#pragma once
#include <cstddef>
#include <cstdint>

// Calls back once per frame of Steam's CUser (about 20 times a second, also while
// Steam is idle), on the thread that owns it. 64-bit clients only.
namespace UserFrameHook {

using Callback = void(*)();

// Hook the frame function in CUser's vtable. Call on the thread that owns `user`.
// The slot is only used if CUser overrides it and calls CBaseUser's version of it
// near the start, as every known client does. Returns false and changes nothing
// otherwise.
bool Install(void* user, void** userVtable, void** baseVtable, Callback callback);
bool Remove();
bool Active();

// True if the code at `function` calls `target` directly within `window` bytes.
bool CallsDirectly(const void* function, const void* target, size_t window);

} // namespace UserFrameHook
