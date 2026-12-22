/*
 * v3dm_libc.c - the few C library names Mesa's panfrost driver (20.3.5-30)
 * uses that libMesaGPU didn't take from programs before: getpagesize,
 * ioctl, mmap64, mprotect, munmap, perror, poll, random, strncasecmp and
 * strncat. A mixed program exports only the UnixLib functions the
 * libraries it was linked against needed (build/mixed-imports), so a
 * libMesaGPU needing more would stop older programs from loading it.
 * These go into the GPU library only (build-v3d.sh's ld -r, never
 * libv3dm.a, so static test programs keep UnixLib's), and are hidden
 * there with every other name.
 *
 * - ioctl: pan_context.c's sync file merge; RISC3D's sync files can't
 *   be merged (native_fence_fd is off), so it is never asked for here.
 * - mmap64, munmap, mprotect, poll: panthor (Mali Valhall's kernel
 *   driver, not PanRender's) and pandecode's debug dumps; they fail.
 * - getpagesize: RISC OS's pages are 4 KB.
 * - vasprintf, asprintf (20.3.5-32): UnixLib has them, but its first pass,
 *   which works out the length, takes a long long argument (%llx) as an
 *   int, so the arguments after it are read from the wrong place: panfrost
 *   labels every buffer with "%s format=%s extent=%ux%ux%u ...
 *   modifier=0x%<PRIx64>%s", and the last %s was read from address
 *   &08000000. Made here from vsnprintf, which is right.
 *
 * Copyright (c) 2026 Andrew Youll. MIT licence.
 */
#include <errno.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

int getpagesize(void);
int ioctl(int fd, unsigned long request, ...);
void *mmap64(void *addr, size_t len, int prot, int flags, int fd, long long off);
int munmap(void *addr, size_t len);
int mprotect(void *addr, size_t len, int prot);
struct pollfd;
int poll(struct pollfd *fds, unsigned long n, int timeout);
void perror(const char *s);
long random(void);
int strncasecmp(const char *a, const char *b, size_t n);
char *strncat(char *d, const char *s, size_t n);
int vasprintf(char **out, const char *format, va_list ap);
int asprintf(char **out, const char *format, ...);

int getpagesize(void)
{
    return 4096;
}

int ioctl(int fd, unsigned long request, ...)
{
    (void) fd;
    (void) request;
    errno = ENOTTY;
    return -1;
}

void *mmap64(void *addr, size_t len, int prot, int flags, int fd, long long off)
{
    (void) addr; (void) len; (void) prot; (void) flags; (void) fd; (void) off;
    errno = ENOSYS;
    return (void *) -1;                 /* MAP_FAILED */
}

int munmap(void *addr, size_t len)
{
    (void) addr;
    (void) len;
    return 0;                           /* (nothing here was mapped by mmap64) */
}

int mprotect(void *addr, size_t len, int prot)
{
    (void) addr; (void) len; (void) prot;
    errno = ENOSYS;
    return -1;
}

int poll(struct pollfd *fds, unsigned long n, int timeout)
{
    (void) fds; (void) n; (void) timeout;
    errno = ENOSYS;
    return -1;
}

void perror(const char *s)
{
    int e = errno;
    if (s && *s)
        fprintf(stderr, "%s: %s\n", s, strerror(e));
    else
        fprintf(stderr, "%s\n", strerror(e));
}

/* (panfrost's memory pool: only needs some spread) */
long random(void)
{
    static uint32_t x = 2463534242u;
    uint32_t v = __atomic_load_n(&x, __ATOMIC_RELAXED), n;
    do {
        n = v;
        n ^= n << 13;
        n ^= n >> 17;
        n ^= n << 5;
    } while (!__atomic_compare_exchange_n(&x, &v, n, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED));
    return (long) (n & 0x7fffffff);
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    for (; n; n--, a++, b++) {
        int ca = (unsigned char) *a, cb = (unsigned char) *b;
        if (ca >= 'A' && ca <= 'Z') ca += 32;   /* (not tolower: UnixLib's __ctype_lower isn't exported) */
        if (cb >= 'A' && cb <= 'Z') cb += 32;
        if (ca != cb)
            return ca - cb;
        if (!ca)
            break;
    }
    return 0;
}

char *strncat(char *d, const char *s, size_t n)
{
    char *p = d + strlen(d);
    while (n-- && *s)
        *p++ = *s++;
    *p = 0;
    return d;
}

int vasprintf(char **out, const char *format, va_list ap)
{
    char small[256];                    /* (not NULL and 0: a real buffer is what everything passes) */
    va_list again;
    char *p;
    int n;
    *out = NULL;
    va_copy(again, ap);
    n = vsnprintf(small, sizeof small, format, ap);
    if (n >= 0 && (p = malloc((size_t) n + 1)) != NULL) {
        if ((size_t) n < sizeof small)
            memcpy(p, small, (size_t) n + 1);
        else
            vsnprintf(p, (size_t) n + 1, format, again);
        *out = p;
    } else {
        n = -1;
    }
    va_end(again);
    return n;
}

int asprintf(char **out, const char *format, ...)
{
    va_list ap;
    int n;
    va_start(ap, format);
    n = vasprintf(out, format, ap);
    va_end(ap);
    return n;
}
