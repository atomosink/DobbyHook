#pragma once

#if !defined(DISABLE_ARCH_DETECT)
#if defined(__arm64__) || defined(__aarch64__)
#define TARGET_ARCH_ARM64 1
#else
#error Target architecture was not detected as supported by Dobby (only ARM64 / arm64-v8a)
#endif
#endif
