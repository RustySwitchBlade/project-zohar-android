# Pinned third-party dependencies. See third_party/README.md.
include(FetchContent)
set(FETCHCONTENT_QUIET ON)
set(ZOHAR_DEP_CACHE "${CMAKE_SOURCE_DIR}/third_party/_cache" CACHE PATH "Download cache")

# ---- SDL 3 ---------------------------------------------------------------
if(ZOHAR_SYSTEM_SDL)
    find_package(SDL3 3.4 CONFIG QUIET)
endif()
if(NOT SDL3_FOUND)
    message(STATUS "zohar: building SDL 3 from the pinned source")
    if(ANDROID)
        # The activity of SDL's Java part loads libSDL3.so by name before the program's own library, and
        # its video driver for Android is written against EGL (the window itself gets no EGL surface:
        # zp_init asks for an external context).
        set(SDL_SHARED ON CACHE BOOL "" FORCE)
        set(SDL_STATIC OFF CACHE BOOL "" FORCE)
    else()
        set(SDL_SHARED OFF CACHE BOOL "" FORCE)
        set(SDL_STATIC ON CACHE BOOL "" FORCE)
        # The program draws through wgpu-native only: SDL makes the window and takes its input, with no
        # OpenGL or OpenGL ES context of its own.
        set(SDL_OPENGL OFF CACHE BOOL "" FORCE)
        set(SDL_OPENGLES OFF CACHE BOOL "" FORCE)
    endif()
    set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
    # The direct display output of SDL (no desktop) draws through OpenGL ES only; the program needs a desktop's window.
    set(SDL_KMSDRM OFF CACHE BOOL "" FORCE)
    FetchContent_Declare(SDL3
        GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
        GIT_TAG d9d5536704d585616d4db3c8ba3c4ff6fc2757e1 # release-3.4.8
        GIT_SHALLOW FALSE)
    FetchContent_MakeAvailable(SDL3)
endif()

# ---- wgpu-native (prebuilt, fetched by hash) ------------------------------
set(ZOHAR_WGPU_VERSION "v29.0.1.1")
if(ANDROID AND CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    set(_wgpu_asset "wgpu-android-aarch64-release")
    set(_wgpu_hash "721741f1b05a20c1738166bedf7a5efb2ba4b382da689526d3fc33de22bdd573")
elseif(ANDROID AND CMAKE_ANDROID_ARCH_ABI STREQUAL "x86_64")
    set(_wgpu_asset "wgpu-android-x86_64-release")
    set(_wgpu_hash "ef16fc0644bf0e308a39ac4516742da8e22d8c201d3a542cc5baf533d272c491")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    set(_wgpu_asset "wgpu-linux-x86_64-release")
    set(_wgpu_hash "95a4d90c071005a98d03eab348beaa6b07e16eb00d1dcdb9f8348f75eb97ec5a")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND CMAKE_SYSTEM_PROCESSOR MATCHES "aarch64|arm64")
    set(_wgpu_asset "wgpu-linux-aarch64-release")
    set(_wgpu_hash "015fcdf1dbae82e614a783cc38017e5399ae0927a889fe9b69c9b664bc61b47a")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    set(_wgpu_asset "wgpu-windows-x86_64-msvc-release")
    set(_wgpu_hash "7e67d7445c42aeb85e30f88930fd8d7d83ee769e3390aeb1ada75ebf3cf78132")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Windows" AND CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64")
    set(_wgpu_asset "wgpu-windows-aarch64-msvc-release")
    set(_wgpu_hash "4a876421a8c1e5fe72f849b3722214280fe485cb1c56f77f8b0c82414be5b29f")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_SYSTEM_PROCESSOR MATCHES "arm64|aarch64")
    set(_wgpu_asset "wgpu-macos-aarch64-release")
    set(_wgpu_hash "a5797a37b1adf720bcd5dcffb291edbbd5b7b14be0a3874c28e6393a655a7a3e")
elseif(CMAKE_SYSTEM_NAME STREQUAL "Darwin" AND CMAKE_SYSTEM_PROCESSOR MATCHES "x86_64|AMD64")
    set(_wgpu_asset "wgpu-macos-x86_64-release")
    set(_wgpu_hash "8e2f7378548ddd0e2cf21e7d864dda46e953f0af724855a33778b85ead206d41")
else()
    message(FATAL_ERROR "zohar: no pinned wgpu-native binary for ${CMAKE_SYSTEM_NAME}/${CMAKE_SYSTEM_PROCESSOR}")
endif()
set(_wgpu_zip "${ZOHAR_DEP_CACHE}/${_wgpu_asset}-${ZOHAR_WGPU_VERSION}.zip")
set(_wgpu_dir "${ZOHAR_DEP_CACHE}/${_wgpu_asset}-${ZOHAR_WGPU_VERSION}")
# A folder with include/webgpu and lib of a wgpu-native built elsewhere replaces the pinned
# binary, for trying a version that has no release yet.
set(ZOHAR_WGPU_ROOT "" CACHE PATH "Folder of a wgpu-native build to use instead of the pinned binary")
if(ZOHAR_WGPU_ROOT)
    if(NOT EXISTS "${ZOHAR_WGPU_ROOT}/include/webgpu/webgpu.h")
        message(FATAL_ERROR "zohar: ZOHAR_WGPU_ROOT has no include/webgpu/webgpu.h: ${ZOHAR_WGPU_ROOT}")
    endif()
    set(_wgpu_dir "${ZOHAR_WGPU_ROOT}")
endif()
if(NOT EXISTS "${_wgpu_dir}/include/webgpu/webgpu.h")
    file(DOWNLOAD
        "https://github.com/gfx-rs/wgpu-native/releases/download/${ZOHAR_WGPU_VERSION}/${_wgpu_asset}.zip"
        "${_wgpu_zip}" EXPECTED_HASH SHA256=${_wgpu_hash} SHOW_PROGRESS)
    file(ARCHIVE_EXTRACT INPUT "${_wgpu_zip}" DESTINATION "${_wgpu_dir}")
endif()
add_library(zohar_wgpu STATIC IMPORTED GLOBAL)
# Memory hints for the device (small allocator blocks) exist from the version after 29.0.1.1 on.
file(STRINGS "${_wgpu_dir}/include/webgpu/wgpu.h" _wgpu_memory_hints REGEX "WGPUMemoryHints_MemoryUsage")
if(_wgpu_memory_hints)
    target_compile_definitions(zohar_wgpu INTERFACE ZOHAR_WGPU_HAS_MEMORY_HINTS)
endif()
if(WIN32)
    # opengl32 is only what the prebuilt library itself links against (it carries code for backends the
    # program never asks for, see zr_gpu_create).
    set_target_properties(zohar_wgpu PROPERTIES IMPORTED_LOCATION "${_wgpu_dir}/lib/wgpu_native.lib")
    target_link_libraries(zohar_wgpu INTERFACE ws2_32 userenv bcrypt ntdll d3dcompiler opengl32 propsys runtimeobject oleaut32 ole32)
else()
    set_target_properties(zohar_wgpu PROPERTIES IMPORTED_LOCATION "${_wgpu_dir}/lib/libwgpu_native.a")
    if(APPLE)
        target_link_libraries(zohar_wgpu INTERFACE "-framework Metal" "-framework QuartzCore" "-framework Foundation" "-framework CoreFoundation")
    elseif(ANDROID)
        # The window of Android (ANativeWindow) and the system log, which the library's runtime writes to.
        # Android has its threads in the C library.
        target_link_libraries(zohar_wgpu INTERFACE m dl log android)
    else()
        target_link_libraries(zohar_wgpu INTERFACE m dl pthread)
    endif()
endif()
target_include_directories(zohar_wgpu INTERFACE "${_wgpu_dir}/include")

# ---- DirectX Shader Compiler (Windows only, prebuilt, fetched by hash) -----
# wgpu-native compiles the shaders for Direct3D 12 with the dxcompiler.dll of this release, which
# the program finds beside itself (zr_gpu_create). Windows itself has only the older FXC, which
# cannot build the scene renderer's shaders.
if(WIN32)
    set(ZOHAR_DXC_VERSION "v1.9.2609")
    set(_dxc_asset "dxc_2026_09_29")
    set(_dxc_hash "ad31b1fc8443175d204f77a611fdb3ef2ec42759bdc2f1167368de24a4a7e7f1")
    set(_dxc_zip "${ZOHAR_DEP_CACHE}/${_dxc_asset}.zip")
    set(_dxc_dir "${ZOHAR_DEP_CACHE}/${_dxc_asset}")
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "ARM64|aarch64")
        set(_dxc_arch arm64)
    else()
        set(_dxc_arch x64)
    endif()
    if(NOT EXISTS "${_dxc_dir}/bin/${_dxc_arch}/dxcompiler.dll")
        file(DOWNLOAD
            "https://github.com/microsoft/DirectXShaderCompiler/releases/download/${ZOHAR_DXC_VERSION}/${_dxc_asset}.zip"
            "${_dxc_zip}" EXPECTED_HASH SHA256=${_dxc_hash} SHOW_PROGRESS)
        file(ARCHIVE_EXTRACT INPUT "${_dxc_zip}" DESTINATION "${_dxc_dir}")
    endif()
    set(ZOHAR_DXC_DLL "${_dxc_dir}/bin/${_dxc_arch}/dxcompiler.dll" CACHE INTERNAL "")
    set(ZOHAR_DXC_INCLUDE_DIR "${_dxc_dir}/inc" CACHE INTERNAL "")
endif()

# ---- zstd -----------------------------------------------------------------
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zstd
    GIT_REPOSITORY https://github.com/facebook/zstd.git
    GIT_TAG ac66b19e6bd6b83238bf008eecc1298105298532 # v1.5.7
    SOURCE_SUBDIR build/cmake)
FetchContent_MakeAvailable(zstd)
add_library(zohar_zstd INTERFACE)
target_link_libraries(zohar_zstd INTERFACE libzstd_static)
target_include_directories(zohar_zstd INTERFACE "${zstd_SOURCE_DIR}/lib")

# ---- tomlc17 --------------------------------------------------------------
FetchContent_Declare(tomlc17
    GIT_REPOSITORY https://github.com/cktan/tomlc17.git
    GIT_TAG 8d3766ddafa6515417f4885ae6878ef69fac401e # R261003
    SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(tomlc17)
add_library(zohar_toml STATIC "${tomlc17_SOURCE_DIR}/src/tomlc17.c")
target_include_directories(zohar_toml PUBLIC "${tomlc17_SOURCE_DIR}/src")

# ---- Dear ImGui -----------------------------------------------------------
FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG f1cc2ae15e53a861a874c3034aae6798fde194ab # v1.92.9b
    SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(imgui)
add_library(zohar_imgui STATIC
    "${imgui_SOURCE_DIR}/imgui.cpp"
    "${imgui_SOURCE_DIR}/imgui_draw.cpp"
    "${imgui_SOURCE_DIR}/imgui_tables.cpp"
    "${imgui_SOURCE_DIR}/imgui_widgets.cpp"
    "${imgui_SOURCE_DIR}/imgui_demo.cpp"
    "${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp")
# The stock WebGPU backend of ImGui follows a different revision of webgpu.h
# than the pinned wgpu-native. The overlay draws through zr_gpu_ instead.
target_include_directories(zohar_imgui SYSTEM PUBLIC "${imgui_SOURCE_DIR}" "${imgui_SOURCE_DIR}/backends")
target_link_libraries(zohar_imgui PUBLIC SDL3::SDL3)

# ---- xxHash ---------------------------------------------------------------
FetchContent_Declare(xxhash
    GIT_REPOSITORY https://github.com/Cyan4973/xxHash.git
    GIT_TAG e626a72bc2321cd320e953a0ccf1584cad60f363 # v0.8.3
    SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(xxhash)
add_library(zohar_xxhash STATIC "${xxhash_SOURCE_DIR}/xxhash.c")
target_include_directories(zohar_xxhash PUBLIC "${xxhash_SOURCE_DIR}")

# ---- LZ4 ------------------------------------------------------------------
FetchContent_Declare(lz4
    GIT_REPOSITORY https://github.com/lz4/lz4.git
    GIT_TAG ebb370ca83af193212df4dcbadcc5d87bc0de2f0 # v1.10.0
    SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(lz4)
add_library(zohar_lz4 STATIC "${lz4_SOURCE_DIR}/lib/lz4.c")
target_include_directories(zohar_lz4 PUBLIC "${lz4_SOURCE_DIR}/lib")

# ---- libchdr (with its bundled miniz and LZMA decoder) --------------------
# Built from its sources here so it shares the project's zstd.
FetchContent_Declare(libchdr
    GIT_REPOSITORY https://github.com/rtissera/libchdr.git
    GIT_TAG 93d8c239ff0d4e8d7722985992649fce12d2463b # v0.3.0
    SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(libchdr)
set(WITH_LZMA_ASM OFF CACHE BOOL "" FORCE)
# The LZMA decoder's inner loop in arm64 assembly, by the same author, is a third faster on a phone: a disc image in a
# 7z file goes through it whole. (The option above knows no Android.)
set(_lzma_arm64 OFF)
if(ANDROID AND CMAKE_SYSTEM_PROCESSOR STREQUAL "aarch64")
    set(_lzma_arm64 ON)
    enable_language(ASM)
endif()
set(MINIZ_DEFLATE_APIS ON CACHE BOOL "" FORCE)
add_subdirectory("${libchdr_SOURCE_DIR}/deps/lzma-25.01" "${CMAKE_BINARY_DIR}/_deps/chdr-lzma" EXCLUDE_FROM_ALL)
target_include_directories(chdr-lzma SYSTEM PUBLIC "${libchdr_SOURCE_DIR}/deps/lzma-25.01/include") # also read by zd_packed.cpp
if(_lzma_arm64)
    target_sources(chdr-lzma PRIVATE "${libchdr_SOURCE_DIR}/deps/lzma-25.01/Asm/arm64/LzmaDecOpt.S")
    target_compile_definitions(chdr-lzma PRIVATE Z7_LZMA_DEC_OPT)
endif()
add_subdirectory("${libchdr_SOURCE_DIR}/deps/miniz-3.1.1" "${CMAKE_BINARY_DIR}/_deps/chdr-miniz" EXCLUDE_FROM_ALL)
target_include_directories(miniz SYSTEM PUBLIC "${libchdr_SOURCE_DIR}/deps/miniz-3.1.1")
file(GLOB _chdr_sources "${libchdr_SOURCE_DIR}/src/*.c")
add_library(zohar_chdr STATIC ${_chdr_sources})
target_include_directories(zohar_chdr PUBLIC "${libchdr_SOURCE_DIR}/include")
target_compile_definitions(zohar_chdr PRIVATE CHDR_SYSTEM_ZSTD WANT_RAW_DATA_SECTOR=1 WANT_SUBCODE=1 VERIFY_BLOCK_CRC=1)
target_link_libraries(zohar_chdr PRIVATE chdr-lzma zohar_zstd PUBLIC miniz)

# ---- SMAA (the lookup textures of its reference) ---------------------------
# The area and search textures of SMAA 1x, data the reference generates (Textures/AreaTex.h and
# Textures/SearchTex.h), read by the anti-aliasing of the render services. The shaders are a port in
# base/render/gpu/shaders/picture.wgsl.
FetchContent_Declare(smaa
    GIT_REPOSITORY https://github.com/iryoku/smaa.git
    GIT_TAG 71c806a838bdd7d517df19192a20f0c61b3ca29d
    SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(smaa)
add_library(zohar_smaa INTERFACE)
target_include_directories(zohar_smaa SYSTEM INTERFACE "${smaa_SOURCE_DIR}/Textures")

# ---- stb (image reading and writing for tools) ----------------------------
FetchContent_Declare(stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG 4e9b368bfc071e97206ea5c6adba68dd0cbf8897
    SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(stb)
add_library(zohar_stb INTERFACE)
target_include_directories(zohar_stb SYSTEM INTERFACE "${stb_SOURCE_DIR}")

# ---- rcheevos -------------------------------------------------------------
# RetroAchievements' library, built into the achievements module (app/achievements) only: the one
# part of the program that talks to the network, loaded while the player has achievements on. The
# disc hashing (all but its MD5, which the runtime uses), the libretro helpers and RAIntegration are
# left out.
FetchContent_Declare(rcheevos
    GIT_REPOSITORY https://github.com/RetroAchievements/rcheevos.git
    GIT_TAG 1433173220a7eaede6a9ed7a18e94117be1821e0 # v12.5.0
    SOURCE_SUBDIR _none_)
FetchContent_MakeAvailable(rcheevos)
set(ZOHAR_RCHEEVOS_SOURCES
    "${rcheevos_SOURCE_DIR}/src/rc_client.c"
    "${rcheevos_SOURCE_DIR}/src/rc_client_external.c"
    "${rcheevos_SOURCE_DIR}/src/rc_compat.c"
    "${rcheevos_SOURCE_DIR}/src/rc_util.c"
    "${rcheevos_SOURCE_DIR}/src/rc_version.c"
    "${rcheevos_SOURCE_DIR}/src/rapi/rc_api_common.c"
    "${rcheevos_SOURCE_DIR}/src/rapi/rc_api_info.c"
    "${rcheevos_SOURCE_DIR}/src/rapi/rc_api_runtime.c"
    "${rcheevos_SOURCE_DIR}/src/rapi/rc_api_user.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/alloc.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/condition.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/condset.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/consoleinfo.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/format.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/lboard.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/memref.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/operand.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/rc_validate.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/richpresence.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/runtime.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/runtime_progress.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/trigger.c"
    "${rcheevos_SOURCE_DIR}/src/rcheevos/value.c"
    "${rcheevos_SOURCE_DIR}/src/rhash/md5.c")
set(ZOHAR_RCHEEVOS_INCLUDE "${rcheevos_SOURCE_DIR}/include")


# ---- FreeType (the font engine of RmlUi) ------------------------------------
# Under the FreeType License (its FTL choice of FTL or GPL-2.0). Only the font formats the menus
# load: no compressed fonts, no PNG glyphs, no shaping library.
set(FT_DISABLE_ZLIB ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BZIP2 ON CACHE BOOL "" FORCE)
set(FT_DISABLE_PNG ON CACHE BOOL "" FORCE)
set(FT_DISABLE_HARFBUZZ ON CACHE BOOL "" FORCE)
set(FT_DISABLE_BROTLI ON CACHE BOOL "" FORCE)
FetchContent_Declare(freetype
    GIT_REPOSITORY https://github.com/freetype/freetype.git
    GIT_TAG 0a0221a1347e2f1e07c395263540026e9a0aa7c7 # VER-2-14-3
    SYSTEM
    EXCLUDE_FROM_ALL
    OVERRIDE_FIND_PACKAGE)
FetchContent_MakeAvailable(freetype)
if(NOT TARGET Freetype::Freetype)
    add_library(Freetype::Freetype ALIAS freetype)
endif()

# ---- RmlUi (the player's menus, zui.h) ----------------------------------------
# A static library with its FreeType font engine. RmlUi's own render backends are not used: the
# menus record their drawing (base/infra/ui) and base/render/gpu draws it.
set(RMLUI_FONT_ENGINE "freetype" CACHE STRING "" FORCE)
set(RMLUI_SAMPLES OFF CACHE BOOL "" FORCE)
set(RMLUI_LUA_BINDINGS OFF CACHE BOOL "" FORCE)
set(RMLUI_PRECOMPILED_HEADERS OFF CACHE BOOL "" FORCE)
set(RMLUI_INSTALL_LICENSES_AND_BUILD_INFO OFF CACHE BOOL "" FORCE)
set(_zohar_shared_libs ${BUILD_SHARED_LIBS})
set(BUILD_SHARED_LIBS OFF)
FetchContent_Declare(rmlui
    GIT_REPOSITORY https://github.com/mikke89/RmlUi.git
    GIT_TAG ba95ffe8bfb6370efb2cdcca927eaad4710c5413 # 6.3
    SYSTEM
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(rmlui)
set(BUILD_SHARED_LIBS ${_zohar_shared_libs})
add_library(zohar_rmlui INTERFACE)
target_link_libraries(zohar_rmlui INTERFACE RmlUi::RmlUi)
