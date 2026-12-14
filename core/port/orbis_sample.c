/* Sampling profiler: interrupts the emulation thread every millisecond and
 * keeps the register context; the PC finds the instruction pointer in it
 * (ps4.py prof). */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <orbis/libkernel.h>

#define WORDS 64
/* FreeBSD context: the stack pointer follows the instruction pointer (word 28) */
#define SP_WORD 31
#define STACK_WORDS 16      /* stored in the last words of each sample */
int32_t sceKernelInstallExceptionHandler(int32_t signum, void (*handler)(int, void *));
int sceKernelRaiseException(void *thread, int signum);

static void *s_target;
static uint64_t *s_buf;
static volatile uint32_t s_count;
static uint32_t s_max;

void orbis_sample_thread(void) { s_target = (void *)scePthreadSelf(); }

static void handler(int sig, void *context)
{
    (void)sig;
    uint32_t n = s_count;
    if (n < s_max) {
        uint64_t *out = s_buf + (size_t)n * WORDS;
        memcpy(out, context, WORDS * 8);
        /* top of the stack: names the caller of a sample inside a system library */
        const uint64_t *sp = (const uint64_t *)out[SP_WORD];
        if (sp) memcpy(out + WORDS - STACK_WORDS, sp, STACK_WORDS * 8);
        s_count = n + 1;
    }
}

/* Takes `ms` samples; returns the buffer (count * WORDS qwords). */
const uint64_t *orbis_sample_run(uint32_t ms, uint32_t *count)
{
    static int installed;
    *count = 0;
    if (!s_target) return NULL;
    if (ms > 20000) ms = 20000;
    if (!installed) {
        if (sceKernelInstallExceptionHandler(30 /* SIGUSR1 */, handler)) return NULL;
        installed = 1;
    }
    free(s_buf);
    s_buf = (uint64_t *)malloc((size_t)ms * WORDS * 8);
    if (!s_buf) return NULL;
    s_count = 0;
    s_max = ms;
    for (uint32_t i = 0; i < ms; i++) {
        sceKernelRaiseException(s_target, 30);
        sceKernelUsleep(1000);
    }
    s_max = 0;
    sceKernelUsleep(10000);
    *count = s_count;
    return s_buf;
}
