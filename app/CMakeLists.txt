# Program entry, launcher and game session. The program holds the game modules, whose code is
# built with Clang only: another compiler builds the base and the tools without the program.

# The movie decoding libraries beside the programs of this folder on Windows (cmake/FFmpeg.cmake).
cmake_language(DEFER CALL zohar_ffmpeg_copy_dlls)

# Shared include directories for app/ subdirectories (used by zohar and app-level tests).
add_library(zohar_app_headers INTERFACE)
target_include_directories(zohar_app_headers INTERFACE
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/convert
    ${CMAKE_CURRENT_SOURCE_DIR}/achievements
    ${CMAKE_CURRENT_SOURCE_DIR}/debug
    ${CMAKE_CURRENT_SOURCE_DIR}/launcher
    ${CMAKE_CURRENT_SOURCE_DIR}/mods
    ${CMAKE_CURRENT_SOURCE_DIR}/settings
    ${CMAKE_CURRENT_SOURCE_DIR}/update)

# The part of the launcher's update check that needs no network (update/update_core.h): the versions and
# the address of the latest release. Shared by the program and its test.
add_library(zohar_update_core STATIC update/update_core.cpp)
target_include_directories(zohar_update_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/update)
target_link_libraries(zohar_update_core PRIVATE zohar_warnings)

# The steps that convert any game's disc through its converter (conversion.h), shared by the
# launcher, zconv and the tests. It knows no game: the converters are given to it.
add_library(zohar_app_convert STATIC
    convert/conversion.cpp
    convert/disc_choice.cpp
    convert/disc_packs.cpp
    convert/game_files.cpp)
target_include_directories(zohar_app_convert PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/convert)
target_link_libraries(zohar_app_convert PUBLIC zohar_base PRIVATE zohar_warnings)

# Application manifest for Windows executables: declares asInvoker (no elevation needed),
# Windows 10/11 compatibility, long path awareness, and UTF-8 as the process active code page
# (Windows 10 1903+) so paths outside the system locale open cleanly. /MANIFESTUAC:NO prevents
# the linker from emitting a duplicate <trustInfo> block alongside the manifest file.
add_library(zohar_utf8 INTERFACE)
if(WIN32)
    target_link_options(zohar_utf8 INTERFACE
        "LINKER:/MANIFEST:EMBED"
        "LINKER:/MANIFESTUAC:NO"
        "LINKER:/MANIFESTINPUT:${CMAKE_CURRENT_SOURCE_DIR}/utf8.manifest")
endif()

if(NOT TARGET zohar_x1_main)
    return()
endif()
# On Android the program is the shared library libmain.so, which the activity of SDL's Java part loads
# and whose SDL_main it calls (android/).
if(ANDROID)
    add_library(zohar SHARED)
    set_target_properties(zohar PROPERTIES OUTPUT_NAME main)
else()
    add_executable(zohar)
endif()
target_sources(zohar PRIVATE
    main.cpp
    session.cpp
    achievements/achievement_account.cpp
    achievements/achievement_lists.cpp
    achievements/achievement_popup.cpp
    achievements/achievements.cpp
    achievements/achievements_module.cpp
    debug/camera_shots.cpp
    debug/debug_wiring.cpp
    debug/detector_wiring.cpp
    debug/float_trap.cpp
    debug/heap_trim.cpp
    debug/perf_stats.cpp
    debug/play_log.cpp
    debug/problem_report.cpp
    launcher/bc7.cpp
    launcher/game_menu.cpp
    launcher/launcher.cpp
    launcher/launcher_art.cpp
    launcher/launcher_home.cpp
    launcher/launcher_list.cpp
    launcher/launcher_mods.cpp
    launcher/launcher_settings.cpp
    launcher/path_pick.cpp
    launcher/save_files.cpp
    launcher/saves_pick.cpp
    launcher/settings_rows.cpp
    launcher/ui_art.cpp
    launcher/ui_glow.cpp
    launcher/ui_plate.cpp
    mods/mods.cpp
    mods/mods_rows.cpp
    settings/audio_options.cpp
    settings/achievement_options.cpp
    settings/autosave.cpp
    settings/data_folder.cpp
    settings/display.cpp
    settings/field_options.cpp
    settings/input_options.cpp
    settings/program_controls.cpp
    settings/settings_autosave.cpp
    settings/speed_control.cpp
    settings/texture_dump.cpp
    settings/ui_strings.cpp
    settings/update_options.cpp
    update/update.cpp
    update/update_http.cpp)
# The achievements module (achievements/zach.h): RetroAchievements' rcheevos and the HTTPS requests,
# the one part of the program that talks to RetroAchievements. A shared library beside the program, which
# loads it only while the player has achievements on. The program's own one request is the opt-in update
# check (update/update_http.h): WinHTTP on Windows, the system's libcurl loaded while it runs elsewhere.
find_package(Threads REQUIRED)
add_library(zohar_achievements SHARED achievements/module/zach_module.cpp ${ZOHAR_RCHEEVOS_SOURCES})
set_target_properties(zohar_achievements PROPERTIES
    PREFIX ""
    OUTPUT_NAME zohar-achievements
    C_VISIBILITY_PRESET hidden
    CXX_VISIBILITY_PRESET hidden)
target_compile_definitions(zohar_achievements PRIVATE ZACH_BUILD RC_SHARED)
target_include_directories(zohar_achievements PRIVATE achievements)
target_include_directories(zohar_achievements SYSTEM PRIVATE "${ZOHAR_RCHEEVOS_INCLUDE}")
if(WIN32)
    target_link_libraries(zohar_achievements PRIVATE winhttp advapi32)
elseif(ANDROID)
    # A package carries only libraries whose names start with lib. SDL gives the way to the system's classes.
    set_target_properties(zohar_achievements PROPERTIES PREFIX "lib")
    target_link_libraries(zohar_achievements PRIVATE SDL3::SDL3 Threads::Threads)
else()
    target_link_libraries(zohar_achievements PRIVATE ${CMAKE_DL_LIBS} Threads::Threads)
endif()

# A program with windows of its own: Windows opens no console beside it. It starts at main all the
# same, and writes to the terminal it was started from (zp_attach_console).
# The update check's one request (update/update_http.h): WinHTTP on Windows, libcurl loaded by name elsewhere.
if(WIN32)
    target_link_libraries(zohar PRIVATE winhttp)
else()
    target_link_libraries(zohar PRIVATE ${CMAKE_DL_LIBS})
endif()

if(WIN32)
    set_target_properties(zohar PROPERTIES WIN32_EXECUTABLE ON)
    target_link_options(zohar PRIVATE "LINKER:/ENTRY:mainCRTStartup")
endif()
zohar_add_windows_resources(zohar
    DESCRIPTION "Project Zohar"
    ICON "${CMAKE_CURRENT_SOURCE_DIR}/package/zohar.ico")
target_link_libraries(zohar PRIVATE zohar_app_headers zohar_utf8 zohar_app_convert zohar_x1_saves zohar_lang zohar_base zohar_imgui zohar_rmlui zohar_stb zohar_xxhash zohar_update_core zohar_warnings)

# The About section of the launcher shows the program's version and, for each third-party
# component, the version it is pinned at and the license and notice texts the release carries for
# it. Both come from the index licenses/README.md (its table: folder, component, version) and the
# files of each folder, so the section lists what the archive ships.
set(_about_index "${PROJECT_SOURCE_DIR}/licenses/README.md")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_about_index}")
file(STRINGS "${_about_index}" _about_rows REGEX "^\\| `[^`]+` \\|")
set(_about_body "/* Made by app/CMakeLists.txt from licenses/README.md and the files of licenses/. */\n")
function(_about_c_string value out)
    string(REPLACE "\\" "\\\\" value "${value}")
    string(REPLACE "\"" "\\\"" value "${value}")
    set(${out} "\"${value}\"" PARENT_SCOPE)
endfunction()
foreach(_row IN LISTS _about_rows)
    if(NOT _row MATCHES "^\\| `([^`]+)` \\| ([^|]+) \\| ([^|]+) \\|")
        continue()
    endif()
    set(_folder "${CMAKE_MATCH_1}")
    string(STRIP "${CMAKE_MATCH_2}" _name)
    string(STRIP "${CMAKE_MATCH_3}" _version)
    # The component's name without the English words of the index ("FFmpeg: libavformat, ..."
    # becomes "FFmpeg", "stb_image and stb_image_write" "stb_image, stb_image_write"): the parts
    # it bundles show in the names of their license texts.
    string(REGEX REPLACE "(:|,| with ).*$" "" _name "${_name}")
    string(REPLACE " and " ", " _name "${_name}")
    string(REPLACE "`" "" _name "${_name}")
    if(NOT IS_DIRECTORY "${PROJECT_SOURCE_DIR}/licenses/${_folder}")
        message(FATAL_ERROR "licenses/README.md names the folder ${_folder}, which licenses/ lacks")
    endif()
    file(GLOB _files CONFIGURE_DEPENDS RELATIVE "${PROJECT_SOURCE_DIR}/licenses/${_folder}"
        "${PROJECT_SOURCE_DIR}/licenses/${_folder}/*")
    list(SORT _files)
    list(JOIN _files ", " _files)
    _about_c_string("${_name}" _name)
    _about_c_string("${_version}" _version)
    _about_c_string("${_folder}" _folder)
    _about_c_string("${_files}" _files)
    string(APPEND _about_body "{${_name}, ${_version}, ${_folder}, ${_files}},\n")
endforeach()
file(CONFIGURE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/generated/about_components.inc" CONTENT "${_about_body}" @ONLY)
target_include_directories(zohar PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
target_compile_definitions(zohar PRIVATE ZOHAR_VERSION="${PROJECT_VERSION}")
# Every library of the game goes whole into the program. A weak stand-in of the port satisfies a
# reference, so the linker would never take the object of a library that holds the real
# function: with whole libraries the real function is always present and wins.
foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
    if(TARGET zohar_x1_${_unit})
        target_link_libraries(zohar PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
    endif()
endforeach()
foreach(_unit port main ov01 ov02)
    if(TARGET zohar_x2_${_unit})
        target_link_libraries(zohar PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x2_${_unit}>")
    endif()
endforeach()
foreach(_unit port main ov01 ov02 ov04)
    if(TARGET zohar_x3_${_unit})
        target_link_libraries(zohar PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x3_${_unit}>")
    endif()
endforeach()
# The shader compiler of Direct3D 12, which the program loads from its own folder.
if(ZOHAR_DXC_DLL)
    add_custom_command(TARGET zohar POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${ZOHAR_DXC_DLL}" $<TARGET_FILE_DIR:zohar>)
endif()
if(TARGET zohar_dxc_cache)
    add_dependencies(zohar zohar_dxc_cache)
    add_custom_command(TARGET zohar POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different $<TARGET_FILE:zohar_dxc_cache> $<TARGET_FILE_DIR:zohar>)
endif()
# The interface language files go beside the program, in the folder where it looks for them.
add_custom_command(TARGET zohar POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/lang $<TARGET_FILE_DIR:zohar>/lang
    VERBATIM)
# The launcher's main screen (launcher_home.cpp): its document, style sheet and fonts. Copied on
# every build, so that a change to the style sheet alone reaches the program's folder.
add_custom_target(zohar_ui ALL
    COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/ui $<TARGET_FILE_DIR:zohar>/ui
    VERBATIM)
add_dependencies(zohar zohar_ui)
# The program finds the module's functions by name: it needs rcheevos' headers, never its code.
target_include_directories(zohar SYSTEM PRIVATE "${ZOHAR_RCHEEVOS_INCLUDE}")
add_dependencies(zohar zohar_achievements)
