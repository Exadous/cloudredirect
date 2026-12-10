# Cross-build for AArch64 Linux against the isolated glibc-2.31/GCC-12 sysroot.
# scripts/build-linux64.sh arm64 provisions the exact dependencies without
# installing any packages into the host system.
set(CR_STEAMRT_TOOLCHAIN ON)
set(CMAKE_SYSTEM_NAME Linux)
set(CMAKE_SYSTEM_PROCESSOR aarch64)
get_filename_component(CR_ROOT "${CMAKE_CURRENT_LIST_DIR}/.." ABSOLUTE)
set(CR_SYSROOT "${CR_ROOT}/build-deps/arm64/sysroot" CACHE PATH "AArch64 sysroot")
set(CMAKE_SYSROOT "${CR_SYSROOT}")
set(CMAKE_C_COMPILER clang)
set(CMAKE_CXX_COMPILER clang++)
set(CMAKE_C_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_CXX_COMPILER_TARGET aarch64-linux-gnu)
set(CMAKE_C_FLAGS_INIT "--gcc-toolchain=${CR_SYSROOT}/usr")
set(CMAKE_CXX_FLAGS_INIT "--gcc-toolchain=${CR_SYSROOT}/usr")
set(CMAKE_SHARED_LINKER_FLAGS_INIT "-static-libstdc++ -Wl,--exclude-libs,ALL")
set(CMAKE_EXE_LINKER_FLAGS_INIT "-static-libstdc++")
set(CMAKE_FIND_ROOT_PATH "${CR_SYSROOT}")
set(CMAKE_FIND_ROOT_PATH_MODE_PROGRAM NEVER)
set(CMAKE_FIND_ROOT_PATH_MODE_LIBRARY ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_INCLUDE ONLY)
set(CMAKE_FIND_ROOT_PATH_MODE_PACKAGE ONLY)
# Clang links through aarch64-linux-gnu-ld (binutils-aarch64-linux-gnu).
# Unit tests run under user-mode QEMU when it is installed.
find_program(CR_QEMU_AARCH64 NAMES qemu-aarch64-static qemu-aarch64)
if(CR_QEMU_AARCH64)
    set(CMAKE_CROSSCOMPILING_EMULATOR "${CR_QEMU_AARCH64};-L;${CR_SYSROOT}")
endif()
