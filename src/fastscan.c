#include "fastscan.h"
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdatomic.h>
#include "plat/thread.h"

#if defined(__x86_64__) && defined(FND_ENABLE_SIMD) && \
    (defined(__GNUC__) || defined(__clang__))
#include <immintrin.h>
#define FND_X86_AVX2_DISPATCH 1
#else
#define FND_X86_AVX2_DISPATCH 0
#endif

#define SIMD_AUTO (-1)
#define SIMD_SCALAR 0
#define SIMD_AVX2 1

static _Atomic int g_simd_mode = SIMD_AUTO;
static fnd_once_t g_simd_once = FND_ONCE_INIT;

static inline unsigned char ascii_fold(unsigned char c) {
    return (c >= 'A' && c <= 'Z') ? (unsigned char)(c + ('a' - 'A')) : c;
}

static void simd_mode_init(void) {
    int mode = SIMD_SCALAR;
    const char *env = getenv("FND_SIMD");
    bool forced_off = env && (strcmp(env, "0") == 0 ||
                              strcmp(env, "scalar") == 0);
#if FND_X86_AVX2_DISPATCH
    if (!forced_off) {
        __builtin_cpu_init();
        if (__builtin_cpu_supports("avx2"))
            mode = SIMD_AVX2;
    }
#else
    (void)forced_off;
#endif
    atomic_store_explicit(&g_simd_mode, mode, memory_order_release);
}

static inline int simd_mode(void) {
    int mode = atomic_load_explicit(&g_simd_mode, memory_order_acquire);
    if (mode != SIMD_AUTO)
        return mode;
    fnd_once(&g_simd_once, simd_mode_init);
    return atomic_load_explicit(&g_simd_mode, memory_order_acquire);
}

const char *fnd_simd_name(void) {
    return simd_mode() == SIMD_AVX2 ? "avx2" : "scalar";
}

static inline const char *find_ci_scalar(const char *hay, size_t hlen,
                                         const char *needle, size_t nlen) {
    if (nlen == 0)
        return hay;
    if (nlen > hlen)
        return NULL;
    unsigned char first = ascii_fold((unsigned char)needle[0]);
    size_t last = hlen - nlen;
    for (size_t i = 0; i <= last; i++) {
        if (ascii_fold((unsigned char)hay[i]) != first)
            continue;
        size_t j = 1;
        while (j < nlen &&
               ascii_fold((unsigned char)hay[i + j]) ==
                   ascii_fold((unsigned char)needle[j]))
            j++;
        if (j == nlen)
            return hay + i;
    }
    return NULL;
}

static inline bool eq_ci_scalar(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        if (ascii_fold((unsigned char)a[i]) !=
            ascii_fold((unsigned char)b[i]))
            return false;
    }
    return true;
}

#if FND_X86_AVX2_DISPATCH

__attribute__((target("avx2")))
static inline __m256i avx2_fold_ascii(__m256i v) {
    const __m256i lower_bound = _mm256_set1_epi8('A' - 1);
    const __m256i upper_bound = _mm256_set1_epi8('Z' + 1);
    __m256i is_upper = _mm256_and_si256(
        _mm256_cmpgt_epi8(v, lower_bound),
        _mm256_cmpgt_epi8(upper_bound, v));
    return _mm256_or_si256(v, _mm256_and_si256(is_upper,
                                               _mm256_set1_epi8(0x20)));
}

__attribute__((target("avx2")))
static bool eq_ci_avx2(const char *a, const char *b, size_t n) {
    size_t i = 0;
    while (i + 32 <= n) {
        __m256i va = avx2_fold_ascii(
            _mm256_loadu_si256((const __m256i *)(const void *)(a + i)));
        __m256i vb = avx2_fold_ascii(
            _mm256_loadu_si256((const __m256i *)(const void *)(b + i)));
        __m256i diff = _mm256_xor_si256(va, vb);
        if (!_mm256_testz_si256(diff, diff))
            return false;
        i += 32;
    }
    for (; i < n; i++) {
        if (ascii_fold((unsigned char)a[i]) !=
            ascii_fold((unsigned char)b[i]))
            return false;
    }
    return true;
}

__attribute__((target("avx2")))
static const char *find_ci_avx2(const char *hay, size_t hlen,
                                const char *needle, size_t nlen) {
    if (nlen == 0)
        return hay;
    if (nlen > hlen)
        return NULL;
    unsigned char first = ascii_fold((unsigned char)needle[0]);
    __m256i vfirst = _mm256_set1_epi8((char)first);
    size_t last = hlen - nlen;
    size_t i = 0;
    while (i + 32 <= hlen && i <= last) {
        __m256i hv = avx2_fold_ascii(
            _mm256_loadu_si256((const __m256i *)(const void *)(hay + i)));
        __m256i eq = _mm256_cmpeq_epi8(hv, vfirst);
        uint32_t mask = (uint32_t)_mm256_movemask_epi8(eq);
        while (mask) {
            unsigned bit = (unsigned)__builtin_ctz(mask);
            if (i + bit > last)
                break;
            if (nlen == 1)
                return hay + i + bit;
            if (eq_ci_scalar(hay + i + bit, needle, nlen))
                return hay + i + bit;
            mask &= mask - 1;
        }
        i += 32;
    }
    for (; i <= last; i++) {
        if (ascii_fold((unsigned char)hay[i]) != first)
            continue;
        if (nlen == 1 || eq_ci_scalar(hay + i, needle, nlen))
            return hay + i;
    }
    return NULL;
}

#endif /* FND_X86_AVX2_DISPATCH */

static const char *find_mem(const char *hay, size_t hlen,
                            const char *needle, size_t nlen) {
    if (nlen == 0)
        return hay;
    if (nlen > hlen)
        return NULL;
    const char *p = hay;
    size_t rem = hlen;
    while (rem >= nlen) {
        const char *m = memchr(p, (unsigned char)needle[0], rem - nlen + 1);
        if (!m)
            return NULL;
        if (memcmp(m, needle, nlen) == 0)
            return m;
        size_t skip = (size_t)(m - p) + 1;
        p += skip;
        rem -= skip;
    }
    return NULL;
}

bool fnd_contains(const char *hay, size_t hlen,
                  const char *needle, size_t nlen) {
    if (nlen == 0)
        return true;
    if (nlen > hlen)
        return false;
    return find_mem(hay, hlen, needle, nlen) != NULL;
}

bool fnd_contains_ci(const char *hay, size_t hlen,
                     const char *needle, size_t nlen) {
    if (nlen == 0)
        return true;
    if (nlen > hlen)
        return false;
#if FND_X86_AVX2_DISPATCH
    if (simd_mode() == SIMD_AVX2 && hlen >= 32)
        return find_ci_avx2(hay, hlen, needle, nlen) != NULL;
#endif
    return find_ci_scalar(hay, hlen, needle, nlen) != NULL;
}

bool fnd_eq_ci(const char *a, const char *b, size_t n) {
    if (n <= 16)
        return eq_ci_scalar(a, b, n);
#if FND_X86_AVX2_DISPATCH
    if (simd_mode() == SIMD_AVX2)
        return eq_ci_avx2(a, b, n);
#endif
    return eq_ci_scalar(a, b, n);
}
