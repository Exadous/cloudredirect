#pragma once

// 64-bit Linux clients (x86-64 and AArch64) share the pointer-width vtable
// layout, the anonymous .bss handling and the bool-returning protobuf helpers.
// Instruction patterns stay per architecture.
#if defined(__x86_64__) || defined(__aarch64__)
#define CR_LINUX_LP64 1
#else
#define CR_LINUX_LP64 0
#endif
