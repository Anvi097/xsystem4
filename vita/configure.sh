#!/bin/bash
# Configure the PS Vita build.
# Usage: vita/configure.sh [build-dir]   (default: build-vita)
#
# Needs VitaSDK (with vitaGL, SDL2 and the vdpm libraries: freetype, libpng,
# libjpeg-turbo, libwebp, zlib, bzip2, libsndfile with ogg/vorbis/opus/flac,
# mpg123 and lame) and libffi built for arm-vita-eabi and installed in the SDK.
set -e -o pipefail
REPO="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$(mkdir -p "${1:-$REPO/build-vita}" && cd "${1:-$REPO/build-vita}" && pwd)"
: "${VITASDK:=/usr/local/vitasdk}"
export VITASDK PATH="$VITASDK/bin:$PATH"
COMPAT="$REPO/vita/compat"

# small libc stubs the engine links against
arm-vita-eabi-gcc -O2 -c "$COMPAT/vita_stubs.c" -o "$BUILD/vita_stubs.o"

# vitaGL stands in for GLES2
mkdir -p "$BUILD/pkgconfig"
cat > "$BUILD/pkgconfig/glesv2.pc" <<EOF
prefix=$VITASDK/arm-vita-eabi
libdir=\${prefix}/lib
includedir=\${prefix}/include

Name: glesv2
Description: vitaGL stand-in
Version: 3.0.0
Cflags: -I\${includedir}
Libs: -L\${libdir} -lvitaGL
EOF

cat > "$BUILD/cross.ini" <<EOF
[binaries]
c = 'arm-vita-eabi-gcc'
ar = 'arm-vita-eabi-ar'
strip = 'arm-vita-eabi-strip'
pkg-config = 'pkg-config'

[host_machine]
system = 'vita'
cpu_family = 'arm'
cpu = 'armv7'
endian = 'little'

[properties]
needs_exe_wrapper = true
pkg_config_libdir = ['$VITASDK/arm-vita-eabi/lib/pkgconfig', '$BUILD/pkgconfig']

[built-in options]
c_args = ['-O2', '-I$COMPAT/include', '-include', '$COMPAT/include/vita_compat.h']
c_link_args = ['-Wl,-q', '-Wl,--allow-multiple-definition',
	'-Wl,--wrap=malloc,--wrap=calloc,--wrap=realloc,--wrap=free',
	'$BUILD/vita_stubs.o',
	'-lsndfile', '-lvorbisenc', '-lvorbisfile', '-lvorbis', '-lopusfile', '-lopus', '-logg',
	'-lFLAC', '-lmpg123', '-lmp3lame', '-lwebp', '-lsharpyuv', '-lstdc++', '-lpthread']
EOF

meson setup "$BUILD" --cross-file "$BUILD/cross.ini" \
	-Dopengles=enabled -Ddebugger=disabled -Ddefault_library=static \
	-Db_staticpic=false -Db_pie=false
echo "Configured. Build with: vita/build.sh"
