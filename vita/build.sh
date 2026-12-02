#!/bin/bash
# Build xsystem4 for PS Vita and package a VPK.
# Usage: vita/build.sh [output.vpk]   (run from anywhere; build-vita must already be configured)
set -e -o pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$REPO/../xsystem4-test.vpk}"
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
vita-mksfoex -s TITLE_ID=XSYS40001 "xsystem4 test" build-vita/param.sfo

# GLES2 shader variants live in shaders/vita and are packaged as app0:/shaders
rm -f "$OUT"
vita-pack-vpk -s build-vita/param.sfo -b build-vita/eboot.bin \
	-a shaders/vita=shaders -a fonts=fonts \
	"$OUT" 2>&1 | tail -n 5
ls -l --time-style=+%H:%M:%S "$OUT"
