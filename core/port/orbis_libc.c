/* PS4 port: libc pieces the toolchain lacks. */
#include <stddef.h>
#include <stdint.h>
#include <orbis/libkernel.h>

void arc4random_buf(void *buf, size_t n)
{
    static uint64_t s;
    uint8_t *p = buf;
    if (!s) s = sceKernelReadTsc() | 1;
    while (n--) { s ^= s << 13; s ^= s >> 7; s ^= s << 17; *p++ = (uint8_t)s; }
}

/* Thread-local destructors: the game's threads live as long as the process. */
int __cxa_thread_atexit_impl(void (*fn)(void *), void *obj, void *dso)
{
    (void)fn; (void)obj; (void)dso;
    return 0;
}
