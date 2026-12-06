#!/bin/bash
# Build xsystem4 for PS Vita and package a VPK.
# Usage: vita/build.sh [output.vpk]   (run from anywhere; configure first with vita/configure.sh)
#
# LiveArea art (icon0.png, livearea/contents/*) is taken from vita/sce_sys
# when it exists. It is not part of the repository.
set -e -o pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$REPO/../xsystem4-test.vpk}"
TITLE="${VITA_TITLE:-Rance 01: The Quest for Hikari}"
TITLE_ID="${VITA_TITLE_ID:-XSRN00001}"
APP_VER="${VITA_APP_VER:-01.00}"
: "${VITASDK:=/usr/local/vitasdk}"
export VITASDK PATH="$VITASDK/bin:$PATH"
cd "$REPO"

touch src/system4.c   # refresh the build stamp in the log
if ! ninja -C build-vita > build-vita/ninja.log 2>&1; then
	grep -E "error:" build-vita/ninja.log | head -n 20
	echo "BUILD FAILED (full log: build-vita/ninja.log)"; exit 1
fi
arm-vita-eabi-strings build-vita/src/xsystem4 | grep "xsystem4 starting"

rm -f build-vita/xsystem4.velf build-vita/eboot.bin
vita-elf-create build-vita/src/xsystem4 build-vita/xsystem4.velf 2>&1 | tail -n 20
vita-make-fself -c build-vita/xsystem4.velf build-vita/eboot.bin 2>&1 | tail -n 5
vita-mksfoex -s TITLE_ID="$TITLE_ID" -s APP_VER="$APP_VER" "$TITLE" build-vita/param.sfo
SCE_SYS=()
[ -d vita/sce_sys ] && SCE_SYS=(-a vita/sce_sys=sce_sys)

# GLES2 shader variants live in shaders/vita and are packaged as app0:/shaders
rm -f "$OUT"
vita-pack-vpk -s build-vita/param.sfo -b build-vita/eboot.bin \
	-a shaders/vita=shaders -a fonts=fonts "${SCE_SYS[@]}" \
	"$OUT" 2>&1 | tail -n 5
ls -l --time-style=+%H:%M:%S "$OUT"
