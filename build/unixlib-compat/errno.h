/* riscos-mesa: errno for libraries that programs with any UnixLib load.
 *
 * The libraries are built with riscos-crossdev 1.14's headers, so that they
 * need nothing older programs haven't got (build/env.sh), and there errno is
 * one variable, each thread's put in it as threads change on core 0. Two
 * threads on two cores (MWC) would share it. UnixLib 5.0.3.16 has
 * __errno_location, each thread's own: used when the program has it. A weak
 * name that the program doesn't export is 0 (tried on RISC OS, 1 Jan 2027).
 *
 * The same can be done for any other newer function: declare it weak, and
 * look before calling. build-shared.sh's check lets weak names through. */
#include_next <errno.h>
#ifndef __ASSEMBLER__
#ifndef RO_ERRNO_PLACE
#define RO_ERRNO_PLACE
#ifdef __cplusplus
extern "C" {
#endif
extern int *__errno_location(void) __attribute__((weak));
static __inline__ int *ro_errno_place(void)
{
    return __errno_location ? __errno_location() : &errno;
}
#ifdef __cplusplus
}
#endif
#endif
#undef errno
#define errno (*ro_errno_place())
#endif
