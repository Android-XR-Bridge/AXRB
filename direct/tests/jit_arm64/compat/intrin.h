#pragma once
#if defined(__x86_64__)
#    include <immintrin.h>
#else
inline void _mm_pause() { __asm__ volatile("yield"); }
#endif
