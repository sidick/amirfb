/*
 * libc_compat.c -- memcpy/memset/strlen/__divsi3 for the m68k card build only.
 *
 * amirfb.card links with -nostdlib (it's an Exec AUTOINIT library, not a
 * program with a C runtime), so the handful of libc/libgcc calls the
 * portable src/rfb/ code and prebuilt link libraries make (shared with
 * the host build, or with a normal ixemul/libnix program, where a real
 * libc/libgcc provides these) need a minimal implementation here instead.
 *
 * memcpy backs onto CopyMem() -- a genuine exec.library primitive (LVO
 * -624), not a hand-rolled loop; it's the native, ROM-optimised call for
 * exactly this. There is no equivalent native "fill memory with a value"
 * primitive in exec.library (MEMF_CLEAR only zeroes at allocation time),
 * so memset stays a plain loop.
 *
 * strlen: nothing calls it by name, but GCC 16 can recognise a hand-written
 * equivalent loop (rfb_splash.c's splash_strlen) and emit a call to it. The
 * Makefile builds this file with -fno-tree-loop-distribute-patterns so the
 * same rewrite can't turn memset/strlen here into calls to themselves.
 *
 * __divsi3: debug.lib's kdebug.o (prebuilt, targeting the toolchain's base
 * 68000 multilib) calls this soft-division helper internally for KPrintF's
 * number formatting. Our own code never calls it -- compiled with
 * -mcpu=68020, the compiler emits the hardware DIVSL.L instruction inline
 * instead -- but the prebuilt object still references the symbol
 * externally, and libgcc's own -mcpu=68020 multilib (which the final link
 * step selects) doesn't define it for the same reason. A plain C division
 * compiles to that same hardware instruction here, so this is just as fast
 * as the inline case, not a slow software fallback.
 */
#include <stddef.h>
#include <exec/types.h>
#include <proto/exec.h>

void *memcpy(void *dst, const void *src, size_t n)
{
    CopyMem((CONST_APTR)src, dst, (ULONG)n);
    return dst;
}

/* Longword-chunked (issue #73): the plain byte loop ran on every render
 * hook's memset(&rec, ...) and the cursor poller's mask clear -- ~4x the
 * memory operations needed. Align to 4, store ULONGs, byte tail; tiny
 * fills skip straight to the byte loop. */
void *memset(void *dst, int c, size_t n)
{
    unsigned char *d = dst;
    unsigned char b = (unsigned char)c;

    if (n >= 8) {
        unsigned long v = b;
        v |= v << 8;
        v |= v << 16;
        while (((unsigned long)d & 3) != 0) {
            *d++ = b;
            n--;
        }
        for (; n >= 4; n -= 4) {
            *(unsigned long *)(void *)d = v;
            d += 4;
        }
    }
    while (n--)
        *d++ = b;
    return dst;
}

size_t strlen(const char *s)
{
    const char *p = s;
    while (*p)
        p++;
    return (size_t)(p - s);
}

long __divsi3(long a, long b)
{
    return a / b;
}
