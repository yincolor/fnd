#ifndef FND_PLAT_WIN32_UTIL_H
#define FND_PLAT_WIN32_UTIL_H

#ifdef _WIN32

#include <stddef.h>
#include <wchar.h>

/* UTF-8 <-> UTF-16 conversion. Caller frees result. Returns NULL on error. */
wchar_t *fnd_utf8_to_wide(const char *s);
char *fnd_wide_to_utf8(const wchar_t *w, int wlen);

/* Path conversions: separators normalized to '\' and absolute paths get the
   \\?\ (or \\?\UNC\) long-path prefix. */
wchar_t *fnd_utf8_path_to_wide(const char *s);
char *fnd_wide_path_to_utf8(const wchar_t *w, int wlen);

int fnd_errno_from_win32(unsigned long err);

#endif
#endif
