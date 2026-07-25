/*
 * libc_compat.c -- memcpy/memset for the m68k card build only.
 *
 * amirfb.card links with -nostdlib (it's an Exec AUTOINIT library, not a
 * program with a C runtime), so the handful of libc calls the portable
 * src/rfb/ code makes (shared with the host build, where real libc
 * provides these) need a minimal implementation here instead.
 */
#include <stddef.h>

void *memcpy(void *dst, const void *src, size_t n)
{
    unsigned char *d = dst;
    const unsigned char *s = src;
    while (n--)
        *d++ = *s++;
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = dst;
    while (n--)
        *d++ = (unsigned char)c;
    return dst;
}
