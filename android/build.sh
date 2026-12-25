#!/usr/bin/env bash
# Builds Project Zohar for Android (arm64) on Linux or macOS: the native libraries with CMake and the
# NDK, then the package with Gradle. The same four steps as build.ps1, which is the one for Windows.
#
#   android/build.sh [--program-dir DIR] [--sdk DIR] [--ndk-version V] [--build-type T]
#                    [--skip-native] [--skip-package] [--install] [--jobs N]
#
# --program-dir  The folder of a build or a release of the program for a desktop computer. Its project
#                data packs (x1.project.zpk and the others) go into the package: a build for Android
#                cannot run the tool that writes them. Default: the release unpacked below out/pc-release.
# --install      Installs the package on the connected device afterwards (adb install -r).
#
# Needs CMake 3.25+, Ninja, a JDK 17 or 21, and the Android SDK with the NDK, a platform and build tools.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(dirname "$here")"
sdk="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$HOME/Android/Sdk}}"
ndk_version='27.2.12479018'
build_type='RelWithDebInfo'
program_dir=''
skip_native=0; skip_package=0; install=0; jobs=''

while [ $# -gt 0 ]; do
    case "$1" in
        --program-dir) program_dir="$2"; shift 2 ;;
        --sdk) sdk="$2"; shift 2 ;;
        --ndk-version) ndk_version="$2"; shift 2 ;;
        --build-type) build_type="$2"; shift 2 ;;
        --jobs) jobs="$2"; shift 2 ;;
        --skip-native) skip_native=1; shift ;;
        --skip-package) skip_package=1; shift ;;
        --install) install=1; shift ;;
        -h|--help) sed -n '2,13p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *) echo "Unknown option: $1" >&2; exit 2 ;;
    esac
done

# Tools a user installed for themself, such as Ninja.
PATH="$HOME/.local/bin:$PATH"
# The build plugin runs on Java 17 or 21, not on a newer default of the system.
if [ -z "${JAVA_HOME:-}" ]; then
    # A full JDK: one with the compiler, not only the runtime.
    for jdk in /usr/lib/jvm/*-17-* /usr/lib/jvm/*-21-* "$HOME"/.gradle/jdks/*-17-* "$HOME"/.gradle/jdks/*-21-*; do
        if [ -x "$jdk/bin/javac" ]; then export JAVA_HOME="$jdk"; break; fi
    done
fi

build="$root/build/android-arm64"
ndk="$sdk/ndk/$ndk_version"
app="$here/app/src/main"

if [ ! -f "$ndk/build/cmake/android.toolchain.cmake" ]; then
    echo "The NDK $ndk_version is not in $sdk/ndk. Install it with: sdkmanager --install 'ndk;$ndk_version'" >&2
    exit 1
fi
for tool in cmake ninja; do
    command -v "$tool" >/dev/null || { echo "$tool is not installed" >&2; exit 1; }
done

# ---- 1. The native libraries -------------------------------------------------------------------
if [ "$skip_native" = 0 ]; then
    cache=()
    [ -z "${ZOHAR_DEP_CACHE:-}" ] || cache=("-DZOHAR_DEP_CACHE=$ZOHAR_DEP_CACHE")
    if [ ! -f "$build/build.ninja" ]; then
        cmake -S "$root" -B "$build" -G Ninja \
            "-DCMAKE_TOOLCHAIN_FILE=$ndk/build/cmake/android.toolchain.cmake" \
            -DANDROID_ABI=arm64-v8a -DANDROID_PLATFORM=android-29 -DANDROID_SUPPORT_FLEXIBLE_PAGE_SIZES=ON \
            "-DCMAKE_BUILD_TYPE=$build_type" -DZOHAR_BUILD_TESTS=OFF -DZOHAR_SYSTEM_SDL=OFF ${cache[@]+"${cache[@]}"}
    elif ! grep -q '^_ffmpeg_avformat:FILEPATH=.*\.so' "$build/CMakeCache.txt"; then
        # The movie decoding library may have been built since then: only a new configuration finds it.
        cmake "$build" ${cache[@]+"${cache[@]}"}
    fi
    cmake --build "$build" --target zohar zohar_achievements ${jobs:+-j "$jobs"}
fi

# ---- 2. The libraries of the package -------------------------------------------------------------
libs="$app/jniLibs/arm64-v8a"
mkdir -p "$libs"
main="$build/app/libmain.so"
sdl="$(find "$build/_deps/sdl3-build" -name libSDL3.so 2>/dev/null | head -n 1)"
[ -f "$main" ] || { echo "The native build left no $main" >&2; exit 1; }
[ -n "$sdl" ] || { echo "The native build left no libSDL3.so below $build/_deps/sdl3-build" >&2; exit 1; }
rm -f "$libs"/*.so
cp -f "$main" "$sdl" "$libs/"
cp -f "$build/app/libzohar-achievements.so" "$libs/"
# The movie decoding library (android/build_ffmpeg.sh), when the program was built with it.
movies="$(sed -n 's/^_ffmpeg_avformat:FILEPATH=//p' "$build/CMakeCache.txt")"
if [ -f "$movies" ]; then
    cp -f "$(dirname "$movies")"/lib{avformat,avcodec,swresample,avutil}.so "$libs/"
else
    echo 'Warning: the program was built without the movie decoding library: it skips the movies.' >&2
    echo 'Run android/build_ffmpeg.sh once, and build again.' >&2
fi

# ---- 3. The program's own files ------------------------------------------------------------------
assets="$app/assets/zohar"
rm -rf "$assets"
mkdir -p "$assets"
cp -r "$root/app/lang" "$assets/lang"
cp -r "$root/app/ui" "$assets/ui"
if [ -z "$program_dir" ]; then
    program_dir="$(find "$root/out/pc-release" -maxdepth 3 -name 'x1.project.zpk' -printf '%h\n' 2>/dev/null | head -n 1)"
fi
packs=0
if [ -n "$program_dir" ]; then
    for pack in "$program_dir"/*.project.zpk; do
        [ -f "$pack" ] || continue
        cp -f "$pack" "$assets/"
        packs=$((packs + 1))
    done
fi
if [ "$packs" = 0 ]; then
    echo 'Warning: no project data packs (*.project.zpk) go into the package: give --program-dir with the' >&2
    echo 'folder of the program for a desktop computer. The launcher opens without them; a game session' >&2
    echo 'reports that its pack is missing.' >&2
fi
# The list: a first line that changes when any file does, then one file per line. The program on the
# device writes the files out again when the list differs from the one it wrote them by.
names="$(cd "$assets" && find . -type f ! -name manifest.txt | sed 's|^\./||' | LC_ALL=C sort)"
all="$(cd "$assets" && printf '%s\n' "$names" | while IFS= read -r name; do
        printf '%s %s\n' "$name" "$(sha256sum "$name" | cut -c1-64)"
    done | sha256sum | cut -c1-16 | tr 'a-f' 'A-F')"
printf 'zohar-android %s\n%s\n' "$all" "$names" > "$assets/manifest.txt"
echo "Staged $(printf '%s\n' "$names" | wc -l) program files ($packs project packs), list $all"

[ "$skip_package" = 0 ] || exit 0

# ---- 4. The package ------------------------------------------------------------------------------
printf 'sdk.dir=%s\n' "$sdk" > "$here/local.properties"
(cd "$here" && bash ./gradlew --console=plain assembleDebug)
apk="$here/app/build/outputs/apk/debug/app-debug.apk"
echo "Package: $apk ($(du -h "$apk" | cut -f1))"

if [ "$install" = 1 ]; then
    adb install -r "$apk"
fi
