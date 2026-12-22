/* v3d/frontend/v3dm_libc.c's vasprintf and asprintf (20.3.5-32test16)
   against the build machine's snprintf: long long arguments before a
   string, as panfrost's buffer labels have, short and long results.

   cc -fno-builtin -o t tests/host-harness/libc/vasprintf.c && ./t */
#define vasprintf mgpu_vasprintf
#define asprintf mgpu_asprintf
#define ioctl mgpu_ioctl
#define mmap64 mgpu_mmap64
#define munmap mgpu_munmap
#define mprotect mgpu_mprotect
#define poll mgpu_poll
#define perror mgpu_perror
#define random mgpu_random
#define strncasecmp mgpu_strncasecmp
#define strncat mgpu_strncat
#define getpagesize mgpu_getpagesize
#include "../../../v3d/frontend/v3dm_libc.c"

static int failed;
#define SAME(...) do { \
    char want[2048], *got = (char *) 1; \
    int n = snprintf(want, sizeof want, __VA_ARGS__), g = asprintf(&got, __VA_ARGS__); \
    if (g != n || !got || strcmp(got, want)) { failed++; printf("FAIL: %d \"%s\" for %d \"%s\"\n", g, got ? got : "-", n, want); } \
    free(got); } while (0)

int main(void)
{
    char big[600], edge[256];
    memset(big, 'x', sizeof big - 1); big[sizeof big - 1] = 0;
    memset(edge, 'y', sizeof edge - 1); edge[sizeof edge - 1] = 0;
    SAME("%s format=%s extent=%ux%ux%u array_size=%u mip_count=%u samples=%u modifier=0x%llx%s", "Texture",
         "PIPE_FORMAT_R8G8B8A8_UNORM", 512u, 512u, 1u, 1u, 10u, 0u, 0x0800000000000001ull, " shared");
    SAME("%llu %s %d", 0xffffffffffffffffull, "after", 7);
    SAME("%s", "");
    SAME("%s", edge);                   /* 255: just fits the first try */
    SAME("%s!", edge);                  /* 256: just doesn't */
    SAME("%llx%s%s", 0x123456789abcdefull, big, "end");
    printf("vasprintf: %s\n", failed ? "FAILED" : "all right");
    return failed != 0;
}
