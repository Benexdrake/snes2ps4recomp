/* One DualShock 4 as SDL game controller 0, the touch pad shortcuts and the
 * in-game menu. Nothing in the framework is changed: the pad arrives as SDL
 * controller events, and shortcuts reach the host as its own keyboard keys
 * (save and load, state browser, fast forward). Hooked with ld --wrap. */
#include <stdio.h>
#include <string.h>
#include <SDL.h>
#include <orbis/libkernel.h>
#include <orbis/Pad.h>
#include <orbis/UserService.h>
#include "orbis_menu.h"

int sceSystemServiceLoadExec(const char *path, char *const argv[]);
void orbis_video_menu(const uint32_t *image, int w, int h);
extern volatile uint32_t orbis_inject_mask;     /* port/orbis_video.c */
extern volatile int orbis_inject_frames;

#define CFG   ORBIS_DATA "/menu.cfg"
#define STATE ORBIS_DATA "/mods/preloaded/state.toml"
#define MAX_GAME 16

/* ---- menu settings ------------------------------------------------------- */
static int s_fps, s_slot;
static int s_value[MAX_GAME], s_applied[MAX_GAME];

static int game_items(void)
{
    return orbis_menu_item_count < MAX_GAME ? orbis_menu_item_count : MAX_GAME;
}

static void key_of(const OrbisMenuItem *m, char *out, size_t n)
{
    snprintf(out, n, "%s/%s/%s", m->package, m->feature, m->option[0] ? m->option : "on");
}

/* state.toml is what the mod system reads at start. It is only written once the
 * menu has been used, so the manifests' defaults apply until then. */
static void write_state(void)
{
    FILE *f = fopen(STATE, "w");
    if (!f) { printf("orbis: cannot write %s\n", STATE); return; }
    fprintf(f, "format_version = 1\n");
    int n = game_items();
    for (int i = 0; i < n; i++) {
        const OrbisMenuItem *m = &orbis_menu_items[i];
        int seen = 0;
        for (int j = 0; j < i; j++) seen |= !strcmp(orbis_menu_items[j].package, m->package);
        if (!seen) fprintf(f, "\n[[package]]\nid = \"%s\"\nversion = \"%s\"\n", m->package, m->version);
    }
    for (int i = 0; i < n; i++) {
        const OrbisMenuItem *m = &orbis_menu_items[i];
        if (m->kind == ORBIS_MENU_CHEAT) continue;
        int seen = 0;
        for (int j = 0; j < i; j++)
            seen |= orbis_menu_items[j].kind != ORBIS_MENU_CHEAT && !strcmp(orbis_menu_items[j].feature, m->feature)
                    && !strcmp(orbis_menu_items[j].package, m->package);
        if (seen) continue;
        int on = 1;
        for (int j = 0; j < n; j++)
            if (orbis_menu_items[j].kind == ORBIS_MENU_MOD && !strcmp(orbis_menu_items[j].feature, m->feature)
                    && !strcmp(orbis_menu_items[j].package, m->package))
                on = s_value[j];
        fprintf(f, "\n[[feature]]\npackage_id = \"%s\"\nid = \"%s\"\nenabled = %s\n",
                m->package, m->feature, on ? "true" : "false");
        int values = 0;
        for (int j = 0; j < n; j++) {
            const OrbisMenuItem *o = &orbis_menu_items[j];
            if (o->kind != ORBIS_MENU_OPTION || strcmp(o->feature, m->feature) || strcmp(o->package, m->package))
                continue;
            if (!values++) fprintf(f, "\n[feature.values]\n");
            fprintf(f, "%s = \"%s\"\n", o->option, o->values[s_value[j]]);
        }
    }
    fclose(f);
}

/* called once before the runtime starts */
void orbis_menu_load(void)
{
    for (int i = 0; i < game_items(); i++)
        s_value[i] = orbis_menu_items[i].kind == ORBIS_MENU_MOD ? orbis_menu_items[i].def : 0;
    FILE *f = fopen(CFG, "r");
    if (f) {
        char key[128], want[128];
        int value;
        while (fscanf(f, " %127[^= ] = %d", key, &value) == 2) {
            if (!strcmp(key, "show_fps")) s_fps = value != 0;
            if (!strcmp(key, "slot")) s_slot = value >= 0 && value < 10 ? value : 0;
            for (int i = 0; i < game_items(); i++) {
                const OrbisMenuItem *m = &orbis_menu_items[i];
                key_of(m, want, sizeof want);
                if (m->kind == ORBIS_MENU_CHEAT || strcmp(key, want)) continue;
                if (m->kind == ORBIS_MENU_MOD) s_value[i] = value != 0;
                else if (value >= 0 && value < m->count) s_value[i] = value;
            }
        }
        fclose(f);
        write_state();
    }
    memcpy(s_applied, s_value, sizeof s_value);
}

static void save_menu(void)
{
    FILE *f = fopen(CFG, "w");
    if (f) {
        fprintf(f, "show_fps=%d\nslot=%d\n", s_fps, s_slot);
        for (int i = 0; i < game_items(); i++) {
            char key[128];
            key_of(&orbis_menu_items[i], key, sizeof key);
            if (orbis_menu_items[i].kind != ORBIS_MENU_CHEAT) fprintf(f, "%s=%d\n", key, s_value[i]);
        }
        fclose(f);
    }
    write_state();
}

int orbis_menu_show_fps(void) { return s_fps; }

/* ---- synthetic events ---------------------------------------------------- */
#define QUEUE 64
static SDL_Event s_queue[QUEUE];
static int s_head, s_tail;

static void push(const SDL_Event *e)
{
    if (s_tail - s_head < QUEUE) s_queue[s_tail++ % QUEUE] = *e;
}

static void push_key(SDL_Scancode code, SDL_Keycode sym, Uint16 mod, int down)
{
    SDL_Event e;
    memset(&e, 0, sizeof e);
    e.type = down ? SDL_KEYDOWN : SDL_KEYUP;
    e.key.windowID = 1;
    e.key.state = down ? SDL_PRESSED : SDL_RELEASED;
    e.key.keysym.scancode = code;
    e.key.keysym.sym = sym;
    e.key.keysym.mod = mod;
    push(&e);
}

static void tap_key(SDL_Scancode code, SDL_Keycode sym, Uint16 mod)
{
    push_key(code, sym, mod, 1);
    push_key(code, sym, mod, 0);
}

/* button presses made by the port last a fixed time: how often the host drains
 * its events per frame must not matter */
static int s_cheat_key;
static Uint32 s_cheat_until;

static int pending(Uint32 until) { return until && !SDL_TICKS_PASSED(SDL_GetTicks(), until); }

/* ---- pad ----------------------------------------------------------------- */
static int s_pad = -1;

static void pad_init(void)
{
    int32_t user = 0;
    if (s_pad >= 0) return;
    sceUserServiceInitialize(NULL);
    scePadInit();
    sceUserServiceGetInitialUser(&user);
    s_pad = scePadOpen(user, 0, 0, NULL);
    printf("orbis: pad handle %d\n", s_pad);
}

static OrbisPadData pad_state(void)
{
    OrbisPadData d;
    memset(&d, 0, sizeof d);
    d.leftStick.x = d.leftStick.y = d.rightStick.x = d.rightStick.y = 128;
    if (s_pad >= 0) scePadReadState(s_pad, &d);
    d.buttons |= orbis_inject_mask;
    if (orbis_inject_frames > 0 && --orbis_inject_frames == 0) orbis_inject_mask = 0;
    return d;
}

static const uint32_t MAP[SDL_CONTROLLER_BUTTON_MAX] = {
    [SDL_CONTROLLER_BUTTON_A] = ORBIS_PAD_BUTTON_CROSS,
    [SDL_CONTROLLER_BUTTON_B] = ORBIS_PAD_BUTTON_CIRCLE,
    [SDL_CONTROLLER_BUTTON_X] = ORBIS_PAD_BUTTON_SQUARE,
    [SDL_CONTROLLER_BUTTON_Y] = ORBIS_PAD_BUTTON_TRIANGLE,
    [SDL_CONTROLLER_BUTTON_BACK] = ORBIS_PAD_BUTTON_TOUCH_PAD,
    [SDL_CONTROLLER_BUTTON_START] = ORBIS_PAD_BUTTON_OPTIONS,
    [SDL_CONTROLLER_BUTTON_LEFTSTICK] = ORBIS_PAD_BUTTON_L3,
    [SDL_CONTROLLER_BUTTON_RIGHTSTICK] = ORBIS_PAD_BUTTON_R3,
    [SDL_CONTROLLER_BUTTON_LEFTSHOULDER] = ORBIS_PAD_BUTTON_L1,
    [SDL_CONTROLLER_BUTTON_RIGHTSHOULDER] = ORBIS_PAD_BUTTON_R1,
    [SDL_CONTROLLER_BUTTON_DPAD_UP] = ORBIS_PAD_BUTTON_UP,
    [SDL_CONTROLLER_BUTTON_DPAD_DOWN] = ORBIS_PAD_BUTTON_DOWN,
    [SDL_CONTROLLER_BUTTON_DPAD_LEFT] = ORBIS_PAD_BUTTON_LEFT,
    [SDL_CONTROLLER_BUTTON_DPAD_RIGHT] = ORBIS_PAD_BUTTON_RIGHT,
};
static uint32_t s_sent;             /* buttons the host has been told are down */
static Sint16 s_axis[SDL_CONTROLLER_AXIS_MAX];

static void send_buttons(uint32_t buttons)
{
    for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++) {
        int now = MAP[b] && (buttons & MAP[b]), was = MAP[b] && (s_sent & MAP[b]);
        if (now == was) continue;
        SDL_Event e;
        memset(&e, 0, sizeof e);
        e.type = now ? SDL_CONTROLLERBUTTONDOWN : SDL_CONTROLLERBUTTONUP;
        e.cbutton.button = (Uint8)b;
        e.cbutton.state = now ? SDL_PRESSED : SDL_RELEASED;
        push(&e);
    }
    s_sent = buttons;
}

static void send_axes(const OrbisPadData *d)
{
    const Sint16 v[SDL_CONTROLLER_AXIS_MAX] = {
        (Sint16)((d->leftStick.x - 128) * 256), (Sint16)((d->leftStick.y - 128) * 256),
        (Sint16)((d->rightStick.x - 128) * 256), (Sint16)((d->rightStick.y - 128) * 256),
        (Sint16)(d->analogButtons.l2 * 128), (Sint16)(d->analogButtons.r2 * 128),
    };
    for (int a = 0; a < SDL_CONTROLLER_AXIS_MAX; a++) {
        if (v[a] >> 9 == s_axis[a] >> 9) continue;
        SDL_Event e;
        memset(&e, 0, sizeof e);
        e.type = SDL_CONTROLLERAXISMOTION;
        e.caxis.axis = (Uint8)a;
        e.caxis.value = s_axis[a] = v[a];
        push(&e);
    }
}

/* ---- drawing ------------------------------------------------------------- */
#define W 480
#define H 270
/* 5x7 font, one byte per row, bit 4 = left pixel */
static const struct { char c; unsigned char row[7]; } FONT[] = {
    {'A',{14,17,17,31,17,17,17}}, {'B',{30,17,17,30,17,17,30}}, {'C',{14,17,16,16,16,17,14}},
    {'D',{30,17,17,17,17,17,30}}, {'E',{31,16,16,30,16,16,31}}, {'F',{31,16,16,30,16,16,16}},
    {'G',{14,17,16,23,17,17,14}}, {'H',{17,17,17,31,17,17,17}}, {'I',{14,4,4,4,4,4,14}},
    {'J',{7,2,2,2,2,18,12}},      {'K',{17,18,20,24,20,18,17}}, {'L',{16,16,16,16,16,16,31}},
    {'M',{17,27,21,21,17,17,17}}, {'N',{17,25,21,19,17,17,17}}, {'O',{14,17,17,17,17,17,14}},
    {'P',{30,17,17,30,16,16,16}}, {'Q',{14,17,17,17,21,18,13}}, {'R',{30,17,17,30,20,18,17}},
    {'S',{15,16,16,14,1,1,30}},   {'T',{31,4,4,4,4,4,4}},       {'U',{17,17,17,17,17,17,14}},
    {'V',{17,17,17,17,17,10,4}},  {'W',{17,17,17,21,21,21,10}}, {'X',{17,17,10,4,10,17,17}},
    {'Y',{17,17,10,4,4,4,4}},     {'Z',{31,1,2,4,8,16,31}},
    {'0',{14,17,19,21,25,17,14}}, {'1',{4,12,4,4,4,4,14}},      {'2',{14,17,1,2,4,8,31}},
    {'3',{31,2,4,2,1,17,14}},     {'4',{2,6,10,18,31,2,2}},     {'5',{31,16,30,1,1,17,14}},
    {'6',{6,8,16,30,17,17,14}},   {'7',{31,1,2,4,8,8,8}},       {'8',{14,17,17,14,17,17,14}},
    {'9',{14,17,17,15,1,2,12}},
    {'/',{1,1,2,4,8,16,16}},      {'-',{0,0,0,31,0,0,0}},       {':',{0,4,0,0,0,4,0}},
    {'*',{0,21,14,31,14,21,0}},   {'>',{8,4,2,1,2,4,8}},        {'+',{0,4,4,31,4,4,0}},
    {'<',{2,4,8,16,8,4,2}},
};

static uint32_t s_image[W * H];

static void rect(int x, int y, int w, int h, uint32_t color)
{
    for (int j = y; j < y + h && j < H; j++)
        for (int i = x; i < x + w && i < W; i++) s_image[j * W + i] = color;
}

static void glyphs(uint32_t *out, int stride, int scale, int x, int y, const char *s, uint32_t color)
{
    for (; *s; s++, x += 6 * scale)
        for (size_t g = 0; g < sizeof FONT / sizeof FONT[0]; g++) {
            if (FONT[g].c != *s) continue;
            for (int j = 0; j < 7 * scale; j++)
                for (int i = 0; i < 5 * scale; i++)
                    if (FONT[g].row[j / scale] & (16 >> (i / scale))) out[(y + j) * stride + x + i] = color;
            break;
        }
}

static void text(int x, int y, const char *s, uint32_t color) { glyphs(s_image, W, 1, x, y, s, color); }

/* frame rate, top left of the 1920x1080 picture */
void orbis_menu_number(uint32_t *fb, int stride, unsigned value)
{
    char s[12];
    snprintf(s, sizeof s, "%u", value);
    for (int y = 16; y < 16 + 36; y++)
        for (int x = 16; x < 16 + 100; x++) fb[y * stride + x] = 0xFF000000u;
    glyphs(fb, stride, 4, 24, 20, s, 0xFFFFFF00u);
}

/* ---- menu ---------------------------------------------------------------- */
enum { ROW_SAVE, ROW_LOAD, ROW_BROWSE, ROW_FPS, ROW_GAME, ROW_RESET, ROW_RESTART, ROW_BACK };

static int row_count(void) { return game_items() + 7; }

static int row_kind(int row, int *item)
{
    if (row < 4) return row;                             /* save, load, browse, fps */
    if (row < 4 + game_items()) { *item = row - 4; return ROW_GAME; }
    return ROW_RESET + (row - 4 - game_items());
}

static void paint(int cursor)
{
    const uint32_t panel = 0xFF10151C, edge = 0xFF5A6B80, white = 0xFFE8E8E8,
                   grey = 0xFF8A94A0, yellow = 0xFFFFD84A, bar = 0xFF2C3A4D;
    int rows = row_count(), pitch = 13, height = rows * pitch + 56;
    if (height > H - 4) { pitch = (H - 60) / rows; height = rows * pitch + 56; }
    int top = (H - height) / 2, left = 90, width = 300;
    memset(s_image, 0, sizeof s_image);
    rect(left - 2, top - 2, width + 4, height + 4, edge);
    rect(left, top, width, height, panel);
    text(left + 12, top + 9, "MENUE", yellow);
    int restart = 0;
    for (int row = 0; row < rows; row++) {
        int y = top + 28 + row * pitch, item = 0, kind = row_kind(row, &item);
        const char *label = "", *value = "";
        char slot[16];
        snprintf(slot, sizeof slot, "< SLOT %d >", s_slot + 1);
        if (kind == ROW_SAVE) { label = "SPEICHERN"; value = slot; }
        else if (kind == ROW_LOAD) { label = "LADEN"; value = slot; }
        else if (kind == ROW_BROWSE) label = "SPIELSTAENDE MIT BILDERN";
        else if (kind == ROW_FPS) { label = "FPS-ANZEIGE"; value = s_fps ? "AN" : "AUS"; }
        else if (kind == ROW_GAME) {
            const OrbisMenuItem *m = &orbis_menu_items[item];
            label = m->label;
            if (m->kind == ORBIS_MENU_MOD) value = s_value[item] ? "AN" : "AUS";
            if (m->kind == ORBIS_MENU_OPTION) value = m->names[s_value[item]];
            if (m->kind != ORBIS_MENU_CHEAT && s_value[item] != s_applied[item]) restart = 1;
        }
        else if (kind == ROW_RESET) label = "SPIEL ZURUECKSETZEN";
        else if (kind == ROW_RESTART) label = "APP NEU STARTEN";
        else label = "ZURUECK";
        if (row == cursor) rect(left + 6, y - 3, width - 12, pitch, bar);
        text(left + 12, y, label, row == cursor ? yellow : white);
        int changed = kind == ROW_GAME && s_value[item] != s_applied[item];
        text(left + width - 12 - (int)strlen(value) * 6, y, value, changed ? yellow : grey);
    }
    text(left + 12, top + height - 17,
         restart ? "GELB: GILT NACH APP-NEUSTART" : "KREUZ: WAEHLEN   KREIS: ZURUECK",
         restart ? yellow : grey);
}

static SDL_AudioDeviceID s_audio;

/* Runs with the game stopped until the menu is closed. */
static void menu(void)
{
    int cursor = 0;
    uint32_t last = 0xFFFFFFFFu;                 /* ignore what is already held */
    if (s_audio) SDL_PauseAudioDevice(s_audio, 1);
    send_buttons(0);
    for (;;) {
        OrbisPadData d = pad_state();
        uint32_t pressed = d.buttons & ~last;
        last = d.buttons;
        int rows = row_count(), item = 0;
        if (pressed & ORBIS_PAD_BUTTON_UP) cursor = (cursor + rows - 1) % rows;
        if (pressed & ORBIS_PAD_BUTTON_DOWN) cursor = (cursor + 1) % rows;
        int kind = row_kind(cursor, &item);
        int accept = pressed & ORBIS_PAD_BUTTON_CROSS;
        int step = pressed & ORBIS_PAD_BUTTON_LEFT ? -1
                 : pressed & (ORBIS_PAD_BUTTON_RIGHT | ORBIS_PAD_BUTTON_CROSS) ? 1 : 0;
        if (pressed & ORBIS_PAD_BUTTON_CIRCLE) break;
        if ((kind == ROW_SAVE || kind == ROW_LOAD) && step && !accept) {
            s_slot = (s_slot + 10 + step) % 10;
            save_menu();
        } else if ((kind == ROW_SAVE || kind == ROW_LOAD) && accept) {
            tap_key((SDL_Scancode)(SDL_SCANCODE_F1 + s_slot), SDLK_F1 + s_slot, kind == ROW_SAVE ? KMOD_LSHIFT : 0);
            break;
        } else if (kind == ROW_BROWSE && accept) {
            tap_key(SDL_SCANCODE_F11, SDLK_F11, 0);
            break;
        } else if (kind == ROW_FPS && step) {
            s_fps = !s_fps;
            save_menu();
        } else if (kind == ROW_GAME) {
            const OrbisMenuItem *m = &orbis_menu_items[item];
            if (m->kind == ORBIS_MENU_CHEAT && accept) {
                s_cheat_key = m->key;
                s_cheat_until = SDL_GetTicks() + 150;
                break;
            }
            if (m->kind == ORBIS_MENU_MOD && step) { s_value[item] = !s_value[item]; save_menu(); }
            if (m->kind == ORBIS_MENU_OPTION && step) {
                s_value[item] = (s_value[item] + m->count + step) % m->count;
                save_menu();
            }
        } else if (kind == ROW_RESET && accept) {
            tap_key(SDL_SCANCODE_R, SDLK_r, KMOD_LCTRL);
            break;
        } else if (kind == ROW_RESTART && accept) {
            sceSystemServiceLoadExec("/app0/eboot.bin", NULL);
        } else if (kind == ROW_BACK && accept) {
            break;
        }
        paint(cursor);
        orbis_video_menu(s_image, W, H);
        sceKernelUsleep(16000);
    }
    /* wait for release so the closing press does not reach the game */
    for (int i = 0; i < 100 && (pad_state().buttons & (ORBIS_PAD_BUTTON_CROSS | ORBIS_PAD_BUTTON_CIRCLE)); i++)
        sceKernelUsleep(10000);
    if (s_audio) SDL_PauseAudioDevice(s_audio, 0);
}

/* ---- once per drained event queue ---------------------------------------- */
static void update(void)
{
    static uint32_t last, hidden;
    static int added, touch_used, turbo;
    static Uint32 select_until;
    if (!added) {
        SDL_Event e;
        memset(&e, 0, sizeof e);
        e.type = SDL_CONTROLLERDEVICEADDED;
        push(&e);
        added = 1;
    }
    OrbisPadData d = pad_state();
    uint32_t raw = d.buttons, pressed = raw & ~last;
    int touch = (raw & ORBIS_PAD_BUTTON_TOUCH_PAD) != 0, was_touch = (last & ORBIS_PAD_BUTTON_TOUCH_PAD) != 0;
    last = raw;

    hidden &= raw;                       /* a shortcut button stays hidden until released */
    if (touch) {
        if (!was_touch) touch_used = 0;
        if (pressed & ORBIS_PAD_BUTTON_L3) {
            touch_used = 1;
            hidden |= ORBIS_PAD_BUTTON_L3;
            menu();
            last = pad_state().buttons;
            hidden = last;
            touch_used = 1;
            return;
        }
        if (pressed & ORBIS_PAD_BUTTON_R1) {
            touch_used = 1;
            hidden |= ORBIS_PAD_BUTTON_R1;
            tap_key(SDL_SCANCODE_F11, SDLK_F11, 0);
        }
        if (pressed & ORBIS_PAD_BUTTON_L1) { touch_used = 1; hidden |= ORBIS_PAD_BUTTON_L1; }
    }
    int fast = touch && (raw & ORBIS_PAD_BUTTON_L1) != 0;
    if (fast != turbo) { turbo = fast; push_key(SDL_SCANCODE_TAB, SDLK_TAB, 0, fast); }

    uint32_t game = raw & ~hidden & ~(uint32_t)ORBIS_PAD_BUTTON_TOUCH_PAD;
    /* Select is sent when the touch pad is released without a shortcut; with R3
     * it is held, which is the host's rewind gesture. */
    if (touch && (raw & ORBIS_PAD_BUTTON_R3)) { touch_used = 1; game |= ORBIS_PAD_BUTTON_TOUCH_PAD; }
    if (!touch && was_touch && !touch_used) select_until = SDL_GetTicks() + 60;
    if (pending(select_until)) game |= ORBIS_PAD_BUTTON_TOUCH_PAD;
    send_buttons(game);
    send_axes(&d);
}

/* ---- SDL ------------------------------------------------------------------ */
int __real_SDL_PollEvent(SDL_Event *e);
int __wrap_SDL_PollEvent(SDL_Event *e)
{
    static int updated;
    if (!e) return __real_SDL_PollEvent(e);
    if (s_head == s_tail) {
        if (__real_SDL_PollEvent(e)) return 1;
        if (!updated) { updated = 1; update(); }
        if (s_head == s_tail) { updated = 0; return 0; }
    }
    *e = s_queue[s_head++ % QUEUE];
    return 1;
}

const Uint8 *__real_SDL_GetKeyboardState(int *n);
const Uint8 *__wrap_SDL_GetKeyboardState(int *n)
{
    static Uint8 keys[SDL_NUM_SCANCODES];
    int count = 0;
    const Uint8 *real = __real_SDL_GetKeyboardState(&count);
    memset(keys, 0, sizeof keys);
    if (real) memcpy(keys, real, count < SDL_NUM_SCANCODES ? count : SDL_NUM_SCANCODES);
    if (pending(s_cheat_until) && s_cheat_key < SDL_NUM_SCANCODES) keys[s_cheat_key] = 1;
    if (n) *n = SDL_NUM_SCANCODES;
    return keys;
}

SDL_AudioDeviceID __real_SDL_OpenAudioDevice(const char *dev, int capture, const SDL_AudioSpec *want,
                                             SDL_AudioSpec *have, int changes);
SDL_AudioDeviceID __wrap_SDL_OpenAudioDevice(const char *dev, int capture, const SDL_AudioSpec *want,
                                             SDL_AudioSpec *have, int changes)
{
    s_audio = __real_SDL_OpenAudioDevice(dev, capture, want, have, changes);
    printf("orbis: audio device %u, %d Hz, %u samples %s\n", s_audio, want->freq, want->samples,
           s_audio ? "" : SDL_GetError());
    return s_audio;
}

static int s_token;
#define PAD_HANDLE ((SDL_GameController *)&s_token)

int __wrap_SDL_NumJoysticks(void) { pad_init(); return 1; }
SDL_bool __wrap_SDL_IsGameController(int i) { return i == 0 ? SDL_TRUE : SDL_FALSE; }
SDL_GameController *__wrap_SDL_GameControllerOpen(int i) { pad_init(); return i == 0 ? PAD_HANDLE : NULL; }
void __wrap_SDL_GameControllerClose(SDL_GameController *c) { (void)c; }
SDL_GameController *__wrap_SDL_GameControllerFromInstanceID(SDL_JoystickID id) { return id == 0 ? PAD_HANDLE : NULL; }
SDL_Joystick *__wrap_SDL_GameControllerGetJoystick(SDL_GameController *c) { return (SDL_Joystick *)c; }
const char *__wrap_SDL_GameControllerName(SDL_GameController *c) { (void)c; return "DualShock 4"; }
int __wrap_SDL_GameControllerGetPlayerIndex(SDL_GameController *c) { (void)c; return 0; }
Uint8 __wrap_SDL_GameControllerGetButton(SDL_GameController *c, SDL_GameControllerButton b)
{
    if (!c || (unsigned)b >= SDL_CONTROLLER_BUTTON_MAX || !MAP[b]) return 0;
    return (s_sent & MAP[b]) != 0;
}
Sint16 __wrap_SDL_GameControllerGetAxis(SDL_GameController *c, SDL_GameControllerAxis a)
{
    return c && (unsigned)a < SDL_CONTROLLER_AXIS_MAX ? s_axis[a] : 0;
}
SDL_JoystickID __wrap_SDL_JoystickInstanceID(SDL_Joystick *j) { (void)j; return 0; }
SDL_JoystickGUID __wrap_SDL_JoystickGetGUID(SDL_Joystick *j)
{
    SDL_JoystickGUID g = { { 3,0,0,0, 0x4C,0x05,0,0, 0xCC,0x09,0,0, 0,0,0,0 } };
    (void)j;
    return g;
}
const char *__wrap_SDL_JoystickName(SDL_Joystick *j) { (void)j; return "DualShock 4"; }
const char *__wrap_SDL_JoystickNameForIndex(int i) { (void)i; return "DualShock 4"; }
SDL_Joystick *__wrap_SDL_JoystickOpen(int i) { (void)i; return (SDL_Joystick *)&s_token; }
void __wrap_SDL_JoystickClose(SDL_Joystick *j) { (void)j; }
int __wrap_SDL_JoystickNumAxes(SDL_Joystick *j) { (void)j; return 0; }
Sint16 __wrap_SDL_JoystickGetAxis(SDL_Joystick *j, int a) { (void)j; (void)a; return 0; }

/* joystick and controller subsystems are never started */
#define STRIP (SDL_INIT_GAMECONTROLLER | SDL_INIT_JOYSTICK | SDL_INIT_HAPTIC | SDL_INIT_SENSOR)
static Uint32 s_faked;
int __real_SDL_Init(Uint32 f);
int __real_SDL_InitSubSystem(Uint32 f);
Uint32 __real_SDL_WasInit(Uint32 f);

static Uint32 strip(Uint32 f)
{
    s_faked |= f & (SDL_INIT_VIDEO | STRIP);
    pad_init();
    f &= ~(Uint32)STRIP;
    if (f & SDL_INIT_VIDEO) f = (f & ~(Uint32)SDL_INIT_VIDEO) | SDL_INIT_EVENTS;
    return f;
}
int __wrap_SDL_Init(Uint32 f)
{
    int rc = __real_SDL_Init(strip(f));
    printf("orbis: SDL_Init %08X %s\n", f, rc ? SDL_GetError() : "ok");
    return rc;
}
int __wrap_SDL_InitSubSystem(Uint32 f)
{
    Uint32 real = strip(f);
    int rc = real ? __real_SDL_InitSubSystem(real) : 0;
    if (rc) printf("orbis: SDL_InitSubSystem %08X failed: %s\n", f, SDL_GetError());
    return rc;
}
Uint32 __wrap_SDL_WasInit(Uint32 f)
{
    if (!f) return __real_SDL_WasInit(0) | s_faked;
    return __real_SDL_WasInit(f) | (s_faked & f);
}
