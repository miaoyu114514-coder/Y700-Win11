/* SPDX-License-Identifier: BSD-2-Clause-Patent */
#pragma once
#include <stdarg.h>
#include <stddef.h>
#ifdef __cplusplus
extern "C" {
#endif
int __cdecl _vsnprintf(char *buf, size_t count, const char *fmt, va_list ap);
static inline int snprintf(char *buf, size_t count, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = _vsnprintf(buf, count, fmt, ap);
    va_end(ap);
    return n;
}
#ifdef __cplusplus
}
#endif
