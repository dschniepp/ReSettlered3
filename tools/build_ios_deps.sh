#!/usr/bin/env bash
# Cross-compile static iOS arm64 dependencies for ReSettlered III:
#   - SDL3 (Metal 2D renderer, CoreAudio, UIKit, multi-touch, Apple Pencil)
#   - libogg + libvorbis (OGG soundtrack)
#   - FreeType2 (crisp TrueType UI & menu font rendering)
#   - Minimal FFmpeg (AVI/Indeo5 cutscenes + WAV mission briefings)
#
# Output goes into build/ios-deps/{include,lib}/ (gitignored).
# Usage:
#   ./tools/build_ios_deps.sh                 # download + build everything
#   ./tools/build_ios_deps.sh --download-only # fetch source tarballs only
#   ./tools/build_ios_deps.sh --build-only    # compile from cached tarballs only

set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
DEPS_DIR="$ROOT/build/ios-deps"
SRC_DIR="$DEPS_DIR/src"
BLD_DIR="$DEPS_DIR/bld"
PREFIX="$DEPS_DIR/prefix"

SDL_VER="3.4.18"
OGG_VER="1.3.6"
VORBIS_VER="1.3.7"
FT_VER="2.13.3"
FFMPEG_VER="7.1.1"

SDL_URL="https://github.com/libsdl-org/SDL/releases/download/release-${SDL_VER}/SDL3-${SDL_VER}.tar.gz"
OGG_URL="https://downloads.xiph.org/releases/ogg/libogg-${OGG_VER}.tar.gz"
VORBIS_URL="https://downloads.xiph.org/releases/vorbis/libvorbis-${VORBIS_VER}.tar.gz"
FT_URL="https://download.savannah.gnu.org/releases/freetype/freetype-${FT_VER}.tar.gz"
FFMPEG_URL="https://ffmpeg.org/releases/ffmpeg-${FFMPEG_VER}.tar.xz"

DO_DOWNLOAD=1
DO_BUILD=1
for arg in "$@"; do
    case "$arg" in
        --download-only) DO_BUILD=0 ;;
        --build-only)    DO_DOWNLOAD=0 ;;
        *) echo "Unknown option: $arg" >&2; exit 1 ;;
    esac
done

mkdir -p "$SRC_DIR" "$BLD_DIR" "$PREFIX"

fetch() {
    local name="$1" url="$2" out="$SRC_DIR/$1"
    if [ -s "$out" ]; then
        echo "[cached] $name"
        return 0
    fi
    echo "[fetch]  $name <- $url"
    curl -fL --retry 3 --connect-timeout 20 -o "${out}.tmp" "$url"
    mv "${out}.tmp" "$out"
}

if [ "$DO_DOWNLOAD" -eq 1 ]; then
    fetch "SDL3-${SDL_VER}.tar.gz"       "$SDL_URL"
    fetch "libogg-${OGG_VER}.tar.gz"     "$OGG_URL"
    fetch "libvorbis-${VORBIS_VER}.tar.gz" "$VORBIS_URL"
    fetch "freetype-${FT_VER}.tar.gz"    "$FT_URL"
    fetch "ffmpeg-${FFMPEG_VER}.tar.xz"  "$FFMPEG_URL"
    echo "All iOS dependency source tarballs ready in $SRC_DIR"
fi

if [ "$DO_BUILD" -eq 0 ]; then
    exit 0
fi

IOS_MIN="${IOS_DEPLOYMENT_TARGET:-15.0}"
IOS_SDK="$(xcrun --sdk iphoneos --show-sdk-path)"
IOS_CC="$(xcrun --sdk iphoneos --find clang)"
IOS_CXX="$(xcrun --sdk iphoneos --find clang++)"
IOS_AR="$(xcrun --sdk iphoneos --find ar)"
IOS_RANLIB="$(xcrun --sdk iphoneos --find ranlib)"
NCPU="$(sysctl -n hw.ncpu 2>/dev/null || echo 4)"

echo "Building iOS arm64 static deps (SDK: $IOS_SDK, min iOS $IOS_MIN, jobs: $NCPU)"

extract_if_needed() {
    local tarball="$SRC_DIR/$1" dir="$SRC_DIR/$2"
    if [ ! -d "$dir" ]; then
        echo "[extract] $1"
        tar -xf "$tarball" -C "$SRC_DIR"
    fi
}

CMAKE_COMMON=(
    -G Ninja
    -DCMAKE_POLICY_VERSION_MINIMUM=3.5
    -DCMAKE_SYSTEM_NAME=iOS
    -DCMAKE_OSX_SYSROOT="$IOS_SDK"
    -DCMAKE_OSX_ARCHITECTURES=arm64
    -DCMAKE_OSX_DEPLOYMENT_TARGET="$IOS_MIN"
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_INSTALL_PREFIX="$PREFIX"
    -DCMAKE_PREFIX_PATH="$PREFIX"
)

# 1. SDL3
if [ ! -f "$PREFIX/lib/libSDL3.a" ]; then
    extract_if_needed "SDL3-${SDL_VER}.tar.gz" "SDL3-${SDL_VER}"
    echo "[build] SDL3 ${SDL_VER} (iOS arm64 static)"
    rm -rf "$BLD_DIR/sdl3"
    cmake -S "$SRC_DIR/SDL3-${SDL_VER}" -B "$BLD_DIR/sdl3" "${CMAKE_COMMON[@]}" \
        -DSDL_SHARED=OFF \
        -DSDL_STATIC=ON \
        -DSDL_TEST_LIBRARY=OFF \
        -DSDL_TESTS=OFF \
        -DSDL_EXAMPLES=OFF
    cmake --build "$BLD_DIR/sdl3" -j "$NCPU"
    cmake --install "$BLD_DIR/sdl3"
else
    echo "[skip]  libSDL3.a already built"
fi

# 2. libogg
if [ ! -f "$PREFIX/lib/libogg.a" ]; then
    extract_if_needed "libogg-${OGG_VER}.tar.gz" "libogg-${OGG_VER}"
    echo "[build] libogg ${OGG_VER} (iOS arm64 static)"
    rm -rf "$BLD_DIR/libogg"
    cmake -S "$SRC_DIR/libogg-${OGG_VER}" -B "$BLD_DIR/libogg" "${CMAKE_COMMON[@]}" \
        -DBUILD_SHARED_LIBS=OFF \
        -DINSTALL_DOCS=OFF
    cmake --build "$BLD_DIR/libogg" -j "$NCPU"
    cmake --install "$BLD_DIR/libogg"
else
    echo "[skip]  libogg.a already built"
fi

# 3. libvorbis + libvorbisfile
if [ ! -f "$PREFIX/lib/libvorbisfile.a" ]; then
    extract_if_needed "libvorbis-${VORBIS_VER}.tar.gz" "libvorbis-${VORBIS_VER}"
    echo "[build] libvorbis ${VORBIS_VER} (iOS arm64 static)"
    rm -rf "$BLD_DIR/libvorbis"
    cmake -S "$SRC_DIR/libvorbis-${VORBIS_VER}" -B "$BLD_DIR/libvorbis" "${CMAKE_COMMON[@]}" \
        -DBUILD_SHARED_LIBS=OFF \
        -DOGG_INCLUDE_DIR="$PREFIX/include" \
        -DOGG_LIBRARY="$PREFIX/lib/libogg.a"
    cmake --build "$BLD_DIR/libvorbis" -j "$NCPU"
    cmake --install "$BLD_DIR/libvorbis"
else
    echo "[skip]  libvorbisfile.a already built"
fi

# 4. FreeType2
if [ ! -f "$PREFIX/lib/libfreetype.a" ]; then
    extract_if_needed "freetype-${FT_VER}.tar.gz" "freetype-${FT_VER}"
    echo "[build] FreeType ${FT_VER} (iOS arm64 static)"
    rm -rf "$BLD_DIR/freetype"
    cmake -S "$SRC_DIR/freetype-${FT_VER}" -B "$BLD_DIR/freetype" "${CMAKE_COMMON[@]}" \
        -DBUILD_SHARED_LIBS=OFF \
        -DFT_DISABLE_ZLIB=ON \
        -DFT_DISABLE_BZIP2=ON \
        -DFT_DISABLE_PNG=ON \
        -DFT_DISABLE_HARFBUZZ=ON \
        -DFT_DISABLE_BROTLI=ON
    cmake --build "$BLD_DIR/freetype" -j "$NCPU"
    cmake --install "$BLD_DIR/freetype"
else
    echo "[skip]  libfreetype.a already built"
fi

# 5. Minimal FFmpeg (AVI/WAV + Indeo 5/4/3 + PCM/ADPCM + swscale + swresample)
if [ ! -f "$PREFIX/lib/libavformat.a" ]; then
    extract_if_needed "ffmpeg-${FFMPEG_VER}.tar.xz" "ffmpeg-${FFMPEG_VER}"
    echo "[build] FFmpeg ${FFMPEG_VER} minimal (iOS arm64 static)"
    rm -rf "$BLD_DIR/ffmpeg"
    mkdir -p "$BLD_DIR/ffmpeg"
    (
        cd "$BLD_DIR/ffmpeg"
        "$SRC_DIR/ffmpeg-${FFMPEG_VER}/configure" \
            --prefix="$PREFIX" \
            --enable-cross-compile \
            --target-os=darwin \
            --arch=arm64 \
            --cc="$IOS_CC" \
            --cxx="$IOS_CXX" \
            --ar="$IOS_AR" \
            --ranlib="$IOS_RANLIB" \
            --extra-cflags="-arch arm64 -isysroot $IOS_SDK -miphoneos-version-min=$IOS_MIN -O2" \
            --extra-ldflags="-arch arm64 -isysroot $IOS_SDK -miphoneos-version-min=$IOS_MIN" \
            --enable-static --disable-shared \
            --disable-programs --disable-doc --disable-debug \
            --disable-everything --disable-network --disable-autodetect \
            --enable-avformat --enable-avcodec --enable-swscale --enable-swresample --enable-avutil \
            --enable-protocol=file \
            --enable-demuxer=avi,wav \
            --enable-decoder=indeo5,indeo4,indeo3,pcm_s16le,pcm_u8,pcm_s16be,adpcm_ms,adpcm_ima_wav \
            --disable-asm
        make -j "$NCPU"
        make install
    )
else
    echo "[skip]  FFmpeg libs already built"
fi

echo "Done! Static iOS arm64 libraries installed in $PREFIX/lib:"
ls -lh "$PREFIX/lib/"*.a
