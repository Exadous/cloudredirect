// AArch64 steamclient resolver checks. Portable: runs on any 64-bit host.
//   linux_a64_resolver_tests                      synthetic code only
//   linux_a64_resolver_tests /path/steamclient.so also resolves an arm64 Steam ELF
#include "a64_resolver.h"

#include <cstdlib>
#include <cstring>
#include <elf.h>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <iterator>
#include <sys/mman.h>
#include <vector>

static void Require(bool ok, const char* message) {
    if (!ok) {
        std::cerr << message << '\n';
        std::exit(1);
    }
}

static uint32_t Bl(uintptr_t from, uintptr_t to) {
    return 0x94000000u | (static_cast<uint32_t>((to - from) / 4) & 0x03ffffffu);
}
static uint32_t B(uintptr_t from, uintptr_t to) {
    return 0x14000000u | (static_cast<uint32_t>((to - from) / 4) & 0x03ffffffu);
}
static uint32_t Adrp(unsigned rd, int64_t pages) {
    const uint32_t imm = static_cast<uint32_t>(pages) & 0x1fffff;
    return 0x90000000u | ((imm & 3) << 29) | ((imm >> 2) << 5) | rd;
}

struct Image {
    uint8_t* mem = nullptr;
    size_t size = 0;
    uintptr_t base() const { return reinterpret_cast<uintptr_t>(mem); }
    void put(size_t off, std::initializer_list<uint32_t> words) {
        for (uint32_t w : words) {
            std::memcpy(mem + off, &w, 4);
            off += 4;
        }
    }
};

// Code page 0 (+ helpers on page 1), writable data page 2 (engine global), read-only
// page 3 (strings and the GOT slot, as after RELRO).
static void Synthetic() {
    Image im;
    im.size = 4 * 4096;
    im.mem = static_cast<uint8_t*>(
        mmap(nullptr, im.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    Require(im.mem != MAP_FAILED, "mmap failed");
    // The tracker uses page-relative ADRP; keep the image page aligned.
    const uintptr_t b = im.base();
    const uintptr_t code = b, helpers = b + 4096, data = b + 2 * 4096, strings = b + 3 * 4096;
    std::memcpy(im.mem + 3 * 4096 + 7, "\0quota\0maxnumfiles", 19);
    const uintptr_t quota = strings + 8;
    const uintptr_t slot = strings + 0x40, engineVar = data + 0x40;
    std::memcpy(im.mem + 3 * 4096 + 0x40, &engineVar, sizeof(engineVar));

    const uintptr_t readConfig = helpers + 0x000, section = helpers + 0x200, wrapper = helpers + 0x240;
    const uintptr_t findKey = helpers + 0x280, clear = helpers + 0x2c0;
    const uintptr_t setInt = helpers + 0x300, setU64 = helpers + 0x380, setString = helpers + 0x400;

    // Quota method: engine via GOT, cache at +0x13c0, ReadConfigU64(cache, appId, 10, "quota", 0).
    im.put(0x40, {0xa9ba7bfd, 0x910003fd, Adrp(21, 3), 0xf94022b5, 0x2a0103f4, 0xd2827818,
                  Adrp(25, 3), 0x91002339, 0xf94002b3, 0x8b180273, 0xaa1303e0, 0x2a1403e1,
                  0x91000323, 0xd2800004, 0x52800142});
    im.put(0x7c, {Bl(code + 0x7c, readConfig), 0xd65f03c0});
    // ReadConfigU64: tree at +0x68/+0x80, 32-byte nodes, GetSection, FindKey wrapper.
    im.put(0x1000, {0xa9be7bfd, 0xb9406805, 0xf9404002, 0x937b7ca5, 0x52800141});
    im.put(0x1014, {Bl(readConfig + 0x14, section), Bl(readConfig + 0x18, wrapper), 0xd65f03c0});
    im.put(0x1200, {0x7100183f, 0xd65f03c0});
    im.put(0x1240, {0xd2800003, 0x52800002, B(wrapper + 8, findKey)});
    im.put(0x1280, {0xd65f03c0});
    im.put(0x12c0, {0xd65f03c0});
    im.put(0x1300, {0xb40001e0, 0xa9be7bfd, 0x910003fd, 0xa90153f3, 0xaa0003f3, 0x2a0103f4,
                    Bl(setInt + 24, clear), 0x39404e60, 0x52800041, 0xb9000274, 0x331f0c20, 0x39004e60,
                    0xd65f03c0});
    im.put(0x1380, {0xb40001e0, 0xa9be7bfd, 0x910003fd, 0xa90153f3, 0xaa0003f3, 0xaa0103f4,
                    Bl(setU64 + 24, clear), 0x39404e60, 0x528000e1, 0xf9000274, 0x331f0c20, 0x39004e60,
                    0xd65f03c0});
    im.put(0x1400, {0xb40005a0, 0xa9bd7bfd, 0x910003fd, 0xa90153f3, 0xaa0103f4, 0xaa0003f3,
                    0xa9025bf5, 0xaa0003f6, Bl(setString + 32, clear), 0xb40004b4, 0xaa1403e0,
                    Bl(setString + 44, clear), 0xd503201f, 0xd503201f, 0xd503201f, 0x39404e60,
                    0x52800021, 0x331f0c20, 0x39004e60, 0xd65f03c0});

    std::vector<LinuxA64::Range> ranges = {{code, data, true, false},
                                           {data, strings, false, true},
                                           {strings, b + im.size, false, false}};
    LinuxKv64::Addresses a;
    Require(LinuxA64::Resolve(ranges, a), "synthetic image not resolved");
    Require(a.engineGlobal == engineVar && a.cacheOffset == 0x13c0 && a.readConfig == readConfig &&
                a.getSection == section && a.findKey == findKey && a.setInt == setInt &&
                a.setU64 == setU64 && a.setString == setString && a.treeRootOffset == 0x68 &&
                a.treeNodesOffset == 0x80,
            "synthetic image resolved to wrong addresses");

    // A second, different ReadConfig call for "quota" makes the target ambiguous.
    im.put(0x200, {Adrp(21, 3), 0xf94022b5, 0xd2827818, Adrp(25, 3), 0x91002339, 0xf94002b3,
                   0x8b180273, 0xaa1303e0, 0x91000323, 0x52800142, Bl(code + 0x228, section), 0xd65f03c0});
    Require(!LinuxA64::Resolve(ranges, a), "ambiguous ReadConfig call accepted");
    im.put(0x200, {0xd65f03c0});
    Require(LinuxA64::Resolve(ranges, a), "restored image not resolved");

    // Setters that release through different helpers are rejected.
    im.put(0x1300 + 24, {Bl(setInt + 24, findKey)});
    Require(!LinuxA64::Resolve(ranges, a), "inconsistent setter accepted");
    im.put(0x1300 + 24, {Bl(setInt + 24, clear)});

    // The engine global must be writable.
    const uintptr_t codeAddr = code;
    std::memcpy(im.mem + 3 * 4096 + 0x40, &codeAddr, sizeof(codeAddr));
    Require(!LinuxA64::Resolve(ranges, a), "read-only engine global accepted");
    std::memcpy(im.mem + 3 * 4096 + 0x40, &engineVar, sizeof(engineVar));
    Require(LinuxA64::Resolve(ranges, a), "restored engine global not resolved");
    // A GOT slot in executable memory is not data.
    std::vector<LinuxA64::Range> execSlot = {{code, data, true, false},
                                             {data, strings, false, true},
                                             {strings, b + im.size, true, false}};
    Require(!LinuxA64::Resolve(execSlot, a), "executable GOT slot accepted");

    // Newer clients: ReadConfigU64 calls a find-only lookup through a `b` thunk;
    // FindKey is found by its shape: same counter load, create flag, '/' split.
    const uintptr_t thunk = helpers + 0x4c0, lookup = helpers + 0x500, newFindKey = helpers + 0x600;
    im.put(0x14c0, {B(thunk, lookup)});
    // sub sp,#0x460 ; adrp x2,counter page ; ldr x2,[x2,#0x80] ; mov w1,#'/' ; ret
    im.put(0x1500, {0xd11183ff, Adrp(2, 2), 0xf9404042, 0x528005e1, 0xd65f03c0});
    // sub sp,#0x480 ; adrp x4 ; ldr x4,[x4,#0x80] ; and w27,w2,#0xff ; mov w1,#'/' ; ret
    im.put(0x1600, {0xd11203ff, Adrp(4, 2), 0xf9404084, 0x12001c5b, 0x528005e1, 0xd65f03c0});
    im.put(0x1018, {Bl(readConfig + 0x18, thunk)});
    Require(LinuxA64::Resolve(ranges, a) && a.findKey == newFindKey && a.getSection == section,
            "FindKey behind a find-only lookup not resolved");
    // A second FindKey-shaped function is ambiguous.
    im.put(0x1700, {0xd11203ff, Adrp(4, 2), 0xf9404084, 0x12001c5b, 0x528005e1, 0xd65f03c0});
    Require(!LinuxA64::Resolve(ranges, a), "ambiguous FindKey accepted");
    im.put(0x1700, {0xd65f03c0});
    // Without the create flag or the '/' split it is not FindKey.
    im.put(0x160c, {0xd503201f});
    Require(!LinuxA64::Resolve(ranges, a), "FindKey without create flag accepted");
    im.put(0x160c, {0x12001c5b, 0xd503201f});
    Require(!LinuxA64::Resolve(ranges, a), "FindKey without '/' split accepted");
    im.put(0x1610, {0x528005e1});
    Require(LinuxA64::Resolve(ranges, a) && a.findKey == newFindKey, "restored FindKey not resolved");
    munmap(im.mem, im.size);
}

// SetAppLastPlayedTime and the GetLastPlayedTimes writer.
static void SyntheticPlaytime() {
    Image im;
    im.size = 2 * 4096;
    im.mem = static_cast<uint8_t*>(
        mmap(nullptr, im.size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    Require(im.mem != MAP_FAILED, "mmap failed");
    const uintptr_t b = im.base(), setter = b + 0x100, writer = b + 0x400, post = b + 0x800;
    im.put(0x800, {0xd65f03c0});
    // setter: cmp w1,#0x301 ; b.eq ; frame ; mov w1,#0x90a6 ; add x0.. ; movk w1,#0xf,lsl 16 ; bl post
    im.put(0x100, {0x710c043f, 0x54000ae0, 0xa9bb7bfd, 0x910003fd, 0x529214c1, 0x910b82c0,
                   0x72a001e1});
    im.put(0x11c, {Bl(setter + 0x1c, post), 0xd65f03c0});
    // writer: frame ; cmp w2,#0 ; ... bl setter ; ... w1 = 1020046 ; bl post
    im.put(0x400, {0xa9b77bfd, 0x7100005f, 0x910003fd, 0xaa0003f7, 0x2a1503e1});
    im.put(0x414, {Bl(writer + 0x14, setter), 0xb9401320, 0x529211c1, 0xf000ad00, 0x72a001e1});
    im.put(0x428, {Bl(writer + 0x28, post), 0xd65f03c0});
    std::vector<LinuxA64::Range> ranges = {{b, b + im.size, true, false}};
    LinuxA64::PlaytimeWriter found;
    Require(LinuxA64::FindPlaytimeWriter(ranges, found) && found.setter == setter && found.writer == writer,
            "synthetic playtime writer not resolved");

    // Without the 1020046 materialization it is not the writer.
    im.put(0x41c, {0x52800001});  // mov w1,#0 replaces the minutes MOVZ
    Require(!LinuxA64::FindPlaytimeWriter(ranges, found), "writer without the minutes callback accepted");
    im.put(0x41c, {0x529211c1});
    // A second setter-shaped function is ambiguous.
    im.put(0x200, {0x710c043f, 0x529214c1, 0x72a001e1, Bl(b + 0x20c, post), 0xd65f03c0});
    Require(!LinuxA64::FindPlaytimeWriter(ranges, found), "ambiguous setter accepted");
    im.put(0x200, {0xd65f03c0});
    // A setter caller without the count check is not the writer.
    im.put(0x404, {0xd503201f});
    Require(!LinuxA64::FindPlaytimeWriter(ranges, found), "writer without count check accepted");
    munmap(im.mem, im.size);
}

static void RealImage(const char* path) {
    std::ifstream f(path, std::ios::binary);
    std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), {});
    Require(bytes.size() >= sizeof(Elf64_Ehdr), "missing ELF");
    auto* eh = reinterpret_cast<const Elf64_Ehdr*>(bytes.data());
    Require(!std::memcmp(eh->e_ident, ELFMAG, SELFMAG) && eh->e_machine == EM_AARCH64,
            "requires an AArch64 ELF");
    auto* ph = reinterpret_cast<const Elf64_Phdr*>(bytes.data() + eh->e_phoff);
    size_t imageSize = 0;
    for (size_t i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD)
            imageSize = std::max(imageSize, size_t(ph[i].p_vaddr + ph[i].p_memsz));
    imageSize = (imageSize + 0xffff) & ~size_t(0xffff);
    auto* image = static_cast<uint8_t*>(
        mmap(nullptr, imageSize, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0));
    Require(image != MAP_FAILED, "mmap failed");
    const auto base = reinterpret_cast<uintptr_t>(image);
    std::vector<LinuxA64::Range> ranges;
    for (size_t i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD) {
            std::memcpy(image + ph[i].p_vaddr, bytes.data() + ph[i].p_offset, ph[i].p_filesz);
            ranges.push_back({base + ph[i].p_vaddr, base + ph[i].p_vaddr + ph[i].p_memsz,
                              bool(ph[i].p_flags & PF_X), bool(ph[i].p_flags & PF_W)});
        }
    // The loader makes PT_GNU_RELRO (GOT included) read-only after relocation.
    for (size_t i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type != PT_GNU_RELRO)
            continue;
        const uintptr_t lo = base + ph[i].p_vaddr, hi = (base + ph[i].p_vaddr + ph[i].p_memsz) & ~uintptr_t(0xfff);
        std::vector<LinuxA64::Range> split;
        for (const auto& r : ranges) {
            if (!r.writable || hi <= r.begin || lo >= r.end) {
                split.push_back(r);
                continue;
            }
            if (r.begin < lo) split.push_back({r.begin, lo, r.executable, true});
            split.push_back({std::max(r.begin, lo), std::min(r.end, hi), r.executable, false});
            if (hi < r.end) split.push_back({hi, r.end, r.executable, true});
        }
        ranges = split;
    }
    // Apply R_AARCH64_RELATIVE so GOT slots hold run-time addresses.
    auto* sh = reinterpret_cast<const Elf64_Shdr*>(bytes.data() + eh->e_shoff);
    for (size_t i = 0; i < eh->e_shnum; i++) {
        if (sh[i].sh_type != SHT_RELA)
            continue;
        auto* rela = reinterpret_cast<const Elf64_Rela*>(bytes.data() + sh[i].sh_offset);
        for (size_t j = 0; j < sh[i].sh_size / sizeof(Elf64_Rela); j++)
            if (ELF64_R_TYPE(rela[j].r_info) == R_AARCH64_RELATIVE) {
                const uint64_t value = base + rela[j].r_addend;
                std::memcpy(image + rela[j].r_offset, &value, sizeof(value));
            }
    }
    LinuxKv64::Addresses a;
    Require(LinuxA64::Resolve(ranges, a), "AArch64 Steam ELF resolver failed");
    const uintptr_t ser = LinuxA64::FindSerializeToArray(ranges);
    const uintptr_t parse = LinuxA64::FindParseFromArray(ranges);
    Require(ser && parse, "protobuf helpers not found");
    LinuxA64::PlaytimeWriter playtime;
    Require(LinuxA64::FindPlaytimeWriter(ranges, playtime), "playtime writer not found");
    std::cout << std::hex << "engine=" << a.engineGlobal - base << " cache=" << a.cacheOffset
              << " tree=" << a.treeRootOffset << '/' << a.treeNodesOffset
              << " read=" << a.readConfig - base << " section=" << a.getSection - base
              << " find=" << a.findKey - base << " u64=" << a.setU64 - base
              << " int=" << a.setInt - base << " string=" << a.setString - base
              << " serialize=" << ser - base << " parse=" << parse - base
              << " lastPlayed=" << playtime.setter - base << " writer=" << playtime.writer - base << '\n';
    uint32_t original;
    std::memcpy(&original, reinterpret_cast<void*>(a.setU64 + 32), 4);
    const uint32_t bad = 0xd503201f;
    std::memcpy(reinterpret_cast<void*>(a.setU64 + 32), &bad, 4);
    LinuxKv64::Addresses corrupted;
    Require(!LinuxA64::Resolve(ranges, corrupted), "corrupted setter accepted");
    std::memcpy(reinterpret_cast<void*>(a.setU64 + 32), &original, 4);
    munmap(image, imageSize);
    std::cout << "AArch64 Steam image resolution passed\n";
}

int main(int argc, char** argv) {
    Synthetic();
    SyntheticPlaytime();
    std::cout << "synthetic AArch64 resolver checks passed\n";
    if (argc == 2)
        RealImage(argv[1]);
}
