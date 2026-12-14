#!/usr/bin/env bash
set -euo pipefail
W="$PS4R_WORK"
T="${OO_PS4_TOOLCHAIN:-$HOME/.local/share/openorbis-0.5.4/x/OpenOrbis/PS4Toolchain}"
TW="$(cygpath -m "$T")"
export PATH="$HOME/.local/share/retcomm/toolchains/cmake-clang-v1/1.0.14/bin:$PATH"
WRAP="main sysconf clock_gettime gettimeofday getcwd realpath malloc calloc realloc freopen _write write _writev memcmp stat lstat fstat fopen open mkdir rename remove unlink rmdir access opendir nanosleep SDL_Delay"
# window, renderer and textures: port/orbis_video.c
for f in SetRenderDrawColor RenderClear RenderFillRect RenderCopy RenderPresent CreateTexture DestroyTexture \
         UpdateTexture LockTexture UnlockTexture SetTextureBlendMode QueryTexture CreateWindow DestroyWindow \
         GetWindowSize GetWindowFlags GetWindowID CreateRenderer DestroyRenderer GetRendererOutputSize \
         RenderReadPixels GetRendererInfo GetNumRenderDrivers GetRenderDriverInfo GetCurrentDisplayMode \
         GetDisplayUsableBounds GetWindowDisplayIndex GetWindowBordersSize SetWindowBordered SetWindowFullscreen \
         SetWindowHitTest SetWindowPosition SetWindowSize GetKeyboardFocus GetMouseFocus ShowCursor ShowSimpleMessageBox; do
    WRAP="$WRAP SDL_$f"; done
# pad, shortcuts and menu: port/orbis_pad.c
for f in Init InitSubSystem WasInit PollEvent GetKeyboardState OpenAudioDevice NumJoysticks IsGameController \
         GameControllerOpen GameControllerClose GameControllerFromInstanceID GameControllerGetJoystick \
         GameControllerName GameControllerGetPlayerIndex GameControllerGetButton GameControllerGetAxis \
         JoystickInstanceID JoystickGetGUID JoystickName JoystickNameForIndex JoystickOpen JoystickClose \
         JoystickNumAxes JoystickGetAxis; do
    WRAP="$WRAP SDL_$f"; done
FLAGS=""
for f in $WRAP; do FLAGS="$FLAGS --wrap=$f"; done
ld.lld -m elf_x86_64 -pie --lto-O3 -mllvm -emulated-tls -mllvm -mcpu=btver2 --script "$TW/link.x" --eh-frame-hdr -o "$W/game.elf" \
    "-L$TW/lib" -lc -lkernel -lkernel_exception -lc++ -lSceUserService -lSceVideoOut -lSceAudioOut \
    -lSceSystemService -lScePad -lSceSysmodule -lSceNet -lSDL2 $FLAGS "$TW/lib/crt1.o" "@$W/objs.rsp" "$@"
ls -l "$W/game.elf"
