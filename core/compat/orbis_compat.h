/* Force-included in every translation unit of the PS4 build: fills the gaps
 * between the framework's SDL 2.x usage and OpenOrbis' SDL 2.0.9. */
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <SDL.h>
#ifdef __cplusplus
extern "C" {
#endif
void arc4random_buf(void *buf, size_t n);

static inline uint64_t orbis_ticks64(void) { return (uint64_t)SDL_GetTicks(); }
#define SDL_GetTicks64 orbis_ticks64

typedef enum { SDL_ScaleModeNearest, SDL_ScaleModeLinear, SDL_ScaleModeBest } SDL_ScaleMode;
static inline int SDL_SetTextureScaleMode(SDL_Texture *t, SDL_ScaleMode m) { (void)t; (void)m; return 0; }
static inline int SDL_RenderSetVSync(SDL_Renderer *r, int v) { (void)r; (void)v; return -1; }
static inline SDL_bool SDL_GameControllerHasAxis(SDL_GameController *c, SDL_GameControllerAxis a)
{ (void)c; (void)a; return SDL_TRUE; }
#define SDL_CONTROLLER_BUTTON_MISC1 ((SDL_GameControllerButton)15)
#define SDL_HINT_JOYSTICK_HIDAPI_PS5_RUMBLE "SDL_JOYSTICK_HIDAPI_PS5_RUMBLE"
#define SDL_HINT_JOYSTICK_RAWINPUT "SDL_JOYSTICK_RAWINPUT"
#define SDL_LockSpinlock SDL_AtomicLock
#define SDL_UnlockSpinlock SDL_AtomicUnlock

#ifdef __cplusplus
}
#endif

/* Virtual joysticks (the host's overlay self-test) do not exist in 2.0.9. */
static inline int SDL_JoystickAttachVirtual(SDL_JoystickType t, int a, int b, int h)
{ (void)t; (void)a; (void)b; (void)h; return -1; }
static inline int SDL_JoystickSetVirtualButton(SDL_Joystick *j, int b, Uint8 v)
{ (void)j; (void)b; (void)v; return -1; }
static inline int SDL_JoystickSetVirtualAxis(SDL_Joystick *j, int a, Sint16 v)
{ (void)j; (void)a; (void)v; return -1; }
