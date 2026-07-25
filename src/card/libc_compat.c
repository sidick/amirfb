/*
 * libc_compat.c -- memcpy/memset for the m68k card build only.
 *
 * amirfb.card links with -nostdlib (it's an Exec AUTOINIT library, not a
 * program with a C runtime), so the handful of libc calls the portable
 * src/rfb/ code makes (shared with the host build, where real libc
 * provides these) need a minimal implementation here instead.
 *
 * memcpy backs onto CopyMem() -- a genuine exec.library primitive (LVO
 * -624), not a hand-rolled loop; it's the native, ROM-optimised call for
 * exactly this. There is no equivalent native "fill memory with a value"
 * primitive in exec.library (MEMF_CLEAR only zeroes at allocation time),
 * so memset stays a plain loop.
 */
#include <stddef.h>
#include <exec/types.h>
#include <proto/exec.h>

void *memcpy(void *dst, const void *src, size_t n)
{
    CopyMem((CONST_APTR)src, dst, (ULONG)n);
    return dst;
}

void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = dst;
    while (n--)
        *d++ = (unsigned char)c;
    return dst;
}
