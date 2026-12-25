#!/usr/bin/env bash
# Builds the movie decoding library (FFmpeg, LGPL, with dav1d inside it for AV1) for Android (arm64):
# the same versions and the same components as tools/build/build_ffmpeg.sh builds for a computer, with
# the compiler of the NDK. The result goes to third_party/_cache/ffmpeg-<version>-<set>-android-aarch64/,
# where cmake/FFmpeg.cmake finds it. Run it once, before android/build.sh. A build folder that was
# configured without the library has to be configured again: cmake build/android-arm64.
#
#   android/build_ffmpeg.sh [--sdk DIR] [--ndk-version V] [--jobs N]
#
# Needs: git, make, meson, ninja, pkg-config, a C compiler of this machine, and the NDK.
# ZOHAR_DEP_CACHE in the environment names another download cache than third_party/_cache.
set -euo pipefail

root="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
ndk_version='27.2.12479018'
jobs="$(getconf _NPROCESSORS_ONLN 2>/dev/null || echo 4)"
api=29
while [ $# -gt 0 ]; do
    case "$1" in
        --sdk) sdk="$2"; shift 2 ;;
        --ndk-version) ndk_version="$2"; shift 2 ;;
        --jobs) jobs="$2"; shift 2 ;;
        -h|--help) sed -n '2,12p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done
PATH="$HOME/.local/bin:$PATH"

# The versions and the name of the component set: those of the build for a computer.
common="$root/tools/build/build_ffmpeg.sh"
value() { sed -n "s/^$1=\([A-Za-z0-9._-]*\).*/\1/p" "$common" | head -n 1; }
ffmpeg_tag="$(value FFMPEG_TAG)"; ffmpeg_commit="$(value FFMPEG_COMMIT)"
dav1d_tag="$(value DAV1D_TAG)"; dav1d_commit="$(value DAV1D_COMMIT)"
components="$(value FFMPEG_COMPONENTS)"
# Its components too, so that both builds read the same movies: the --enable lines of its configure call.
mapfile -t parts < <(tr -d '\r' < "$common" |
    grep -oE -- '--enable-(protocol|demuxer|decoder|parser|muxer|encoder)=[A-Za-z0-9_,]+')
[ "${#parts[@]}" -ge 6 ] || { echo "The components could not be read from $common" >&2; exit 1; }

case "$(uname -s)" in Darwin) host=darwin-x86_64 ;; *) host=linux-x86_64 ;; esac
tools="$sdk/ndk/$ndk_version/toolchains/llvm/prebuilt/$host/bin"
cc="$tools/aarch64-linux-android$api-clang"
[ -x "$cc" ] || { echo "The NDK $ndk_version is not in $sdk/ndk" >&2; exit 1; }
for tool in git make meson ninja pkg-config; do
    command -v "$tool" >/dev/null || { echo "$tool is not installed" >&2; exit 1; }
done

cache="${ZOHAR_DEP_CACHE:-$root/third_party/_cache}"
prefix="$cache/ffmpeg-$ffmpeg_tag-$components-android-aarch64"
work="$cache/ffmpeg-build-android-aarch64"
[ ! -f "$prefix/.complete" ] || { echo "already built: $prefix"; exit 0; }
rm -rf "$prefix" "$work/deps" "$work/stage" "$work/dav1d/build"
mkdir -p "$work"

fetch() { # url tag commit directory
    [ -d "$4/.git" ] || git clone --quiet --depth 1 --branch "$2" "$1" "$4"
    local actual
    actual="$(git -C "$4" rev-parse HEAD)"
    [ "$actual" = "$3" ] || { echo "error: $1 at $2 is $actual, expected $3" >&2; exit 1; }
}

echo "== dav1d $dav1d_tag"
fetch https://code.videolan.org/videolan/dav1d.git "$dav1d_tag" "$dav1d_commit" "$work/dav1d"
cat > "$work/android.ini" <<INI
[binaries]
c = '$cc'
ar = '$tools/llvm-ar'
strip = '$tools/llvm-strip'
[host_machine]
system = 'android'
cpu_family = 'aarch64'
cpu = 'aarch64'
endian = 'little'
INI
meson setup "$work/dav1d/build" "$work/dav1d" --cross-file "$work/android.ini" --buildtype release \
    --default-library static --prefix "$work/deps" --libdir lib -Denable_tools=false -Denable_tests=false \
    -Db_staticpic=true > "$work/dav1d.log"
ninja -C "$work/dav1d/build" -j "$jobs" install >> "$work/dav1d.log"

echo "== FFmpeg $ffmpeg_tag"
fetch https://github.com/FFmpeg/FFmpeg.git "$ffmpeg_tag" "$ffmpeg_commit" "$work/ffmpeg"
cd "$work/ffmpeg"
# The libraries keep the configure line as a string: it names the compiler by its file name only, found
# through PATH, so that no folder of this machine is in it. Pages of 16 KB, which newer phones have.
PATH="$tools:$PATH" PKG_CONFIG_LIBDIR="$work/deps/lib/pkgconfig" ./configure \
    --prefix=/ffmpeg \
    --enable-cross-compile --target-os=android --arch=aarch64 \
    --cc="aarch64-linux-android$api-clang" --cxx="aarch64-linux-android$api-clang++" \
    --ar=llvm-ar --nm=llvm-nm --ranlib=llvm-ranlib --strip=llvm-strip \
    --pkg-config=pkg-config --pkg-config-flags=--static \
    --extra-ldflags=-Wl,-z,max-page-size=16384 \
    --enable-shared --disable-static \
    --disable-everything --disable-programs --disable-doc \
    --disable-network --disable-autodetect \
    --disable-avdevice --disable-avfilter --disable-swscale --disable-debug \
    --enable-libdav1d "${parts[@]}" > "$work/configure.log"
PATH="$tools:$PATH" make -j "$jobs" > "$work/make.log" 2>&1
PATH="$tools:$PATH" make install DESTDIR="$work/stage" > /dev/null
mkdir -p "$prefix"
mv "$work/stage/ffmpeg/"* "$prefix/"
mkdir -p "$prefix/licenses"
cp COPYING.LGPLv2.1 "$prefix/licenses/FFmpeg-COPYING.LGPLv2.1"
cp "$work/dav1d/COPYING" "$prefix/licenses/dav1d-COPYING"
grep -E "^(License|libavutil|libavcodec|libavformat|libswresample)" "$work/configure.log" > "$prefix/build-summary.txt" || true
touch "$prefix/.complete"
rm -rf "$work"
echo "done: $prefix"
