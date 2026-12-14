/* Replaces SDL's video side (window, renderer, textures) with direct
 * sceVideoOut, and serves screenshots / injected buttons on TCP port ORBIS_PORT.
 * The functions are hooked with ld --wrap (see link.sh). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <SDL.h>
#include <orbis/libkernel.h>
#include <orbis/VideoOut.h>
#include <orbis/SystemService.h>

#define OUT_W 1920
#define OUT_H 1080
#define NBUF 3
#define BUF_STRIDE (8u << 20)
#define PORT 9502

typedef struct { int w, h, blend; Uint32 format; uint32_t *px; } Tex;
static int s_window, s_renderer;          /* only their addresses are used */

static int s_video = -1;
static uint32_t *s_fb[NBUF];
static int s_back;
static uint32_t s_color = 0xFF000000u;
static OrbisKernelEqueue s_queue;
static uint64_t s_blit_tsc, s_wait_tsc, s_shown;
static unsigned s_fps;

/* One frame of video commands; the main thread records, the worker draws. */
#define MAX_OPS 256
typedef struct { int copy, blend; uint32_t color; SDL_Rect s, d; size_t at; } Op;
typedef struct { Op op[MAX_OPS]; int n; uint32_t *px; size_t used, cap; } Frame;
static Frame s_frames[2];
static Frame *s_rec = &s_frames[0];
static Frame *s_ready;                    /* handed to the worker, NULL when done */
static const uint32_t *s_overlay;         /* menu picture drawn over the frame */
static int s_overlay_w, s_overlay_h;
static pthread_mutex_t s_vlock = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_vcond = PTHREAD_COND_INITIALIZER;
static volatile int s_snap_wanted;
static uint32_t s_snap[OUT_W * OUT_H];
void orbis_video_anchor(void) {}          /* lets the PC find the load address */
void orbis_sample_thread(void);
const uint64_t *orbis_sample_run(uint32_t ms, uint32_t *count);
int orbis_menu_show_fps(void);            /* port/orbis_pad.c */
void orbis_menu_number(uint32_t *fb, int stride, unsigned value);

volatile uint32_t orbis_inject_mask;      /* read by port/orbis_pad.c */
volatile int orbis_inject_frames;

/* ---- control server ------------------------------------------------------ */
static int send_all(int fd, const void *p, size_t n)
{
    while (n) {
        ssize_t k = send(fd, p, n, 0);
        if (k <= 0) return -1;
        p = (const char *)p + k;
        n -= (size_t)k;
    }
    return 0;
}

static void handle(int fd, char *cmd)
{
    if (!strncmp(cmd, "shot", 4)) {
        int step = atoi(cmd + 4);
        if (step < 1) step = 1;
        int w = OUT_W / step, h = OUT_H / step;
        s_snap_wanted = 1;                /* the worker copies a whole frame */
        for (int i = 0; i < 300 && s_snap_wanted; i++) sceKernelUsleep(10000);
        const uint32_t *src = s_snap;
        static uint32_t row[OUT_W];
        char head[64];
        snprintf(head, sizeof head, "raw %d %d\n", w, h);
        send_all(fd, head, strlen(head));
        for (int y = 0; y < h; y++) {
            const uint32_t *line = src + (size_t)y * step * OUT_W;
            for (int x = 0; x < w; x++) row[x] = line[x * step];
            if (send_all(fd, row, (size_t)w * 4)) return;
        }
    } else if (!strncmp(cmd, "press ", 6)) {
        char *end;
        uint32_t mask = (uint32_t)strtoul(cmd + 6, &end, 16);
        orbis_inject_frames = atoi(end);
        orbis_inject_mask = mask;
        send_all(fd, "ok\n", 3);
    } else if (!strcmp(cmd, "ping")) {
        char out[64];
        snprintf(out, sizeof out, "ok " ORBIS_NAME " shown=%llu\n", (unsigned long long)s_shown);
        send_all(fd, out, strlen(out));
    } else if (!strncmp(cmd, "prof ", 5)) {  /* reply: "prof <count> <addr of video_init>", samples */
        uint32_t count = 0;
        const uint64_t *buf = orbis_sample_run((uint32_t)atoi(cmd + 5), &count);
        char head[96];
        snprintf(head, sizeof head, "prof %u %llx\n", count, (unsigned long long)(uintptr_t)&orbis_video_anchor);
        send_all(fd, head, strlen(head));
        if (buf) send_all(fd, buf, (size_t)count * 64 * 8);
    } else if (!strcmp(cmd, "quit")) {
        send_all(fd, "ok\n", 3);
        close(fd);
        sceSystemServiceLoadExec("exit", NULL);
    }
}

static void *server_thread(void *unused)
{
    (void)unused;
    int srv = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    /* FreeBSD values: SOL_SOCKET, SO_REUSEADDR, SO_NOSIGPIPE */
    setsockopt(srv, 0xFFFF, 0x0004, &one, sizeof one);
    struct sockaddr_in a = {0};
    a.sin_len = sizeof a;
    a.sin_family = AF_INET;
    a.sin_port = htons(PORT);
    if (bind(srv, (struct sockaddr *)&a, sizeof a) || listen(srv, 4)) {
        printf("orbis: control server failed\n");
        return NULL;
    }
    for (;;) {
        int fd = accept(srv, NULL, NULL);
        if (fd < 0) { sceKernelUsleep(100000); continue; }
        setsockopt(fd, 0xFFFF, 0x0800, &one, sizeof one);
        char cmd[128];
        size_t n = 0;
        while (n < sizeof cmd - 1) {
            ssize_t k = recv(fd, cmd + n, 1, 0);
            if (k <= 0 || cmd[n] == '\n') break;
            n++;
        }
        cmd[n] = 0;
        handle(fd, cmd);
        close(fd);
    }
}

/* ---- video --------------------------------------------------------------- */
static void *video_thread(void *unused);

static void video_init(void)
{
    if (s_video >= 0) return;
    orbis_sample_thread();                /* created on the emulation thread */
    s_video = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, 0);
    if (s_video < 0) { printf("orbis: videoout open %x\n", s_video); return; }
    sceKernelCreateEqueue(&s_queue, "flip");
    sceVideoOutAddFlipEvent(s_queue, s_video, 0);
    off_t off;
    void *mem = NULL;
    size_t size = BUF_STRIDE * NBUF;
    int rc = sceKernelAllocateDirectMemory(0, sceKernelGetDirectMemorySize(), size,
                                           2u << 20, 3 /* WC_GARLIC */, &off);
    if (rc >= 0) rc = sceKernelMapDirectMemory(&mem, size, 0x33, 0, off, 2u << 20);
    if (rc < 0) { printf("orbis: video memory %x\n", rc); return; }
    for (int i = 0; i < NBUF; i++) {
        s_fb[i] = (uint32_t *)((char *)mem + i * BUF_STRIDE);
        memset(s_fb[i], 0, OUT_W * OUT_H * 4);
    }
    OrbisVideoOutBufferAttribute attr;
    sceVideoOutSetBufferAttribute(&attr, 0x80000000, 1, 0, OUT_W, OUT_H, OUT_W);
    rc = sceVideoOutRegisterBuffers(s_video, 0, (void **)s_fb, NBUF, &attr);
    printf("orbis: direct video, register %x\n", rc);
    sceVideoOutSetFlipRate(s_video, ORBIS_VIDEO_OUT_FLIP_60HZ);
    sceSystemServiceHideSplashScreen();
    pthread_t t;
    pthread_create(&t, NULL, server_thread, NULL);
    pthread_t v;
    pthread_create(&v, NULL, video_thread, NULL);
}

/* the host asks for the output size (1920x1080) and passes output pixels */
static SDL_Rect to_output(const SDL_Rect *r)
{
    SDL_Rect all = { 0, 0, OUT_W, OUT_H };
    return r ? *r : all;
}

static void fill(SDL_Rect r, uint32_t c)
{
    if (s_video < 0) return;
    int x0 = r.x < 0 ? 0 : r.x, y0 = r.y < 0 ? 0 : r.y;
    int x1 = r.x + r.w > OUT_W ? OUT_W : r.x + r.w, y1 = r.y + r.h > OUT_H ? OUT_H : r.y + r.h;
    for (int y = y0; y < y1; y++) {
        uint32_t *line = s_fb[s_back] + (size_t)y * OUT_W;
        for (int x = x0; x < x1; x++) line[x] = c;
    }
}

int __wrap_SDL_SetRenderDrawColor(SDL_Renderer *r, Uint8 cr, Uint8 cg, Uint8 cb, Uint8 ca)
{
    (void)r; (void)ca;
    s_color = 0xFF000000u | (uint32_t)cr << 16 | (uint32_t)cg << 8 | cb;
    return 0;
}

static Op *record(void)
{
    return s_rec->n < MAX_OPS ? &s_rec->op[s_rec->n++] : NULL;
}

int __wrap_SDL_RenderClear(SDL_Renderer *r)
{
    (void)r;
    s_rec->n = 0;                         /* everything before is overwritten */
    s_rec->used = 0;
    Op *o = record();
    SDL_Rect all = { 0, 0, OUT_W, OUT_H };
    o->copy = 0; o->d = all; o->color = s_color;
    return 0;
}

int __wrap_SDL_RenderFillRect(SDL_Renderer *r, const SDL_Rect *q)
{
    (void)r;
    Op *o = record();
    if (!o) return -1;
    o->copy = 0; o->d = to_output(q); o->color = s_color;
    return 0;
}

int __wrap_SDL_RenderCopy(SDL_Renderer *r, SDL_Texture *texture, const SDL_Rect *src, const SDL_Rect *dst)
{
    (void)r;
    Tex *t = (Tex *)texture;
    if (!t || s_video < 0) return -1;
    SDL_Rect s = { 0, 0, t->w, t->h };
    if (src) s = *src;
    SDL_Rect d = to_output(dst);
    if (s.w <= 0 || s.h <= 0 || d.w <= 0 || d.h <= 0 || s.x < 0 || s.y < 0 ||
        s.x + s.w > t->w || s.y + s.h > t->h) return -1;
    size_t need = s_rec->used + (size_t)s.w * s.h;
    if (need > s_rec->cap) {
        uint32_t *p = (uint32_t *)realloc(s_rec->px, need * 4);
        if (!p) return -1;
        s_rec->px = p;
        s_rec->cap = need;
    }
    Op *o = record();
    if (!o) return -1;
    o->copy = 1; o->blend = t->blend; o->s = s; o->d = d; o->at = s_rec->used;
    for (int y = 0; y < s.h; y++)         /* the texture may change before it is drawn */
        memcpy(s_rec->px + s_rec->used + (size_t)y * s.w,
               t->px + (size_t)(s.y + y) * t->w + s.x, (size_t)s.w * 4);
    s_rec->used = need;
    return 0;
}

static void blit(const Op *o, const uint32_t *px)
{
    const SDL_Rect s = o->s, d = o->d;
    static uint16_t xmap[OUT_W];
    static uint32_t line[OUT_W];          /* cached memory: repeated rows copy from here */
    int x0 = d.x < 0 ? 0 : d.x, x1 = d.x + d.w > OUT_W ? OUT_W : d.x + d.w;
    for (int x = x0; x < x1; x++) xmap[x] = (uint16_t)((int64_t)(x - d.x) * s.w / d.w);
    int last = -1;
    for (int y = d.y < 0 ? 0 : d.y; y < d.y + d.h && y < OUT_H; y++) {
        int sy = (int)((int64_t)(y - d.y) * s.h / d.h);
        const uint32_t *in = px + (size_t)sy * s.w;
        uint32_t *out = s_fb[s_back] + (size_t)y * OUT_W;
        if (o->blend) {
            for (int x = x0; x < x1; x++)
                if (in[xmap[x]] >> 24) out[x] = in[xmap[x]];
            continue;
        }
        if (sy != last) {
            for (int x = x0; x < x1; x++) line[x] = in[xmap[x]] | 0xFF000000u;
            last = sy;
        }
        memcpy(out + x0, line + x0, (size_t)(x1 - x0) * 4);
    }
}

static void *video_thread(void *unused)
{
    (void)unused;
    int64_t id = 0;
    for (;;) {
        pthread_mutex_lock(&s_vlock);
        while (!s_ready) pthread_cond_wait(&s_vcond, &s_vlock);
        Frame *f = s_ready;
        pthread_mutex_unlock(&s_vlock);

        uint64_t t = sceKernelReadTsc();
        for (int i = 0; i < f->n; i++) {
            const Op *o = &f->op[i];
            if (o->copy) { blit(o, f->px + o->at); continue; }
            /* the full-screen clear is skipped where the picture covers it */
            if (i == 0 && f->n > 1 && f->op[1].copy && !f->op[1].blend) {
                const SDL_Rect d = f->op[1].d;
                SDL_Rect top = { 0, 0, OUT_W, d.y }, bottom = { 0, d.y + d.h, OUT_W, OUT_H - d.y - d.h };
                SDL_Rect left = { 0, d.y, d.x, d.h }, right = { d.x + d.w, d.y, OUT_W - d.x - d.w, d.h };
                fill(top, o->color); fill(bottom, o->color); fill(left, o->color); fill(right, o->color);
            } else {
                fill(o->d, o->color);
            }
        }
        if (s_overlay) {
            Op menu = { .copy = 1, .blend = 1, .s = { 0, 0, s_overlay_w, s_overlay_h }, .d = { 0, 0, OUT_W, OUT_H } };
            blit(&menu, s_overlay);
        }
        if (orbis_menu_show_fps()) orbis_menu_number(s_fb[s_back], OUT_W, s_fps);
        __atomic_fetch_add(&s_blit_tsc, sceKernelReadTsc() - t, __ATOMIC_RELAXED);
        if (s_snap_wanted) {
            memcpy(s_snap, s_fb[s_back], sizeof s_snap);
            s_snap_wanted = 0;
        }
        sceVideoOutSubmitFlip(s_video, s_back, ORBIS_VIDEO_OUT_FLIP_VSYNC, ++id);
        /* keep at most one flip queued, so the next buffer is not on screen */
        while (sceVideoOutIsFlipPending(s_video) > 1) {
            OrbisKernelEvent ev;
            int count;
            if (sceKernelWaitEqueue(s_queue, &ev, 1, &count, 0) != 0) break;
        }
        s_back = (s_back + 1) % NBUF;

        pthread_mutex_lock(&s_vlock);
        s_ready = NULL;
        pthread_cond_broadcast(&s_vcond);
        pthread_mutex_unlock(&s_vlock);
    }
    return NULL;
}

/* Shows the last game frame with `image` on top (the game is paused meanwhile,
 * so that frame's commands are still intact). */
void orbis_video_menu(const uint32_t *image, int w, int h)
{
    if (s_video < 0) return;
    pthread_mutex_lock(&s_vlock);
    while (s_ready) pthread_cond_wait(&s_vcond, &s_vlock);
    s_overlay = image;
    s_overlay_w = w;
    s_overlay_h = h;
    s_ready = s_rec == &s_frames[0] ? &s_frames[1] : &s_frames[0];
    pthread_cond_broadcast(&s_vcond);
    while (s_ready) pthread_cond_wait(&s_vcond, &s_vlock);
    s_overlay = NULL;
    pthread_mutex_unlock(&s_vlock);
}

/* Time the game thread spends sleeping, to tell waiting from working. */
static uint64_t s_sleep_tsc;
static __thread int s_main;
void __real_SDL_Delay(Uint32 ms);
void __wrap_SDL_Delay(Uint32 ms)
{
    uint64_t t = sceKernelReadTsc();
    __real_SDL_Delay(ms);
    if (s_main) s_sleep_tsc += sceKernelReadTsc() - t;
}
int __real_nanosleep(const struct timespec *a, struct timespec *b);
int __wrap_nanosleep(const struct timespec *a, struct timespec *b)
{
    uint64_t t = sceKernelReadTsc();
    int rc = __real_nanosleep(a, b);
    if (s_main) s_sleep_tsc += sceKernelReadTsc() - t;
    return rc;
}

/* Hands the recorded frame to the worker; waits only if it is still busy. */
void __wrap_SDL_RenderPresent(SDL_Renderer *r)
{
    (void)r;
    if (s_video < 0) return;
    uint64_t t = sceKernelReadTsc();
    /* never hold up the game for the display: a late frame is made up by the
     * frame pacer, which only works if this does not wait for vsync */
    static uint64_t last, dropped, late, worst;
    if (last) {
        uint64_t d = t - last, hz = sceKernelGetTscFrequency();
        if (d > hz / 50) late++;                     /* more than 20 ms */
        if (d > worst) worst = d;
    }
    last = t;
    pthread_mutex_lock(&s_vlock);
    for (int i = 0; s_ready && i < 16; i++) {       /* at most 8 ms */
        pthread_mutex_unlock(&s_vlock);
        sceKernelUsleep(500);
        pthread_mutex_lock(&s_vlock);
    }
    if (!s_ready) {
        s_ready = s_rec;
        s_rec = s_rec == &s_frames[0] ? &s_frames[1] : &s_frames[0];
        pthread_cond_broadcast(&s_vcond);
    } else {
        dropped++;
    }
    pthread_mutex_unlock(&s_vlock);
    s_rec->n = 0;
    s_rec->used = 0;
    s_shown++;
    s_main = 1;

    static uint64_t mark, frames;
    uint64_t now = sceKernelReadTsc(), f = sceKernelGetTscFrequency();
    s_wait_tsc += now - t;
    frames++;
    if (!mark) mark = now;
    static uint64_t fps_mark, fps_frames;
    if (now - fps_mark >= f) {
        s_fps = (unsigned)((s_shown - fps_frames) * f / (now - fps_mark));
        fps_mark = now;
        fps_frames = s_shown;
    }
    if (now - mark >= 5 * f) {
        double per = 1000.0 / (double)f / (double)frames;
        printf("orbis: shown %llu in 5s, late %llu, worst %.1f ms, dropped %llu, video thread %.1f ms, wait %.1f ms, game thread sleeps %.1f ms\n",
               (unsigned long long)frames, (unsigned long long)late, (double)worst * 1000.0 / (double)f,
               (unsigned long long)dropped, __atomic_exchange_n(&s_blit_tsc, 0, __ATOMIC_RELAXED) * per,
               s_wait_tsc * per, s_sleep_tsc * per);
        s_sleep_tsc = 0;
        late = worst = dropped = 0;
        s_wait_tsc = frames = 0;
        mark = now;
    }
}

/* ---- textures ------------------------------------------------------------ */
SDL_Texture *__wrap_SDL_CreateTexture(SDL_Renderer *r, Uint32 format, int access, int w, int h)
{
    (void)r; (void)access;
    printf("orbis: texture %dx%d format %08X\n", w, h, format);
    Tex *t = (Tex *)calloc(1, sizeof *t);
    if (!t) return NULL;
    t->w = w;
    t->h = h;
    t->format = format;
    t->px = (uint32_t *)calloc((size_t)w * h, 4);
    if (!t->px) { free(t); return NULL; }
    return (SDL_Texture *)t;
}

void __wrap_SDL_DestroyTexture(SDL_Texture *texture)
{
    Tex *t = (Tex *)texture;
    if (t) { free(t->px); free(t); }
}

int __wrap_SDL_UpdateTexture(SDL_Texture *texture, const SDL_Rect *q, const void *px, int pitch)
{
    Tex *t = (Tex *)texture;
    if (!t || !px) return -1;
    SDL_Rect all = { 0, 0, t->w, t->h };
    if (!q) q = &all;
    if (q->x < 0 || q->y < 0 || q->x + q->w > t->w || q->y + q->h > t->h) return -1;
    for (int y = 0; y < q->h; y++)
        memcpy(t->px + (size_t)(q->y + y) * t->w + q->x, (const char *)px + (size_t)y * pitch,
               (size_t)q->w * 4);
    return 0;
}

int __wrap_SDL_LockTexture(SDL_Texture *texture, const SDL_Rect *q, void **px, int *pitch)
{
    Tex *t = (Tex *)texture;
    if (!t) return -1;
    *px = t->px + (q ? (size_t)q->y * t->w + q->x : 0);
    *pitch = t->w * 4;
    return 0;
}
void __wrap_SDL_UnlockTexture(SDL_Texture *t) { (void)t; }
int __wrap_SDL_SetTextureBlendMode(SDL_Texture *texture, SDL_BlendMode m)
{
    Tex *t = (Tex *)texture;
    if (t) t->blend = m == SDL_BLENDMODE_BLEND;
    return 0;
}

int __wrap_SDL_QueryTexture(SDL_Texture *texture, Uint32 *format, int *access, int *w, int *h)
{
    Tex *t = (Tex *)texture;
    if (!t) return -1;
    if (format) *format = t->format;
    if (access) *access = SDL_TEXTUREACCESS_STREAMING;
    if (w) *w = t->w;
    if (h) *h = t->h;
    return 0;
}

/* ---- window, renderer, init ---------------------------------------------- */
SDL_Window *__wrap_SDL_CreateWindow(const char *t, int x, int y, int w, int h, Uint32 f)
{
    (void)t; (void)x; (void)y; (void)w; (void)h; (void)f;
    return (SDL_Window *)&s_window;
}
void __wrap_SDL_DestroyWindow(SDL_Window *w) { (void)w; }
void __wrap_SDL_GetWindowSize(SDL_Window *win, int *w, int *h)
{
    (void)win;
    if (w) *w = OUT_W;
    if (h) *h = OUT_H;
}
Uint32 __wrap_SDL_GetWindowFlags(SDL_Window *w)
{
    (void)w;
    return SDL_WINDOW_SHOWN | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_INPUT_FOCUS;
}
Uint32 __wrap_SDL_GetWindowID(SDL_Window *w) { (void)w; return 1; }

SDL_Renderer *__wrap_SDL_CreateRenderer(SDL_Window *w, int i, Uint32 f)
{
    (void)w; (void)i; (void)f;
    video_init();
    return s_video >= 0 ? (SDL_Renderer *)&s_renderer : NULL;
}
void __wrap_SDL_DestroyRenderer(SDL_Renderer *r) { (void)r; }
int __wrap_SDL_GetRendererOutputSize(SDL_Renderer *r, int *w, int *h)
{
    (void)r;
    if (w) *w = OUT_W;
    if (h) *h = OUT_H;
    return 0;
}
int __wrap_SDL_RenderReadPixels(SDL_Renderer *r, const SDL_Rect *q, Uint32 format, void *px, int pitch)
{ (void)r; (void)q; (void)format; (void)px; (void)pitch; return -1; }

static void info(SDL_RendererInfo *i)
{
    memset(i, 0, sizeof *i);
    /* the host only accepts this driver name */
    i->name = "opengles2";
    i->flags = SDL_RENDERER_ACCELERATED;
    i->num_texture_formats = 1;
    i->texture_formats[0] = SDL_PIXELFORMAT_ARGB8888;
}
int __wrap_SDL_GetRendererInfo(SDL_Renderer *r, SDL_RendererInfo *i) { (void)r; info(i); return 0; }
int __wrap_SDL_GetNumRenderDrivers(void) { return 1; }
int __wrap_SDL_GetRenderDriverInfo(int n, SDL_RendererInfo *i) { if (n) return -1; info(i); return 0; }

/* a full-screen window that never moves */
static const SDL_DisplayMode s_mode = { SDL_PIXELFORMAT_ARGB8888, OUT_W, OUT_H, 60, NULL };
int __wrap_SDL_GetCurrentDisplayMode(int i, SDL_DisplayMode *m) { (void)i; *m = s_mode; return 0; }
int __wrap_SDL_GetDisplayUsableBounds(int i, SDL_Rect *r) { (void)i; r->x = r->y = 0; r->w = OUT_W; r->h = OUT_H; return 0; }
int __wrap_SDL_GetWindowDisplayIndex(SDL_Window *w) { (void)w; return 0; }
int __wrap_SDL_GetWindowBordersSize(SDL_Window *w, int *t, int *l, int *b, int *r)
{ (void)w; if (t) *t = 0; if (l) *l = 0; if (b) *b = 0; if (r) *r = 0; return 0; }
void __wrap_SDL_SetWindowBordered(SDL_Window *w, SDL_bool b) { (void)w; (void)b; }
int __wrap_SDL_SetWindowFullscreen(SDL_Window *w, Uint32 f) { (void)w; (void)f; return 0; }
int __wrap_SDL_SetWindowHitTest(SDL_Window *w, SDL_HitTest t, void *d) { (void)w; (void)t; (void)d; return 0; }
void __wrap_SDL_SetWindowPosition(SDL_Window *w, int x, int y) { (void)w; (void)x; (void)y; }
void __wrap_SDL_SetWindowSize(SDL_Window *w, int x, int y) { (void)w; (void)x; (void)y; }
SDL_Window *__wrap_SDL_GetKeyboardFocus(void) { return (SDL_Window *)&s_window; }
SDL_Window *__wrap_SDL_GetMouseFocus(void) { return (SDL_Window *)&s_window; }
int __wrap_SDL_ShowCursor(int t) { (void)t; return 0; }
int __wrap_SDL_ShowSimpleMessageBox(Uint32 f, const char *title, const char *m, SDL_Window *w)
{ (void)f; (void)w; printf("orbis: message box: %s: %s\n", title ? title : "", m ? m : ""); return 0; }
