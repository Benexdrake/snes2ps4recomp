/* Thread-local storage via -femulated-tls: OpenOrbis' link script does not lay
 * out .tbss.* sections, so native TLS cannot be relied on. */
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct { size_t size, align; uintptr_t index; void *templ; } EmuTls;
typedef struct { size_t cap; void **p; } Slots;

static pthread_key_t s_key;
static pthread_once_t s_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t s_lock = PTHREAD_MUTEX_INITIALIZER;
static uintptr_t s_count;

/* The audio lock depth is thread local and sits on the interpreter's APU path,
 * so the usual case must not call into the system: remember each thread's table
 * under its thread pointer (%fs:0, the TCB's pointer to itself). */
#define CACHED 8
static struct { void *self; Slots *slots; } s_cache[CACHED];

static inline void *thread_pointer(void)
{
    void *self;
    __asm__("movq %%fs:0, %0" : "=r"(self));
    return self;
}

static void forget(void *slots)
{
    for (int i = 0; i < CACHED; i++)
        if (s_cache[i].slots == slots) __atomic_store_n(&s_cache[i].self, NULL, __ATOMIC_RELEASE);
}

static void make_key(void) { pthread_key_create(&s_key, forget); }

void *__emutls_get_address(EmuTls *c)
{
    void *self = thread_pointer();
    uintptr_t n = __atomic_load_n(&c->index, __ATOMIC_ACQUIRE);
    if (n)
        for (int k = 0; k < CACHED; k++)
            if (__atomic_load_n(&s_cache[k].self, __ATOMIC_ACQUIRE) == self) {
                Slots *t = s_cache[k].slots;
                if (n <= t->cap && t->p[n - 1]) return t->p[n - 1];
                break;
            }
    pthread_once(&s_once, make_key);
    uintptr_t i = __atomic_load_n(&c->index, __ATOMIC_ACQUIRE);
    if (!i) {
        pthread_mutex_lock(&s_lock);
        if (!c->index) __atomic_store_n(&c->index, ++s_count, __ATOMIC_RELEASE);
        i = c->index;
        pthread_mutex_unlock(&s_lock);
    }
    Slots *s = pthread_getspecific(s_key);
    if (!s) {
        s = calloc(1, sizeof *s);
        pthread_setspecific(s_key, s);
        for (int k = 0; k < CACHED; k++) {
            void *empty = NULL;
            if (__atomic_compare_exchange_n(&s_cache[k].self, &empty, (void *)1, 0,
                                            __ATOMIC_ACQ_REL, __ATOMIC_RELAXED)) {
                s_cache[k].slots = s;
                __atomic_store_n(&s_cache[k].self, self, __ATOMIC_RELEASE);
                break;
            }
        }
    }
    if (i > s->cap) {
        size_t cap = i + 32;
        s->p = realloc(s->p, cap * sizeof *s->p);
        memset(s->p + s->cap, 0, (cap - s->cap) * sizeof *s->p);
        s->cap = cap;
    }
    if (!s->p[i - 1]) {
        size_t a = c->align > 16 ? c->align : 16;
        char *raw = malloc(c->size + a);
        char *v = (char *)(((uintptr_t)raw + a - 1) & ~(uintptr_t)(a - 1));
        if (c->templ) memcpy(v, c->templ, c->size);
        else memset(v, 0, c->size);
        s->p[i - 1] = v;
    }
    return s->p[i - 1];
}
