#!/usr/bin/env bash
# Builds the pkg of one game from $PS4R_WORK/game.elf (started by ps4recomp.py).
# The pkg holds the ROM and recompiled game code: private use only.
set -euo pipefail
CORE="$(cd "$(dirname "$0")" && pwd)"
PROJ="$PS4R_PROJECT"
T="${OO_PS4_TOOLCHAIN:-$HOME/.local/share/openorbis-0.5.4/x/OpenOrbis/PS4Toolchain}"
export OO_PS4_TOOLCHAIN="$(cygpath -m "$T")" DOTNET_ROLL_FORWARD=Major
BIN="$T/bin/windows"
TITLE="$PS4R_TITLE"
TITLE_ID="$PS4R_TITLE_ID"
CONTENT_ID="$PS4R_CONTENT_ID"
VERSION="$PS4R_VERSION"
cd "$PS4R_WORK"

P=pkg
rm -rf $P
mkdir -p $P/sce_sys/about $P/sce_module $P/assets/rom $P/assets/data/mods/preloaded
cp "$T/samples/SDL2/sce_module/"*.prx $P/sce_module/
cp "$T/samples/SDL2/sce_sys/about/right.sprx" $P/sce_sys/about/
cp "$T/samples/SDL2/sce_sys/icon0.png" $P/sce_sys/
if [ -n "$PS4R_COVER" ]; then python "$CORE/art.py" "$PS4R_COVER" $P/sce_sys; fi
cp "$PS4R_ROM" $P/assets/rom/game.sfc

D=$P/assets/data
cp "$CORE/config.ini" $D/
[ -d "$PROJ/mods/preloaded/packages" ] && cp -r "$PROJ/mods/preloaded/packages" $D/mods/preloaded/
(cd $D && find . -type f | sed 's|^\./||' | sort) > $P/assets/files.txt

export MSYS2_ARG_CONV_EXCL='*'
"$BIN/create-fself.exe" -in game.elf --out game.oelf --eboot $P/eboot.bin --paid 0x3800000000000011
cd $P
sfo() { "$BIN/PkgTool.Core.exe" "$@" >/dev/null; }
sfo sfo_new sce_sys/param.sfo
set_int() { sfo sfo_setentry sce_sys/param.sfo "$1" --type Integer --maxsize 4 --value "$2"; }
set_str() { sfo sfo_setentry sce_sys/param.sfo "$1" --type Utf8 --maxsize "$2" --value "$3"; }
set_int APP_TYPE 1
set_str APP_VER 8 "$VERSION"
set_int ATTRIBUTE 0
set_str CATEGORY 4 gd
set_str CONTENT_ID 48 "$CONTENT_ID"
set_int DOWNLOAD_DATA_SIZE 0
set_int SYSTEM_VER 0
set_str TITLE 128 "$TITLE"
set_str TITLE_ID 12 "$TITLE_ID"
set_str VERSION 8 "$VERSION"
FILES="eboot.bin sce_sys/about/right.sprx sce_sys/param.sfo sce_sys/icon0.png"
[ -f sce_sys/pic1.png ] && FILES="$FILES sce_sys/pic1.png"
FILES="$FILES $(find sce_module assets -type f | sort | tr '\n' ' ')"
"$BIN/create-gp4.exe" -out pkg.gp4 --content-id="$CONTENT_ID" --files "$FILES"
MSYS2_ARG_CONV_EXCL= python "$CORE/fix_gp4.py" pkg.gp4
"$BIN/PkgTool.Core.exe" pkg_build pkg.gp4 .. >/dev/null
cd ..
echo "validation failures: $("$BIN/PkgTool.Core.exe" pkg_validate "$CONTENT_ID.pkg" | grep -c FAIL || true)"
ls -l ./*.pkg
