cmake_minimum_required(VERSION 3.25)
project(zohar VERSION 0.4.3 LANGUAGES C CXX)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
# The programs are linked position independent as well, so that on Linux too the program's data and
# the allocator's memory lie above the first 4 GiB, as on Windows and macOS. A pointer that a 32-bit
# store cuts in half then fails on every system alike, not only on those.
include(CheckPIESupported)
check_pie_supported()

option(ZOHAR_SYSTEM_SDL "Use the system SDL 3 package when it is found" ON)
option(ZOHAR_BUILD_TESTS "Build the tests that need no game data" ON)
option(ZOHAR_SANITIZE "Build with the address and undefined behavior sanitizers" OFF)

if(NOT CMAKE_C_COMPILER_ID MATCHES "Clang")
    message(WARNING "The game code is built with Clang only. With ${CMAKE_C_COMPILER_ID} this build has the base, "
                    "the converter, the tools and their tests, but not the game libraries and not the program.")
endif()

# Warnings for new code. Ported game code sets its own relaxed set.
add_library(zohar_warnings INTERFACE)
if(NOT MSVC)
    target_compile_options(zohar_warnings INTERFACE -Wall -Wextra -Werror -Wno-unused-parameter)
endif()

# Code whose results the game state depends on rounds every multiply and every add on its own,
# as the original's float unit did: no fused multiply-add. Compilers fuse by default on ARM64
# (and with FMA enabled on x86-64), which would give results that differ from the original and
# between the platforms. MSVC itself does not fuse under /fp:precise, its default, unless
# /fp:contract is given. Linked by the game libraries, the port's code and the base's runtime,
# script and vertex stage sources.
add_library(zohar_fp_strict INTERFACE)
if(MSVC AND CMAKE_C_COMPILER_ID MATCHES "Clang")
    target_compile_options(zohar_fp_strict INTERFACE /clang:-ffp-contract=off)
elseif(MSVC)
    target_compile_options(zohar_fp_strict INTERFACE /fp:precise)
else()
    target_compile_options(zohar_fp_strict INTERFACE -ffp-contract=off)
endif()

# A float converted to an int saturates on the console. The language leaves a value outside the
# type undefined, and the processors differ: with this option the compiler saturates, and a float
# of any size gives the console's int. Clang only, linked by the game code. Conversions to the
# unsigned and the narrow types, which this option would saturate at their own ends, are written
# through the int conversion in the game code (tools/port/float_pass.py checks it).
add_library(zohar_console_casts INTERFACE)
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    if(MSVC)
        target_compile_options(zohar_console_casts INTERFACE /clang:-fno-strict-float-cast-overflow)
    else()
        target_compile_options(zohar_console_casts INTERFACE -fno-strict-float-cast-overflow)
    endif()
endif()

# Game code built for the float trap (--float-trap, docs/guide/checks.md): the compiler computes
# no float operation that the code does not ask for, so an operation that the processor traps is
# one the game does.
option(ZOHAR_FLOAT_TRAP "Build the game code for runs with --float-trap" OFF)
add_library(zohar_float_trap INTERFACE)
if(ZOHAR_FLOAT_TRAP)
    target_compile_options(zohar_float_trap INTERFACE -ffp-exception-behavior=strict -fno-vectorize -fno-slp-vectorize
                           -fno-omit-frame-pointer)
endif()

# Unused code of the static libraries is dropped at link time. This also removes
# the imports that such code would bring in (the Rust runtime inside the graphics
# library carries network functions that nothing calls). On Windows the linker drops
# unreferenced sections with /OPT:REF and leaves identical functions apart (/OPT:NOICF),
# as the other systems do, so that two functions never share one address.
if(NOT MSVC)
    add_compile_options(-ffunction-sections -fdata-sections)
endif()
if(APPLE)
    add_link_options(-Wl,-dead_strip)
elseif(ANDROID)
    # The program is a shared library here. Its references to its own functions and data are bound
    # inside it, as in a program: a name the game code shares with a system library stays the game's.
    add_link_options(-Wl,--gc-sections -Wl,-Bsymbolic)
elseif(WIN32)
    add_link_options(LINKER:/OPT:REF LINKER:/OPT:NOICF)
else()
    add_link_options(-Wl,--gc-sections)
endif()

# The C runtime of Windows marks the standard functions it has safer variants of (fopen,
# strcpy, getenv) and the POSIX names (strdup, fileno) as deprecated, which the warnings of new
# code turn into errors. The project uses the standard functions on every system. The macros of
# min and max that windows.h defines would replace std::min and std::max.
if(WIN32)
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS _CRT_NONSTDC_NO_WARNINGS NOMINMAX)
endif()

# Source file names that the code keeps as text (asserts, log lines) are written relative to
# the source and build folders, so that no program names a folder of the build machine. Debug
# information keeps its full paths: the release archive strips it.
if(NOT MSVC)
    add_compile_options("-fmacro-prefix-map=${CMAKE_SOURCE_DIR}/=" "-fmacro-prefix-map=${CMAKE_BINARY_DIR}/=")
endif()

if(ZOHAR_SANITIZE)
    # Address and undefined behaviour sanitizers at -O1 with frame pointers. Game code is
    # built with -fwrapv, so signed overflow is defined there and its check is left out.
    # Address reports may continue (ASAN_OPTIONS=halt_on_error=0) so that one session can
    # collect several of them. Reports from the prebuilt graphics library and the driver
    # are suppressed by tools/ci/asan.supp, ubsan.supp and lsan.supp, which the asan test
    # preset passes to every test (CMakePresets.json).
    add_compile_options(-O1 -fsanitize=address,undefined -fno-sanitize=signed-integer-overflow
                        -fsanitize-recover=address -fsanitize-address-globals-dead-stripping
                        -fno-omit-frame-pointer)
    add_link_options(-fsanitize=address,undefined)
    # The address sanitizer keeps a global's metadata in a section linked to the global, and
    # only lld drops both together when the global is unused. With the system linker every
    # instrumented global stays and pulls in code the test programs do not link.
    find_program(ZOHAR_LLD ld.lld)
    if(ZOHAR_LLD AND NOT APPLE AND NOT MSVC)
        add_link_options(-fuse-ld=lld)
    endif()
endif()

include(cmake/Dependencies.cmake)
include(cmake/FFmpeg.cmake)
include(cmake/WindowsResource.cmake)

add_subdirectory(base)
add_subdirectory(engine)
add_subdirectory(games)
add_subdirectory(app/strings)
add_subdirectory(app)
# Android: the program is a shared library that the activity loads (android/). The tools and the tests
# are programs of the build machine, which a build for another processor cannot run: the project data
# packs come from a build for this machine (android/README.md).
if(ANDROID)
    return()
endif()
add_subdirectory(tools)
# The release archive needs the program, which a build without the game libraries does not make.
if(TARGET zohar)
    include(cmake/Package.cmake)
endif()

if(ZOHAR_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
