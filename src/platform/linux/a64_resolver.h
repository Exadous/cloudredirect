#pragma once

// Linux AArch64 steamclient resolver.
//
// Works on any mapped copy of the image (the live client, or a file loaded
// into a buffer by the tests), so it is portable code and is tested on x86-64
// hosts against an arm64 steamclient.so. Nothing here executes target code.
//
// Two techniques:
//  - Masked instruction-word patterns for small leaf helpers whose register
//    allocation is stable (protobuf array helpers, KeyValues setters).
//  - A forward register tracker for ADRP/ADD/MOV/LDR sequences. It finds the
//    call ReadConfigU64(cache, appId, 10, "quota", 0) by what the arguments
//    hold, which also yields the engine global (through its GOT slot) and the
//    CAppInfoCache offset without pinning instruction order or registers.
//
// Every result must be unique and is cross-checked; ambiguity fails closed.
#include "kv_resolver64.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <set>
#include <tuple>
#include <vector>

namespace LinuxA64 {

using LinuxKv64::Range;

inline uint32_t Word(uintptr_t at) {
    uint32_t w;
    std::memcpy(&w, reinterpret_cast<const void*>(at), sizeof(w));
    return w;
}

inline int64_t SignExtend(uint64_t value, unsigned bits) {
    const uint64_t m = uint64_t(1) << (bits - 1);
    value &= (uint64_t(1) << bits) - 1;
    return static_cast<int64_t>((value ^ m) - m);
}

// B / BL imm26.
inline bool IsB(uint32_t w) { return (w & 0xfc000000u) == 0x14000000u; }
inline bool IsBl(uint32_t w) { return (w & 0xfc000000u) == 0x94000000u; }
inline uintptr_t BranchTarget(uintptr_t pc, uint32_t w) {
    return pc + static_cast<uintptr_t>(SignExtend(w & 0x03ffffffu, 26) * 4);
}

struct Pattern {
    const uint32_t* words;
    const uint32_t* masks;  // nullptr: exact
    size_t count;
};

// Unique 4-byte-aligned match in executable ranges; 0 if absent or ambiguous.
inline uintptr_t UniqueWords(const std::vector<Range>& ranges, const Pattern& p) {
    uintptr_t found = 0;
    const size_t bytes = p.count * 4;
    for (const auto& r : ranges) {
        if (!r.executable || r.end <= r.begin || r.end - r.begin < bytes)
            continue;
        const uintptr_t first = (r.begin + 3) & ~uintptr_t(3);
        for (uintptr_t at = first; at + bytes <= r.end; at += 4) {
            const uint32_t m0 = p.masks ? p.masks[0] : 0xffffffffu;
            if ((Word(at) & m0) != p.words[0])
                continue;
            size_t i = 1;
            for (; i < p.count; ++i) {
                const uint32_t m = p.masks ? p.masks[i] : 0xffffffffu;
                if ((Word(at + 4 * i) & m) != p.words[i])
                    break;
            }
            if (i != p.count)
                continue;
            if (found)
                return 0;
            found = at;
        }
    }
    return found;
}

// --- Forward register tracker -------------------------------------------------

struct Value {
    enum Kind : uint8_t { None, Const, Load, Load2 };
    Kind kind = None;
    uintptr_t base = 0;  // Const: value. Load: address loaded from. Load2: address of the pointer.
    int64_t offset = 0;  // Load2 only: added after the second load.
};

using Regs = std::array<Value, 32>;

// Calls onCall(pc, target, regs) for every BL. Registers hold what the
// tracker could prove along straight-line code; branches reset state.
template <typename Fn>
void TrackCalls(const std::vector<Range>& ranges, Fn&& onCall) {
    for (const auto& r : ranges) {
        if (!r.executable || r.end <= r.begin)
            continue;
        Regs regs{};
        const uintptr_t first = (r.begin + 3) & ~uintptr_t(3);
        for (uintptr_t pc = first; pc + 4 <= r.end; pc += 4) {
            const uint32_t w = Word(pc);
            const unsigned rd = w & 31, rn = (w >> 5) & 31;
            if ((w & 0x9f000000u) == 0x90000000u) {  // ADRP
                const uint64_t imm = (((w >> 5) & 0x7ffffu) << 2) | ((w >> 29) & 3u);
                regs[rd] = {Value::Const, (pc & ~uintptr_t(0xfff)) +
                                               static_cast<uintptr_t>(SignExtend(imm, 21) * 4096), 0};
                continue;
            }
            if ((w & 0xff800000u) == 0x91000000u) {  // ADD Xd, Xn, #imm{, lsl 12}
                uint64_t imm = (w >> 10) & 0xfffu;
                if (w & (1u << 22))
                    imm <<= 12;
                Value v{};
                if (rn != 31 && regs[rn].kind == Value::Const)
                    v = {Value::Const, regs[rn].base + imm, 0};
                else if (rn != 31 && regs[rn].kind == Value::Load2)
                    v = {Value::Load2, regs[rn].base, regs[rn].offset + static_cast<int64_t>(imm)};
                if (rd != 31)
                    regs[rd] = v;
                continue;
            }
            if ((w & 0xffe0fc00u) == 0x8b000000u) {  // ADD Xd, Xn, Xm (no shift)
                const unsigned rm = (w >> 16) & 31;
                Value v{};
                const Value a = rn == 31 ? Value{} : regs[rn], b = rm == 31 ? Value{} : regs[rm];
                if (a.kind == Value::Load2 && b.kind == Value::Const)
                    v = {Value::Load2, a.base, a.offset + static_cast<int64_t>(b.base)};
                else if (b.kind == Value::Load2 && a.kind == Value::Const)
                    v = {Value::Load2, b.base, b.offset + static_cast<int64_t>(a.base)};
                else if (a.kind == Value::Const && b.kind == Value::Const)
                    v = {Value::Const, a.base + b.base, 0};
                if (rd != 31)
                    regs[rd] = v;
                continue;
            }
            if ((w & 0x7f800000u) == 0x52800000u) {  // MOVZ (32/64)
                uint64_t v = uint64_t((w >> 5) & 0xffffu) << (16 * ((w >> 21) & 3u));
                if (!(w & 0x80000000u))
                    v &= 0xffffffffu;
                if (rd != 31)
                    regs[rd] = {Value::Const, static_cast<uintptr_t>(v), 0};
                continue;
            }
            if ((w & 0x7f800000u) == 0x72800000u) {  // MOVK (32/64)
                const unsigned shift = 16 * ((w >> 21) & 3u);
                Value v{};
                if (rd != 31 && regs[rd].kind == Value::Const) {
                    uint64_t x = (regs[rd].base & ~(uint64_t(0xffff) << shift)) |
                                 (uint64_t((w >> 5) & 0xffffu) << shift);
                    if (!(w & 0x80000000u))
                        x &= 0xffffffffu;
                    v = {Value::Const, static_cast<uintptr_t>(x), 0};
                }
                if (rd != 31)
                    regs[rd] = v;
                continue;
            }
            if ((w & 0x7fe0ffe0u) == 0x2a0003e0u) {  // MOV Rd, Rm (ORR with ZR)
                const unsigned rm = (w >> 16) & 31;
                Value v = rm == 31 ? Value{Value::Const, 0, 0} : regs[rm];
                if (!(w & 0x80000000u) && v.kind != Value::Const)
                    v = {};
                else if (!(w & 0x80000000u))
                    v.base &= 0xffffffffu;
                if (rd != 31)
                    regs[rd] = v;
                continue;
            }
            if ((w & 0xffc00000u) == 0xf9400000u) {  // LDR Xt, [Xn, #imm]
                const uintptr_t imm = ((w >> 10) & 0xfffu) * 8;
                Value v{};
                if (rn != 31 && regs[rn].kind == Value::Const)
                    v = {Value::Load, regs[rn].base + imm, 0};
                else if (rn != 31 && regs[rn].kind == Value::Load && imm == 0)
                    v = {Value::Load2, regs[rn].base, 0};
                regs[rd] = rd == 31 ? Value{} : v;
                continue;
            }
            if (IsBl(w)) {
                onCall(pc, BranchTarget(pc, w), regs);
                for (unsigned i = 0; i <= 18; ++i)
                    regs[i] = {};
                regs[30] = {};
                continue;
            }
            if (IsB(w) || (w & 0xfffffc1fu) == 0xd65f0000u ||  // B, RET
                (w & 0xfffffc1fu) == 0xd61f0000u) {            // BR
                regs = Regs{};
                continue;
            }
            if ((w & 0xfffffc1fu) == 0xd63f0000u) {  // BLR
                for (unsigned i = 0; i <= 18; ++i)
                    regs[i] = {};
                regs[30] = {};
                continue;
            }
            if ((w & 0x1c000000u) == 0x14000000u)  // other branches, system
                continue;
            if ((w & 0x0a000000u) == 0x08000000u) {  // loads and stores
                const bool pair = (w & 0x38000000u) == 0x28000000u;
                const bool load = (w & (1u << 22)) != 0;
                if (load) {
                    regs[rd] = {};
                    if (pair)
                        regs[(w >> 10) & 31] = {};
                }
                const bool wbPair = pair && (((w >> 23) & 3u) == 1 || ((w >> 23) & 3u) == 3);
                const bool wbOne = !pair && (w & 0x3b200000u) == 0x38000000u &&
                                   (((w >> 10) & 3u) == 1 || ((w >> 10) & 3u) == 3);
                if ((wbPair || wbOne) && rn != 31)
                    regs[rn] = {};
                continue;
            }
            // Data processing: conservatively forget the destination.
            if (rd != 31)
                regs[rd] = {};
        }
    }
}

// --- C-string search in mapped ranges ---------------------------------------

inline std::vector<uintptr_t> FindCStrings(const std::vector<Range>& ranges, const char* s) {
    std::vector<uintptr_t> out;
    const size_t n = std::strlen(s) + 1;
    for (const auto& r : ranges) {
        if (r.end <= r.begin || r.end - r.begin < n + 1)
            continue;
        const auto* b = reinterpret_cast<const char*>(r.begin);
        const size_t len = r.end - r.begin;
        for (size_t i = 1; i + n <= len; ++i)
            if (b[i - 1] == '\0' && b[i] == s[0] && std::memcmp(b + i, s, n) == 0)
                out.push_back(r.begin + i);
    }
    return out;
}

// --- Protobuf array helpers ---------------------------------------------------

// MessageLite::SerializeToArray-style helper: GetCachedSize via vtable +0x50,
// then tail call with (msg, buffer, size).
inline uintptr_t FindSerializeToArray(const std::vector<Range>& ranges) {
    static constexpr uint32_t w[] = {0xa9be7bfd, 0x910003fd, 0xa90153f3, 0xaa0103f4, 0xaa0003f3,
                                     0xf9400001, 0xf9402821, 0xd63f0020, 0x2a0003e2, 0xaa1403e1,
                                     0xaa1303e0, 0xa94153f3, 0xa8c27bfd, 0x14000000};
    static constexpr uint32_t m[] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u,
                                     0xfc000000};
    return UniqueWords(ranges, {w, m, sizeof(w) / 4});
}

// MessageLite::ParseFromArray(const void*, int): sign-extends the size, Clear()
// via vtable +0x28, tail-calls the parser with mode 1. ParsePartialFromArray is
// the same code with mode 3 and does not match.
inline uintptr_t FindParseFromArray(const std::vector<Range>& ranges) {
    static constexpr uint32_t w[] = {0xa9bc7bfd, 0x93407c42, 0x910003fd, 0xa90153f3, 0xaa0003f3,
                                     0x9100c3e0, 0xf90013f5, 0x94000000, 0xf9400260, 0xa94353f5,
                                     0xf9401401, 0xaa1303e0, 0xd63f0020, 0xaa1303e2, 0xaa1503e0,
                                     0xaa1403e1, 0x52800023, 0xa94153f3, 0xf94013f5, 0xa8c47bfd,
                                     0x14000000};
    static constexpr uint32_t m[] = {~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, 0xfc000000, ~0u, ~0u, ~0u,
                                     ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, 0xfc000000};
    return UniqueWords(ranges, {w, m, sizeof(w) / 4});
}

// --- CAppInfoCache / KeyValues ------------------------------------------------

inline bool InRange(const std::vector<Range>& ranges, uintptr_t at, size_t len, bool exec, bool write) {
    return LinuxKv64::Contains(ranges, at, len, exec, write);
}

// KeyValues::SetInt / SetUint64: clear the old value, store, set type (2 / 7).
inline uintptr_t FindKvSetter(const std::vector<Range>& ranges, bool u64) {
    static constexpr uint32_t m[] = {0xff00001f, ~0u, ~0u, ~0u, ~0u, ~0u, 0xfc000000,
                                     ~0u, ~0u, ~0u, ~0u, ~0u};
    static constexpr uint32_t wInt[] = {0xb4000000, 0xa9be7bfd, 0x910003fd, 0xa90153f3, 0xaa0003f3,
                                        0x2a0103f4, 0x94000000, 0x39404e60, 0x52800041, 0xb9000274,
                                        0x331f0c20, 0x39004e60};
    static constexpr uint32_t wU64[] = {0xb4000000, 0xa9be7bfd, 0x910003fd, 0xa90153f3, 0xaa0003f3,
                                        0xaa0103f4, 0x94000000, 0x39404e60, 0x528000e1, 0xf9000274,
                                        0x331f0c20, 0x39004e60};
    return UniqueWords(ranges, {u64 ? wU64 : wInt, m, 12});
}

// KeyValues::SetString: clear, copy, then type 1.
inline uintptr_t FindKvSetString(const std::vector<Range>& ranges) {
    static constexpr uint32_t w[] = {0xb4000000, 0xa9bd7bfd, 0x910003fd, 0xa90153f3, 0xaa0103f4,
                                     0xaa0003f3, 0xa9025bf5, 0xaa0003f6, 0x94000000, 0xb4000014,
                                     0xaa1403e0, 0x94000000};
    static constexpr uint32_t m[] = {0xff00001f, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, ~0u, 0xfc000000,
                                     0xff00001f, ~0u, 0xfc000000};
    const uintptr_t at = UniqueWords(ranges, {w, m, sizeof(w) / 4});
    if (!at || !InRange(ranges, at, 0xc0, true, false))
        return 0;
    // ... ldrb w0,[x19,#0x13]; mov w1,#1; bfi w0,w1,#1,#4; strb w0,[x19,#0x13]
    for (uintptr_t p = at + 0x30; p + 16 <= at + 0xc0; p += 4)
        if (Word(p) == 0x39404e60 && Word(p + 4) == 0x52800021 && Word(p + 8) == 0x331f0c20 &&
            Word(p + 12) == 0x39004e60)
            return at;
    return 0;
}

// Read-only FindKey wrapper: mov x3,#0 / mov w2,#0 (either order), b FindKey.
inline uintptr_t FindKeyFromWrapper(const std::vector<Range>& ranges, uintptr_t wrapper) {
    if (!InRange(ranges, wrapper, 12, true, false))
        return 0;
    const uint32_t a = Word(wrapper), b = Word(wrapper + 4), c = Word(wrapper + 8);
    const bool movs = (a == 0xd2800003 && b == 0x52800002) || (a == 0x52800002 && b == 0xd2800003);
    if (!movs || !IsB(c))
        return 0;
    const uintptr_t target = BranchTarget(wrapper + 8, c);
    return InRange(ranges, target, 4, true, false) ? target : 0;
}

// Slot an entry loads through its first ADRP: ADRP Xd, page / LDR Xd, [Xd, #imm].
// KeyValues lookups open by reading the same counter this way.
inline uintptr_t FirstPageLoad(const std::vector<Range>& ranges, uintptr_t fn, size_t window) {
    if (!InRange(ranges, fn, window, true, false))
        return 0;
    for (uintptr_t p = fn; p < fn + window; p += 4) {
        const uint32_t w = Word(p);
        if ((w & 0x9f000000u) != 0x90000000u)  // ADRP
            continue;
        const unsigned rd = w & 31;
        const uint64_t imm = (((w >> 5) & 0x7ffffu) << 2) | ((w >> 29) & 3u);
        const uintptr_t page = (p & ~uintptr_t(0xfff)) + static_cast<uintptr_t>(SignExtend(imm, 21) * 4096);
        for (uintptr_t q = p + 4; q < fn + window; q += 4) {
            const uint32_t l = Word(q);
            if ((l & 0xffc00000u) == 0xf9400000u && ((l >> 5) & 31u) == rd && (l & 31u) == rd)
                return page + ((l >> 10) & 0xfffu) * 8;
        }
        return 0;
    }
    return 0;
}

inline bool HasWord(uintptr_t fn, size_t window, uint32_t value, uint32_t mask = ~0u) {
    for (uintptr_t p = fn; p < fn + window; p += 4)
        if ((Word(p) & mask) == value)
            return true;
    return false;
}

static constexpr uint32_t kMovW1Slash = 0x528005e1;  // mov w1, #'/'
static constexpr uint32_t kAndW2Byte = 0x12001c40;   // and wN, w2, #0xff (keeps the create flag)
static constexpr uint32_t kAndW2ByteMask = 0xffffffe0;

// Newer clients: ReadConfigU64 calls a find-only lookup (no create flag),
// usually through a `b` thunk, instead of the FindKey wrapper. FindKey is the
// one function that opens with `sub sp, sp, #imm`, loads the lookup's counter,
// keeps the create flag and splits the key path on '/'.
inline uintptr_t FindKeyFromLookup(const std::vector<Range>& ranges, uintptr_t call) {
    if (!InRange(ranges, call, 4, true, false))
        return 0;
    const uintptr_t lookup = IsB(Word(call)) ? BranchTarget(call, Word(call)) : call;
    const uintptr_t counter = FirstPageLoad(ranges, lookup, 0x20);
    if (!counter || !InRange(ranges, lookup, 0x100, true, false) ||
        !HasWord(lookup, 0x100, kMovW1Slash) || HasWord(lookup, 0x40, kAndW2Byte, kAndW2ByteMask))
        return 0;
    uintptr_t found = 0;
    for (const auto& r : ranges) {
        if (!r.executable)
            continue;
        for (uintptr_t p = (r.begin + 3) & ~uintptr_t(3); p + 0x100 <= r.end; p += 4) {
            if ((Word(p) & 0xff8003ffu) != 0xd10003ffu || p == lookup)  // sub sp, sp, #imm
                continue;
            if (FirstPageLoad(ranges, p, 0x20) != counter || !HasWord(p, 0x40, kAndW2Byte, kAndW2ByteMask) ||
                !HasWord(p, 0x100, kMovW1Slash))
                continue;
            if (found)
                return 0;
            found = p;
        }
    }
    return found;
}

// --- Live playtime writer ----------------------------------------------------

struct PlaytimeWriter {
    uintptr_t setter = 0;  // CUser::SetAppLastPlayedTime(this, appId, time)
    uintptr_t writer = 0;  // writer(CUser*, Game** games, int count)
};

static constexpr uint32_t kCallbackLastPlayed = 1020070;
static constexpr uint32_t kCallbackMinutesPlayed = 1020046;

// STP X29, X30, [SP, #-n]!: the frame setup a writer starts with.
inline bool IsFramePush(uint32_t w) { return (w & 0xffc07fffu) == 0xa9807bfdu; }

// Where a 32-bit constant is built: MOVZ Wd, #lo then MOVK Wd, #hi, lsl 16
// within the next few instructions. Compilers hoist callback ids into
// callee-saved registers, so the anchor is the materialization, not the
// register that holds it at the call.
inline std::vector<uintptr_t> FindConstant32(const std::vector<Range>& ranges, uint32_t value) {
    std::vector<uintptr_t> out;
    const uint32_t movz = 0x52800000u | ((value & 0xffffu) << 5);
    const uint32_t movk = 0x72a00000u | ((value >> 16) << 5);
    for (const auto& r : ranges) {
        if (!r.executable)
            continue;
        for (uintptr_t p = (r.begin + 3) & ~uintptr_t(3); p + 4 <= r.end; p += 4) {
            const uint32_t w = Word(p);
            if ((w & ~31u) != movz)
                continue;
            for (uintptr_t q = p + 4; q < p + 28 && q + 4 <= r.end; q += 4)
                if (Word(q) == (movk | (w & 31u))) {
                    out.push_back(p);
                    break;
                }
        }
    }
    return out;
}

// Same anchors as x86-64. The setter opens with `cmp w1, #0x301` and builds
// callback id 1020070; the writer is the setter's caller that builds 1020046,
// opens with a frame push and checks the count (`cmp w2, #0`).
inline bool FindPlaytimeWriter(const std::vector<Range>& ranges, PlaytimeWriter& out) {
    const auto lastPlayed = FindConstant32(ranges, kCallbackLastPlayed);
    const auto minutes = FindConstant32(ranges, kCallbackMinutesPlayed);
    auto anyIn = [](const std::vector<uintptr_t>& pcs, uintptr_t lo, uintptr_t hi) {
        for (uintptr_t pc : pcs)
            if (pc > lo && pc <= hi)
                return true;
        return false;
    };

    uintptr_t setter = 0;
    for (const auto& r : ranges) {
        if (!r.executable)
            continue;
        for (uintptr_t p = (r.begin + 3) & ~uintptr_t(3); p + 4 <= r.end; p += 4) {
            if (Word(p) != 0x710c043fu || !anyIn(lastPlayed, p, p + 0x140))  // cmp w1, #0x301
                continue;
            if (setter)
                return false;
            setter = p;
        }
    }
    if (!setter)
        return false;

    uintptr_t writer = 0;
    for (const auto& r : ranges) {
        if (!r.executable)
            continue;
        for (uintptr_t p = (r.begin + 3) & ~uintptr_t(3); p + 4 <= r.end; p += 4) {
            const uint32_t w = Word(p);
            if (!IsBl(w) || BranchTarget(p, w) != setter)
                continue;
            uintptr_t start = 0;
            for (uintptr_t q = p; q >= r.begin && q + 0x100 >= p; q -= 4)
                if (IsFramePush(Word(q))) {
                    start = q;
                    break;
                }
            if (!start)
                continue;
            bool countCheck = false;
            for (uintptr_t q = start + 4; q < start + 0x14 && q < p; q += 4)
                countCheck |= Word(q) == 0x7100005fu;  // cmp w2, #0
            if (!countCheck || !anyIn(minutes, start, p + 0x240))
                continue;
            if (writer && writer != start)
                return false;
            writer = start;
        }
    }
    if (!writer)
        return false;
    out = {setter, writer};
    return true;
}

inline bool Resolve(const std::vector<Range>& ranges, LinuxKv64::Addresses& out) {
    LinuxKv64::Addresses addrs;
    addrs.setInt = FindKvSetter(ranges, false);
    addrs.setU64 = FindKvSetter(ranges, true);
    addrs.setString = FindKvSetString(ranges);
    if (!addrs.setInt || !addrs.setU64 || !addrs.setString)
        return false;
    // All three setters first release the old value through the same helper.
    const uintptr_t clearInt = BranchTarget(addrs.setInt + 24, Word(addrs.setInt + 24));
    if (clearInt != BranchTarget(addrs.setU64 + 24, Word(addrs.setU64 + 24)) ||
        clearInt != BranchTarget(addrs.setString + 32, Word(addrs.setString + 32)))
        return false;

    const auto quota = FindCStrings(ranges, "quota");
    if (quota.empty())
        return false;
    const std::set<uintptr_t> quotaSet(quota.begin(), quota.end());
    std::set<std::tuple<uintptr_t, uintptr_t, int64_t>> calls;  // target, GOT slot, cache offset
    TrackCalls(ranges, [&](uintptr_t, uintptr_t target, const Regs& r) {
        if (r[2].kind == Value::Const && r[2].base == 10 && r[3].kind == Value::Const &&
            quotaSet.count(r[3].base) && r[0].kind == Value::Load2)
            calls.emplace(target, r[0].base, r[0].offset);
    });
    if (calls.size() != 1)
        return false;
    const auto [readConfig, gotSlot, cacheOffset] = *calls.begin();
    // The GOT is read-only after RELRO in a live process; it only has to be
    // data. The engine global it points to must be writable.
    if (cacheOffset <= 0 || cacheOffset > 0x100000 || !InRange(ranges, gotSlot, 8, false, false) ||
        InRange(ranges, gotSlot, 8, true, false) ||
        !InRange(ranges, readConfig, 0x100, true, false))
        return false;
    uintptr_t engineGlobal = 0;
    std::memcpy(&engineGlobal, reinterpret_cast<const void*>(gotSlot), sizeof(engineGlobal));
    if (!InRange(ranges, engineGlobal, sizeof(void*), false, true))
        return false;

    // ReadConfigU64 walks the per-app tree: ldr wN,[x0,#root] ... ldr xM,[x0,#nodes]
    // with 32-byte nodes (sbfiz #5), then calls GetSection and the FindKey wrapper
    // (older clients) or a find-only lookup (newer clients).
    uint32_t root = 0, nodes = 0;
    bool stride32 = false;
    uintptr_t section = 0, findKey = 0;
    for (uintptr_t p = readConfig; p < readConfig + 0x100; p += 4) {
        const uint32_t w = Word(p);
        if (!root && (w & 0xffc003e0u) == 0xb9400000u)  // LDR Wt, [X0, #imm]
            root = ((w >> 10) & 0xfffu) * 4;
        else if (root && !nodes && (w & 0xffc003e0u) == 0xf9400000u)  // LDR Xt, [X0, #imm]
            nodes = ((w >> 10) & 0xfffu) * 8;
        else if ((w & 0xffff0000u) == 0x937b0000u && ((w >> 10) & 63u) == 31)  // SBFIZ Xd, Xn, #5, #32
            stride32 = true;
        else if (IsBl(w)) {
            const uintptr_t target = BranchTarget(p, w);
            if (!InRange(ranges, target, 12, true, false))
                continue;
            if (!section && (Word(target) & 0xff8003ffu) == 0x7100003fu)  // cmp w1, #imm
                section = target;
            else if (!findKey) {
                findKey = FindKeyFromWrapper(ranges, target);
                if (!findKey)
                    findKey = FindKeyFromLookup(ranges, target);
            }
        }
        if (Word(p) == 0xd65f03c0 && section && findKey)
            break;
    }
    if (!root || !nodes || root == nodes || !stride32 || !section || !findKey)
        return false;

    addrs.engineGlobal = engineGlobal;
    addrs.cacheOffset = static_cast<uint32_t>(cacheOffset);
    addrs.readConfig = readConfig;
    addrs.getSection = section;
    addrs.findKey = findKey;
    addrs.treeRootOffset = root;
    addrs.treeNodesOffset = nodes;
    out = addrs;
    return true;
}

} // namespace LinuxA64
