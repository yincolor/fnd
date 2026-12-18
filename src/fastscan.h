#ifndef FND_FASTSCAN_H
#define FND_FASTSCAN_H

#include <stdbool.h>
#include <stddef.h>

/* Low-risk literal prefilter helpers. Case-sensitive search uses the platform
   memchr/memmem (SIMD inside glibc); ASCII case-insensitive search has an
   optional runtime-dispatched AVX2 path with a scalar fallback. */
bool fnd_contains(const char *hay, size_t hlen,
                  const char *needle, size_t nlen);
bool fnd_contains_ci(const char *hay, size_t hlen,
                     const char *needle, size_t nlen);
bool fnd_eq_ci(const char *a, const char *b, size_t n);

/* "avx2" or "scalar"; initialized lazily on first fastscan use. */
const char *fnd_simd_name(void);

#endif
