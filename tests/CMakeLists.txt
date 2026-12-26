# The user's converted game data for the tests that read it (main.zpk and render.zpk). A test
# skips (exit code 77) when its pack is absent. tests/x1_test_data.h reads both definitions.

# The movie decoding libraries beside the programs of this folder on Windows (cmake/FFmpeg.cmake).
cmake_language(DEFER CALL zohar_ffmpeg_copy_dlls)

set(ZOHAR_X1_DATA_DIR "${PROJECT_SOURCE_DIR}/out/x1" CACHE PATH "Folder of the converted game data the tests read")
set(ZOHAR_X2_DATA_DIR "${PROJECT_SOURCE_DIR}/out/x2" CACHE PATH "Folder of Episode II's converted data the tests read")
set(ZOHAR_X3_DATA_DIR "${PROJECT_SOURCE_DIR}/out/x3" CACHE PATH "Folder of Episode III's converted data the tests read")
add_compile_definitions(ZOHAR_X1_DATA_DIR="${ZOHAR_X1_DATA_DIR}" ZOHAR_X2_DATA_DIR="${ZOHAR_X2_DATA_DIR}"
                        ZOHAR_X3_DATA_DIR="${ZOHAR_X3_DATA_DIR}"
                        ZOHAR_TEST_OUTPUT_DIR="${CMAKE_CURRENT_BINARY_DIR}/output")

# Most tests of the game code replace functions of the game at link time with the options --wrap and
# --allow-multiple-definition of the GNU linkers, which the linkers of macOS and Windows do not have.
# Those tests are built where the linker has them.
set(ZOHAR_GAME_LINK_TESTS OFF)
if(NOT APPLE AND NOT WIN32)
    set(ZOHAR_GAME_LINK_TESTS ON)
endif()

function(zohar_test name)
    add_executable(${name} ${ARGN})
    target_link_libraries(${name} PRIVATE zohar_base zohar_lang zohar_warnings)
    target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME ${name} COMMAND ${name} ${CMAKE_CURRENT_BINARY_DIR})
endfunction()

zohar_test(test_zlog test_zlog.cpp)
# Persistent DXIL bytecode cache store (Windows DXC proxy DLL backend).
add_executable(test_zr_dxc_cache test_zr_dxc_cache.cpp)
target_link_libraries(test_zr_dxc_cache PRIVATE zohar_dxc_cache_store zohar_warnings)
add_test(NAME test_zr_dxc_cache COMMAND test_zr_dxc_cache ${CMAKE_CURRENT_BINARY_DIR})
# The frame clock that follows the sound of a movie, across a pause of the program.
if(TARGET zohar_engine_support)
    zohar_test(test_zgs_sound_clock test_zgs_sound_clock.c)
    target_link_libraries(test_zgs_sound_clock PRIVATE zohar_engine_support)
    # The console output of the game code in the log: whole lines, the games' EUC-JP text as UTF-8.
    zohar_test(test_zgs_compat test_zgs_compat.c)
    target_link_libraries(test_zgs_compat PRIVATE zohar_engine_support)
endif()
zohar_test(test_zcfg test_zcfg.cpp)
zohar_test(test_zstr test_zstr.cpp)
# The debug content registry, with the infrastructure's own view of it.
zohar_test(test_zdbg_registry test_zdbg_registry.cpp)
target_include_directories(test_zdbg_registry PRIVATE ${PROJECT_SOURCE_DIR}/base/infra/dbg)
# The problems hub, the log file of each run, and what a problem report hides.
zohar_test(test_zdbg_problems test_zdbg_problems.cpp ${PROJECT_SOURCE_DIR}/app/debug/problem_report.cpp)
target_include_directories(test_zdbg_problems PRIVATE ${PROJECT_SOURCE_DIR}/base/infra/dbg)
target_link_libraries(test_zdbg_problems PRIVATE zohar_app_headers zohar_stb SDL3::SDL3)
# The run report: its JSON writer, the stand-in service, the messages, a game's section, the
# problems and debug actions sections.
zohar_test(test_zreport test_zreport.cpp)
target_include_directories(test_zreport PRIVATE ${PROJECT_SOURCE_DIR}/base/infra/dbg)
# The problems section of a report written while a problem comes again. The hub's accessors are
# replaced with --wrap, which only the GNU linkers have.
if(ZOHAR_GAME_LINK_TESTS)
    zohar_test(test_zreport_problems test_zreport_problems.cpp)
    target_link_options(test_zreport_problems PRIVATE -Wl,--wrap=zdbg_problem_info -Wl,--wrap=zdbg_problem_detail)
endif()
# The program's detectors fed with synthetic figures.
zohar_test(test_zdbg_detectors test_zdbg_detectors.cpp)
# The world drawing: projection, clipping at the near plane, the layers and their actions.
zohar_test(test_zdbg_world test_zdbg_world.cpp)
zohar_test(test_zdbg_freecam test_zdbg_freecam.cpp)
# Where the settings lists show each option, the settings autosave and the program's interface
# strings, built from the program's own source. It reads the shipped language files and the sources.
add_executable(test_settings test_settings.cpp ${PROJECT_SOURCE_DIR}/app/settings/settings_autosave.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/ui_strings.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/input_options.cpp ${PROJECT_SOURCE_DIR}/app/settings/program_controls.cpp ${PROJECT_SOURCE_DIR}/app/settings/display.cpp
               ${PROJECT_SOURCE_DIR}/app/mods/mods.cpp ${PROJECT_SOURCE_DIR}/app/debug/debug_wiring.cpp ${PROJECT_SOURCE_DIR}/app/debug/float_trap.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/speed_control.cpp
               ${PROJECT_SOURCE_DIR}/app/debug/perf_stats.cpp ${PROJECT_SOURCE_DIR}/app/debug/problem_report.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/autosave.cpp ${PROJECT_SOURCE_DIR}/app/settings/field_options.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/achievement_options.cpp)
target_link_libraries(test_settings PRIVATE zohar_app_headers zohar_base zohar_lang zohar_imgui zohar_stb zohar_warnings)
target_include_directories(test_settings PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_settings COMMAND test_settings ${CMAKE_CURRENT_BINARY_DIR} ${PROJECT_SOURCE_DIR})
add_executable(test_settings_rows test_settings_rows.cpp ${PROJECT_SOURCE_DIR}/app/launcher/settings_rows.cpp ${PROJECT_SOURCE_DIR}/app/launcher/save_files.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/settings_autosave.cpp ${PROJECT_SOURCE_DIR}/app/settings/texture_dump.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/audio_options.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/ui_strings.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/input_options.cpp ${PROJECT_SOURCE_DIR}/app/settings/program_controls.cpp ${PROJECT_SOURCE_DIR}/app/settings/display.cpp
               ${PROJECT_SOURCE_DIR}/app/mods/mods.cpp ${PROJECT_SOURCE_DIR}/app/debug/debug_wiring.cpp ${PROJECT_SOURCE_DIR}/app/debug/float_trap.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/speed_control.cpp
               ${PROJECT_SOURCE_DIR}/app/debug/perf_stats.cpp ${PROJECT_SOURCE_DIR}/app/debug/problem_report.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/autosave.cpp ${PROJECT_SOURCE_DIR}/app/settings/data_folder.cpp ${PROJECT_SOURCE_DIR}/app/settings/field_options.cpp
               ${PROJECT_SOURCE_DIR}/app/achievements/achievement_lists.cpp ${PROJECT_SOURCE_DIR}/app/achievements/achievements_module.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/achievement_options.cpp)
target_link_libraries(test_settings_rows PRIVATE zohar_app_headers zohar_app_convert zohar_base zohar_lang zohar_imgui zohar_stb zohar_warnings)
target_include_directories(test_settings_rows PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(test_settings_rows SYSTEM PRIVATE "${ZOHAR_RCHEEVOS_INCLUDE}")
target_compile_definitions(test_settings_rows PRIVATE ZOHAR_VERSION="test")
add_test(NAME test_settings_rows COMMAND test_settings_rows ${CMAKE_CURRENT_BINARY_DIR})
add_executable(test_achievements_disc test_achievements_disc.cpp ${PROJECT_SOURCE_DIR}/app/achievements/achievements.cpp
               ${PROJECT_SOURCE_DIR}/app/achievements/achievements_module.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/achievement_options.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/ui_strings.cpp)
target_link_libraries(test_achievements_disc PRIVATE zohar_app_headers zohar_base zohar_lang zohar_warnings SDL3::SDL3)
target_include_directories(test_achievements_disc PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(test_achievements_disc SYSTEM PRIVATE "${ZOHAR_RCHEEVOS_INCLUDE}")
target_compile_definitions(test_achievements_disc PRIVATE ZOHAR_VERSION="test")
add_test(NAME test_achievements_disc COMMAND test_achievements_disc ${CMAKE_CURRENT_BINARY_DIR})
add_executable(test_mods_rows test_mods_rows.cpp ${PROJECT_SOURCE_DIR}/app/mods/mods_rows.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/settings_autosave.cpp ${PROJECT_SOURCE_DIR}/app/settings/texture_dump.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/audio_options.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/ui_strings.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/input_options.cpp ${PROJECT_SOURCE_DIR}/app/settings/program_controls.cpp ${PROJECT_SOURCE_DIR}/app/settings/display.cpp
               ${PROJECT_SOURCE_DIR}/app/mods/mods.cpp ${PROJECT_SOURCE_DIR}/app/debug/debug_wiring.cpp ${PROJECT_SOURCE_DIR}/app/debug/float_trap.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/speed_control.cpp
               ${PROJECT_SOURCE_DIR}/app/debug/perf_stats.cpp ${PROJECT_SOURCE_DIR}/app/debug/problem_report.cpp
               ${PROJECT_SOURCE_DIR}/app/settings/autosave.cpp ${PROJECT_SOURCE_DIR}/app/settings/field_options.cpp)
target_link_libraries(test_mods_rows PRIVATE zohar_app_headers zohar_base zohar_lang zohar_imgui zohar_stb zohar_warnings)
target_include_directories(test_mods_rows PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_compile_definitions(test_mods_rows PRIVATE ZOHAR_VERSION="test")
add_test(NAME test_mods_rows COMMAND test_mods_rows ${CMAKE_CURRENT_BINARY_DIR})
add_executable(test_save_files test_save_files.cpp ${PROJECT_SOURCE_DIR}/app/launcher/save_files.cpp ${PROJECT_SOURCE_DIR}/app/settings/ui_strings.cpp)
target_link_libraries(test_save_files PRIVATE zohar_app_headers zohar_base zohar_lang zohar_imgui zohar_warnings)
target_include_directories(test_save_files PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_save_files COMMAND test_save_files ${CMAKE_CURRENT_BINARY_DIR})
add_executable(test_update test_update.cpp)
target_link_libraries(test_update PRIVATE zohar_update_core zohar_warnings)
target_include_directories(test_update PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_update COMMAND test_update)
# The mod module: manifests, discovery, the active list, conflicts, mounting and the generated
# layer with a small game of its own.
zohar_test(test_zmod test_zmod.cpp)
target_link_libraries(test_zmod PRIVATE zohar_xxhash)
# The modding tool on a game made by the test.
zohar_test(test_zmod_tool test_zmod_tool.cpp)
target_link_libraries(test_zmod_tool PRIVATE zohar_zmod_tool)
# The model of the launcher's Mods page, built from the program's own source.
zohar_test(test_mods_manager test_mods_manager.cpp ${PROJECT_SOURCE_DIR}/app/mods/mods.cpp)
target_link_libraries(test_mods_manager PRIVATE zohar_app_headers)
zohar_test(test_zp test_zp.cpp)
zohar_test(test_zp_pace test_zp_pace.cpp)
zohar_test(test_zr_present test_zr_present.cpp)
# The program's display options, built from the program's own source.
add_executable(test_autosave test_autosave.cpp ${PROJECT_SOURCE_DIR}/app/settings/autosave.cpp ${PROJECT_SOURCE_DIR}/app/settings/ui_strings.cpp)
target_link_libraries(test_autosave PRIVATE zohar_app_headers zohar_base zohar_lang zohar_imgui zohar_warnings)
target_include_directories(test_autosave PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_autosave COMMAND test_autosave)
zohar_test(test_quick_heal test_quick_heal.cpp ${PROJECT_SOURCE_DIR}/engine/support/zgs_quick_heal.c)
target_include_directories(test_quick_heal PRIVATE ${PROJECT_SOURCE_DIR}/engine/include)
zohar_test(test_display_options test_display_options.cpp ${PROJECT_SOURCE_DIR}/app/settings/display.cpp)
zohar_test(test_audio_options test_audio_options.cpp ${PROJECT_SOURCE_DIR}/app/settings/audio_options.cpp)
target_link_libraries(test_audio_options PRIVATE zohar_app_headers)
set_tests_properties(test_audio_options PROPERTIES ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy")
target_link_libraries(test_display_options PRIVATE zohar_app_headers)
zohar_test(test_zmem test_zmem.cpp)
zohar_test(test_zrt test_zrt.cpp)
zohar_test(test_zrt_speed test_zrt_speed.cpp)
# The float trap, which exists on one kind of system only and is skipped on the others.
zohar_test(test_zrt_float_trap test_zrt_float_trap.cpp)
set_tests_properties(test_zrt_float_trap PROPERTIES SKIP_RETURN_CODE 77)
# The player's fast forward and battle speed over the frame clock, built from the program's own source.
zohar_test(test_speed_control test_speed_control.cpp ${PROJECT_SOURCE_DIR}/app/settings/speed_control.cpp ${PROJECT_SOURCE_DIR}/app/settings/program_controls.cpp)
target_link_libraries(test_speed_control PRIVATE zohar_app_headers)
zohar_test(test_zstep test_zstep.cpp)
# The hang watchdog with a main turn that stops and a game thread that never hands over.
zohar_test(test_zrt_watchdog test_zrt_watchdog.cpp)
zohar_test(test_zmem_starts test_zmem_starts.cpp)
zohar_test(test_zi test_zi.cpp)
zohar_test(test_zi_bindings test_zi_bindings.cpp)
# The program's input options and remapping operations, built from the program's own source.
zohar_test(test_input_options test_input_options.cpp ${PROJECT_SOURCE_DIR}/app/settings/input_options.cpp ${PROJECT_SOURCE_DIR}/app/settings/program_controls.cpp
           ${PROJECT_SOURCE_DIR}/app/settings/display.cpp)
target_link_libraries(test_input_options PRIVATE zohar_app_headers)
zohar_test(test_zsv test_zsv.cpp)
zohar_test(test_zsv_card test_zsv_card.cpp)
target_include_directories(test_zsv_card PRIVATE ${PROJECT_SOURCE_DIR}/base/services/save)
zohar_test(test_zv_pss test_zv_pss.cpp)
set_tests_properties(test_zv_pss PROPERTIES SKIP_RETURN_CODE 77)
# The reader of the sound of the Sofdec movies, on a stream made in the test.
zohar_test(test_zv_sfd test_zv_sfd.cpp)

zohar_test(test_zv_filter test_zv_filter.cpp)
target_include_directories(test_zv_filter PRIVATE ${PROJECT_SOURCE_DIR}/base/services/video)
if(ZOHAR_HAVE_FFMPEG)
    target_compile_definitions(test_zv_filter PRIVATE ZOHAR_HAVE_FFMPEG)
    target_link_libraries(test_zv_filter PRIVATE zohar_ffmpeg)
endif()
# Replacement movies with their sound, paced by their time, and the export of a movie's form.
zohar_test(test_zv_movie_sound test_zv_movie_sound.cpp)
set_tests_properties(test_zv_movie_sound PROPERTIES SKIP_RETURN_CODE 77)
# The editable form of the games' movies on the user's packs, and mods made of it for the step runs
# of check_movie_forms.cmake.
zohar_test(test_movie_forms test_movie_forms.cpp)
target_link_libraries(test_movie_forms PRIVATE zohar_x1_convert zohar_x2_convert zohar_x3_convert)
set_tests_properties(test_movie_forms PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600 FIXTURES_SETUP movie_forms)
# The forms played in the movies' place, in step runs of the program with the sound written out.
if(TARGET zohar AND TARGET zaudcmp)
    add_test(NAME movie_forms_play COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:zohar> -DAUDCMP=$<TARGET_FILE:zaudcmp>
             -DX1=${ZOHAR_X1_DATA_DIR} -DX2=${ZOHAR_X2_DATA_DIR} -DX3=${ZOHAR_X3_DATA_DIR}
             -DOUT=${CMAKE_CURRENT_BINARY_DIR}
             -P ${CMAKE_CURRENT_SOURCE_DIR}/check_movie_forms.cmake)
    set_tests_properties(movie_forms_play PROPERTIES SKIP_REGULAR_EXPRESSION "skipped: " FIXTURES_REQUIRED movie_forms
                         RUN_SERIAL TRUE TIMEOUT 1200 LABELS gpu)
endif()
zohar_test(test_za test_za.cpp)
zohar_test(test_za_groups test_za_groups.cpp)
zohar_test(test_za_stretch test_za_stretch.cpp)
zohar_test(test_za_dev_output test_za_dev_output.cpp)
set_tests_properties(test_za_dev_output PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT "SDL_AUDIODRIVER=dummy;SDL_VIDEODRIVER=dummy")
zohar_test(test_za_dev_silent test_za_dev_silent.cpp)
target_link_libraries(test_za_dev_silent PRIVATE SDL3::SDL3)
set_tests_properties(test_za_dev_silent PROPERTIES ENVIRONMENT "SDL_VIDEODRIVER=dummy")
zohar_test(test_zfs test_zfs.cpp)
zohar_test(test_zd test_zd.cpp)
target_link_libraries(test_zd PRIVATE zohar_lz4 miniz)
zohar_test(test_zd_packed test_zd_packed.cpp)
target_link_libraries(test_zd_packed PRIVATE miniz)

# A session with a small pack made by the test: the program reserves memory, mounts the pack,
# opens a hidden window, runs the game's threads for ten frames and checks the run.
add_executable(make_test_pack make_test_pack.cpp)
target_link_libraries(make_test_pack PRIVATE zohar_base zohar_warnings)
add_test(NAME app_smoke_pack COMMAND make_test_pack ${CMAKE_CURRENT_BINARY_DIR}/app_smoke.zpk)
set(_zohar_lsan "SDL_VIDEODRIVER=dummy;LSAN_OPTIONS=suppressions=${PROJECT_SOURCE_DIR}/tools/ci/lsan.supp:print_suppressions=0")
if(TARGET zohar)
    add_test(NAME app_smoke COMMAND zohar --game x1 --hidden --frames 10 --pack ${CMAKE_CURRENT_BINARY_DIR}/app_smoke.zpk
             --data-dir ${CMAKE_CURRENT_BINARY_DIR}/app_smoke_root)
    set_tests_properties(app_smoke PROPERTIES DEPENDS app_smoke_pack ENVIRONMENT "${_zohar_lsan}")
    # The Spanish interface file has a text for every key of the program with its game modules
    # linked, and no key the program lacks.
    add_test(NAME language_es_complete COMMAND zohar --check-language ${PROJECT_SOURCE_DIR}/app/lang/es.toml)
    # The English file is where the program's texts come from: the check finds a text that cannot
    # be used (an empty one, a broken line) and a key that only the program's code adds.
    add_test(NAME language_en_complete COMMAND zohar --check-language ${PROJECT_SOURCE_DIR}/app/lang/en.toml)
endif()
set_tests_properties(test_zp test_zrt test_zrt_speed test_zmem_starts PROPERTIES ENVIRONMENT "${_zohar_lsan}")

zohar_test(test_x1_archive test_x1_archive.cpp)
target_link_libraries(test_x1_archive PRIVATE zohar_x1_convert)

# The passes of the picture's improvements (zr_picture.h) on the default graphics path.
add_executable(test_zr_picture test_zr_picture.cpp)
target_link_libraries(test_zr_picture PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_picture PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                                                   ${PROJECT_SOURCE_DIR}/base/render/services)
add_test(NAME test_zr_picture COMMAND test_zr_picture)
set_tests_properties(test_zr_picture PROPERTIES LABELS gpu)

# Optional cinematic HDR post-processing (zr_cinema.h): DoF bokeh and anamorphic lens flare.
add_executable(test_zr_cinema test_zr_cinema.cpp)
target_link_libraries(test_zr_cinema PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_cinema PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                                                  ${PROJECT_SOURCE_DIR}/base/render/services)
add_test(NAME test_zr_cinema COMMAND test_zr_cinema)
set_tests_properties(test_zr_cinema PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The screen-space reflections (zr_reflect.h): their geometry, and on a graphics device the rays and the
# last pass over a scene made in the test.
add_executable(test_zr_reflect test_zr_reflect.cpp)
target_link_libraries(test_zr_reflect PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_reflect PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                                                   ${PROJECT_SOURCE_DIR}/base/render/services)
add_test(NAME test_zr_reflect COMMAND test_zr_reflect)
set_tests_properties(test_zr_reflect PROPERTIES LABELS gpu)

# The contact shadows (zr_contact.h): the receivers' table, and on a graphics device the trace of the
# shadow on depths made here.
add_executable(test_zr_contact test_zr_contact.cpp)
target_link_libraries(test_zr_contact PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_contact PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                                                   ${PROJECT_SOURCE_DIR}/base/render/services)
add_test(NAME test_zr_contact COMMAND test_zr_contact)
set_tests_properties(test_zr_contact PROPERTIES LABELS gpu)
# The light the scenery throws on lit surfaces (zr_bounce.h): the sizes of its levels, its history, and on a
# graphics device its gather pass.
add_executable(test_zr_bounce test_zr_bounce.cpp)
target_link_libraries(test_zr_bounce PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_bounce PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                                                  ${PROJECT_SOURCE_DIR}/base/render/services)
add_test(NAME test_zr_bounce COMMAND test_zr_bounce)
set_tests_properties(test_zr_bounce PROPERTIES LABELS gpu)

# The anti-aliasing (zr_picture.h): its levels, supersampling's size, and on a graphics device the area
# filter, SMAA and TAA's history.
add_executable(test_zr_antialias test_zr_antialias.cpp)
target_link_libraries(test_zr_antialias PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_antialias PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                                                     ${PROJECT_SOURCE_DIR}/base/render/services)
add_test(NAME test_zr_antialias COMMAND test_zr_antialias)
set_tests_properties(test_zr_antialias PROPERTIES LABELS gpu)

# The device layer on each graphics path of the machine. A missing path skips its test.
add_executable(test_zr_gpu test_zr_gpu.cpp)
target_link_libraries(test_zr_gpu PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_gpu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
foreach(backend default vulkan)
    add_test(NAME test_zr_gpu_${backend} COMMAND test_zr_gpu ${CMAKE_CURRENT_BINARY_DIR} ${backend})
    set_tests_properties(test_zr_gpu_${backend} PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
endforeach()

# The integer float library of the card. Its host twin against the processor's float operations,
# and the library itself in a compute pass on the card: the ctest run takes a sample, the whole
# run is made by hand (test_zr_soft_float_gpu DIR full, see the source).
zohar_test(test_zr_soft_float test_zr_soft_float.cpp)
target_include_directories(test_zr_soft_float PRIVATE ${PROJECT_SOURCE_DIR}/base)
target_link_libraries(test_zr_soft_float PRIVATE zohar_fp_strict)
add_executable(test_zr_soft_float_gpu test_zr_soft_float_gpu.cpp)
target_link_libraries(test_zr_soft_float_gpu PRIVATE zohar_base zohar_warnings zohar_fp_strict)
target_include_directories(test_zr_soft_float_gpu PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/base)
add_test(NAME test_zr_soft_float_gpu COMMAND test_zr_soft_float_gpu ${CMAKE_CURRENT_BINARY_DIR} quick)
set_tests_properties(test_zr_soft_float_gpu PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

zohar_test(test_imgcmp test_imgcmp.cpp)
target_link_libraries(test_imgcmp PRIVATE zohar_imgcmp)

zohar_test(test_audcmp test_audcmp.cpp)
target_link_libraries(test_audcmp PRIVATE zohar_audcmp)

# Public headers compile as C17 and fixed layouts hold.
add_executable(test_layout test_layout.c)
target_link_libraries(test_layout PRIVATE zohar_base zohar_warnings)
add_test(NAME test_layout COMMAND test_layout)

# Repository rules.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
    add_test(NAME check_includes COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/ci/check_includes.py ${PROJECT_SOURCE_DIR})
    # Every register id that the code reports exists in the register of the original's defects,
    # and every entry reported at run time has a site.
    add_test(NAME check_defect_register COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/ci/check_defect_register.py
        ${PROJECT_SOURCE_DIR})
    add_test(NAME x2_check_defect_register
             COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/ci/check_defect_register.py ${PROJECT_SOURCE_DIR} x2)
    add_test(NAME x3_check_defect_register
             COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/ci/check_defect_register.py ${PROJECT_SOURCE_DIR} x3)
    add_test(NAME legal_scan_source COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/ci/legal_scan.py source ${PROJECT_SOURCE_DIR})
    # The programs hold no name and no string of the game text tables.
    set(_zohar_programs $<TARGET_FILE:zconv> $<TARGET_FILE:zimgcmp>)
    if(TARGET zmod)
        list(APPEND _zohar_programs $<TARGET_FILE:zmod>)
    endif()
    if(TARGET zohar)
        list(PREPEND _zohar_programs $<TARGET_FILE:zohar>)
    endif()
    add_test(NAME legal_scan_binary COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/ci/legal_scan.py binary
             --text ${PROJECT_SOURCE_DIR}/games/x1/text --text ${PROJECT_SOURCE_DIR}/games/x2/text
             --text ${PROJECT_SOURCE_DIR}/games/x3/text ${_zohar_programs})
    if(TARGET zohar_archive)
        # The release archive of this build (cmake/Package.cmake) passes the release checklist: only
        # release files, no disc data, no names, no network imports, the license texts of every
        # component of licenses/, libraries and run paths that work from the unpacked folder, and
        # no folder of this machine in any file.
        add_test(NAME package_archive COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${CMAKE_BINARY_DIR}
                 -DOUT_DIR=${ZOHAR_PACKAGE_DIR} -DNAME=${ZOHAR_PACKAGE_NAME} -DFORMAT=${ZOHAR_PACKAGE_FORMAT}
                 -DCOMPONENT=${ZOHAR_PACKAGE_COMPONENT} -DSTRIP=${ZOHAR_PACKAGE_STRIP}
                 -P ${PROJECT_SOURCE_DIR}/cmake/PackageArchive.cmake)
        set_tests_properties(package_archive PROPERTIES FIXTURES_SETUP release_archive)
        # A build with the movie decoding library must carry it, as every release does.
        set(_archive_movies "")
        if(ZOHAR_HAVE_FFMPEG)
            set(_archive_movies --expect-movies)
        endif()
        add_test(NAME legal_scan_archive COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/ci/legal_scan.py archive
                 --repo ${PROJECT_SOURCE_DIR} --text ${PROJECT_SOURCE_DIR}/games/x1/text --text ${PROJECT_SOURCE_DIR}/games/x2/text
                 --text ${PROJECT_SOURCE_DIR}/games/x3/text
                 --forbid-path ${CMAKE_BINARY_DIR} --forbid-path ${ZOHAR_DEP_CACHE} ${_archive_movies}
                 ${ZOHAR_PACKAGE_FILE})
        set_tests_properties(legal_scan_archive PROPERTIES FIXTURES_REQUIRED release_archive)
    endif()
    # Every string literal of the game code is decided, and no text of the tables ends inside a
    # font control code (the font would read the next text as the code's operands).
    add_test(NAME text_pass_report COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/port/text_pass.py report)
    add_test(NAME x2_text_pass_report
             COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/port/text_pass.py --game x2 report)
    add_test(NAME x3_text_pass_report
             COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/port/text_pass.py --game x3 report)
    # Every float operation of the game code whose result can differ from the console's follows the
    # console's rules. Reads the syntax trees of the compiler that builds the game code.
    if(TARGET zohar_x1_main AND CMAKE_GENERATOR MATCHES "Ninja|Makefiles")
        foreach(_game x1 x2 x3)
            add_test(NAME ${_game}_float_pass_report COMMAND ${Python3_EXECUTABLE}
                     ${PROJECT_SOURCE_DIR}/tools/port/float_pass.py --game ${_game} --build ${CMAKE_BINARY_DIR} report)
        endforeach()
    endif()
    # The reference capture suite's runner, with pictures and a stand-in program made by the test.
    add_test(NAME suite_runner COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_suite_runner.py
             $<TARGET_FILE:zimgcmp>)
endif()

zohar_test(test_x1_gsmem test_x1_gsmem.cpp)
target_link_libraries(test_x1_gsmem PRIVATE zohar_x1_convert)
zohar_test(test_x1_font_twin test_x1_font_twin.cpp)
target_link_libraries(test_x1_font_twin PRIVATE zohar_x1_convert zohar_xxhash)
zohar_test(test_x1_render_pack test_x1_render_pack.cpp)
target_link_libraries(test_x1_render_pack PRIVATE zohar_x1_convert zohar_app_convert zohar_xxhash)
zohar_test(test_x1_texture_twin test_x1_texture_twin.cpp)
target_link_libraries(test_x1_texture_twin PRIVATE zohar_x1_convert zohar_xxhash)
zohar_test(test_x1_lex test_x1_lex.cpp)
target_link_libraries(test_x1_lex PRIVATE zohar_x1_convert zohar_xxhash)
zohar_test(test_x1_convert test_x1_convert.cpp)
target_link_libraries(test_x1_convert PRIVATE zohar_x1_convert zohar_app_convert miniz)
# The conversion of every game's discs through the game's converter, as the launcher and zconv
# run it, on small discs in the layouts of both games.
zohar_test(test_game_convert test_game_convert.cpp)
target_link_libraries(test_game_convert PRIVATE zohar_app_convert zohar_x1_convert zohar_x2_convert zohar_x3_convert miniz)
# The user's own discs identified by their structure and named by the catalog: VARIANT=PATH items,
# for example "SLUS-20469=/discs/episode1.iso;Undub v1.0b=/discs/episode1-undub.iso". Skipped without.
set(ZOHAR_TEST_DISCS "" CACHE STRING "Discs the data test identifies, as VARIANT=PATH items")
add_executable(test_disc_variants test_disc_variants.cpp)
target_link_libraries(test_disc_variants PRIVATE zohar_base zohar_lang zohar_warnings zohar_app_convert zohar_x1_convert
    zohar_x2_convert zohar_x3_convert)
target_include_directories(test_disc_variants PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_disc_variants COMMAND test_disc_variants ${CMAKE_CURRENT_BINARY_DIR} ${ZOHAR_TEST_DISCS})
set_tests_properties(test_disc_variants PROPERTIES SKIP_RETURN_CODE 77)
# The smaller levels of Episode II's mipmapped textures, from the texture file into the twin.
zohar_test(test_x2_texture_levels test_x2_texture_levels.cpp)
target_link_libraries(test_x2_texture_levels PRIVATE zohar_x2_convert zohar_xxhash)
# The emboss vectors of Episode II's models, from a model's batch stream into the model twin.
zohar_test(test_x2_emboss_vectors test_x2_emboss_vectors.cpp)
target_link_libraries(test_x2_emboss_vectors PRIVATE zohar_x2_convert zohar_xxhash)
# Episode III's Xc containers and font twins, on made data and on the converted packs in out/x3 when
# they are there.
zohar_test(test_x3_xc test_x3_xc.cpp)
target_link_libraries(test_x3_xc PRIVATE zohar_x3_convert)
set_tests_properties(test_x3_xc PROPERTIES SKIP_RETURN_CODE 77)
# Episode III's text as text tables: the readable form without data, and on the user's packs every
# row imported back unedited without a change, edited rows read back, refused rows.
if(TARGET zohar)
    zohar_test(test_x3_text_forms test_x3_text_forms.cpp)
    target_link_libraries(test_x3_text_forms PRIVATE zohar_x3_convert)
    add_dependencies(test_x3_text_forms zohar_x3_project_pack)
    target_compile_definitions(test_x3_text_forms PRIVATE X3_PROJECT_PACK="$<TARGET_FILE_DIR:zohar>/x3.project.zpk")
    set_tests_properties(test_x3_text_forms PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
endif()
# Episode III's data tables on the user's packs: every cell imported back unedited without a change,
# edited cells read back, refused cells, and a glyph patch on a made font.
zohar_test(test_x3_table_forms test_x3_table_forms.cpp)
target_link_libraries(test_x3_table_forms PRIVATE zohar_x3_convert)
set_tests_properties(test_x3_table_forms PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
# Episode III's model twins: the fixed point and the map vertex forms on made data, and the models of
# the converted packs in out/x3 when they are there.
zohar_test(test_x3_model_twin test_x3_model_twin.cpp)
target_link_libraries(test_x3_model_twin PRIVATE zohar_x3_convert zohar_xxhash)
set_tests_properties(test_x3_model_twin PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
# The mods on the user's data of both games: every container split and joined back, and the twins
# of a mod's texture set and model member built into the generated layer and found.
zohar_test(test_mods_data test_mods_data.cpp)
target_link_libraries(test_mods_data PRIVATE zohar_x1_convert zohar_x2_convert zohar_x3_convert)
set_tests_properties(test_mods_data PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
zohar_test(test_zmod_data test_zmod_data.cpp)
target_link_libraries(test_zmod_data PRIVATE zohar_zmod_tool zohar_zmod_games)
set_tests_properties(test_zmod_data PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
# The editable forms of sound of both games: the codecs, every sound file of the user's data exported
# and imported back byte for byte, edited samples and streams, and their mods' generated layer.
zohar_test(test_sound_forms test_sound_forms.cpp)
target_link_libraries(test_sound_forms PRIVATE zohar_x1_convert zohar_x2_convert zohar_x3_convert)
set_tests_properties(test_sound_forms PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 900)

# The sizes of the text cells that the text hooks of mods check are those of the game sources.
if(Python3_FOUND)
    foreach(_game x1 x2 x3)
        add_test(NAME ${_game}_text_cells_check
            COMMAND ${Python3_EXECUTABLE} tools/translation/text_cells.py --game ${_game} inc --check
            WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
    endforeach()
    # The names of Episode I's data tables follow the game's name tables.
    add_test(NAME x1_table_names_check COMMAND ${Python3_EXECUTABLE} tools/translation/table_names.py inc --check
        WORKING_DIRECTORY ${PROJECT_SOURCE_DIR})
endif()
# The text of both games as text tables: the readable form without data, and on the user's data
# every row imported back unedited without a change, edited rows read back, refused rows.
if(TARGET zohar)
    zohar_test(test_text_forms test_text_forms.cpp)
    target_link_libraries(test_text_forms PRIVATE zohar_x1_convert zohar_x2_convert)
    add_dependencies(test_text_forms zohar_x1_project_pack zohar_x2_project_pack)
    target_compile_definitions(test_text_forms PRIVATE X1_PROJECT_PACK="$<TARGET_FILE_DIR:zohar>/x1.project.zpk"
        X2_PROJECT_PACK="$<TARGET_FILE_DIR:zohar>/x2.project.zpk")
    set_tests_properties(test_text_forms PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
endif()

# Episode I's data tables on the user's main pack: every table exported and imported back unedited,
# each record file built again from zeros, edited cells read back and wrong cells refused.
zohar_test(test_x1_table_forms test_x1_table_forms.cpp)
target_link_libraries(test_x1_table_forms PRIVATE zohar_x1_convert)
set_tests_properties(test_x1_table_forms PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)

# Episode II's data tables on the user's packs: every cell imported back unedited without a change, a
# cell of each data file changed and back to the same bytes, edited cells read back, wrong cells
# refused; and fields that share their bytes by masks, without data.
zohar_test(test_x2_table_forms test_x2_table_forms.cpp)
target_link_libraries(test_x2_table_forms PRIVATE zohar_x2_convert)
set_tests_properties(test_x2_table_forms PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)

# The models of both games as glTF on the user's data: every model exported and imported back to its
# twin, built again from the file block by block, and an edited model's twin in a mod's layer.
zohar_test(test_model_forms test_model_forms.cpp)
target_link_libraries(test_model_forms PRIVATE zohar_x1_convert zohar_x2_convert zohar_x3_convert)
set_tests_properties(test_model_forms PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 1800)

# The packs of a game's discs while a session runs: a pack that appears whole is mounted once, one
# that is absent, being written or cut is not.
zohar_test(test_disc_packs test_disc_packs.cpp)
target_link_libraries(test_disc_packs PRIVATE zohar_app_convert)

# The window drawn while Windows holds its thread, as during a resize by its edge.
if(WIN32)
    zohar_test(test_window_redraw test_window_redraw.cpp)
endif()

# The player's chosen discs, remembered in discs.txt, and the files of a game's converted data: their
# size, the room a disc needs, and deleting them without the saves. In folders whose names have letters
# of several languages.
zohar_test(test_game_files test_game_files.cpp ${PROJECT_SOURCE_DIR}/app/settings/data_folder.cpp)
target_link_libraries(test_game_files PRIVATE zohar_app_headers zohar_app_convert zohar_utf8)

# Game code. Each test links the game's unit libraries it needs, with stand-ins for what it does not link.
if(TARGET zohar_x1_main AND ZOHAR_GAME_LINK_TESTS)
    add_executable(test_x1_thread test_x1_thread.c)
    target_link_libraries(test_x1_thread PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_thread COMMAND test_x1_thread)

    # The game text tables: the project data pack beside the program, a replaced table, cells.
    add_executable(test_x1_text test_x1_text.c)
    target_link_libraries(test_x1_text PRIVATE zohar_x1_port zohar_x1_flags zohar_base)
    add_dependencies(test_x1_text zohar_x1_project_pack)
    get_target_property(_zohar_folder zohar BINARY_DIR)
    add_test(NAME test_x1_text COMMAND test_x1_text ${_zohar_folder}/x1.project.zpk ${CMAKE_CURRENT_BINARY_DIR})

    # The Xbox button symbols: the rewrite of the texts, the glyphs and the painted pictures.
    add_executable(test_x1_buttons test_x1_buttons.c)
    target_link_libraries(test_x1_buttons PRIVATE zohar_x1_port zohar_x1_main zohar_x1_flags zohar_base)
    add_test(NAME test_x1_buttons COMMAND test_x1_buttons)

    add_executable(test_x1_pad test_x1_pad.c)
    target_link_libraries(test_x1_pad PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_pad COMMAND test_x1_pad)

    # The game's file layer against the user's converted data. Skipped when there is none.
    add_executable(test_x1_files test_x1_files.c)
    target_link_libraries(test_x1_files PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_files COMMAND test_x1_files)
    set_tests_properties(test_x1_files PROPERTIES SKIP_RETURN_CODE 77)

    add_executable(test_x1_flags test_x1_flags.c)
    target_link_libraries(test_x1_flags PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_flags COMMAND test_x1_flags)

    # The game's frame control on the render services, without a window.
    add_executable(test_x1_render test_x1_render.c)
    target_link_libraries(test_x1_render PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_render COMMAND test_x1_render)
    set_tests_properties(test_x1_render PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    add_executable(test_x1_mc test_x1_mc.c)
    target_link_libraries(test_x1_mc PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_mc PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_mc COMMAND test_x1_mc ${CMAKE_CURRENT_BINARY_DIR})

    # The game's sound driver on the voice bank, against the user's converted data.
    if(TARGET zohar_x1_ssd)
        add_executable(test_x1_sound test_x1_sound.c)
        target_link_libraries(test_x1_sound PRIVATE zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base)
        target_include_directories(test_x1_sound PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/audio/ssd)
        add_test(NAME test_x1_sound COMMAND test_x1_sound)
        set_tests_properties(test_x1_sound PROPERTIES SKIP_RETURN_CODE 77)
    endif()

    # The game's movie players against the user's converted data.
    add_executable(test_x1_movie test_x1_movie.c)
    target_link_libraries(test_x1_movie PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_movie COMMAND test_x1_movie)
    set_tests_properties(test_x1_movie PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # The game's JPEG coder: a round trip, and the user's pictures when the data is there.
    add_executable(test_x1_jpeg test_x1_jpeg.c)
    target_link_libraries(test_x1_jpeg PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_jpeg COMMAND test_x1_jpeg)
    set_tests_properties(test_x1_jpeg PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # The game's text drawing with the font twins of the user's converted data.
    add_executable(test_x1_font test_x1_font.c)
    target_link_libraries(test_x1_font PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    add_test(NAME test_x1_font COMMAND test_x1_font)
    set_tests_properties(test_x1_font PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # HD font shadow ordering under ZR_BLEND_DEST_ALPHA (field dialogue windows) vs ZR_BLEND_NORMAL.
    zohar_test(test_x1_font_hd_shadow test_x1_font_hd_shadow.c)
    target_link_libraries(test_x1_font_hd_shadow PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_link_options(test_x1_font_hd_shadow PRIVATE -Wl,--allow-multiple-definition)

    # The game-side sound module with the driver, against the user's converted data.
    add_executable(test_x1_sound_game test_x1_sound_game.c)
    target_link_libraries(test_x1_sound_game PRIVATE zohar_x1_main zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_sound_game PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_sound_game COMMAND test_x1_sound_game)
    set_tests_properties(test_x1_sound_game PROPERTIES SKIP_RETURN_CODE 77)

    # The vector math file and the resident vector program's routines.
    add_executable(test_x1_math test_x1_math.c)
    target_link_libraries(test_x1_math PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_math PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_math COMMAND test_x1_math)

    # The boot path against the user's converted data: logos, title screen, menu.
    add_executable(test_x1_boot test_x1_boot.c)
    target_link_libraries(test_x1_boot PRIVATE zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_boot PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov02)
    # The test's x1_Game ends the run where the play session would start.
    target_link_options(test_x1_boot PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_boot COMMAND test_x1_boot ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(test_x1_boot PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu TIMEOUT 300)

    # The game math library and the clip tests.
    add_executable(test_x1_mmath test_x1_mmath.c)
    target_link_libraries(test_x1_mmath PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_mmath PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_mmath COMMAND test_x1_mmath)

    # The script machine's core on real script volumes of the user's data.
    add_executable(test_x1_script test_x1_script.c)
    target_link_libraries(test_x1_script PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_script PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    # The test's own stand-ins replace game functions that the linked files now define.
    target_link_options(test_x1_script PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_script COMMAND test_x1_script)
    set_tests_properties(test_x1_script PROPERTIES SKIP_RETURN_CODE 77)

    # The script threads and the script host running real scene volumes.
    add_executable(test_x1_script_host test_x1_script_host.c)
    target_link_libraries(test_x1_script_host PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_script_host PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    # The test replaces game functions with its own. Its object comes first on the link line,
    # so its definitions win over those of the game unit.
    target_link_options(test_x1_script_host PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_script_host COMMAND test_x1_script_host)
    set_tests_properties(test_x1_script_host PROPERTIES SKIP_RETURN_CODE 77)

    # The current-matrix stack and the quaternion functions against plain arithmetic.
    add_executable(test_x1_matrix test_x1_matrix.c)
    target_link_libraries(test_x1_matrix PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_matrix PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_matrix COMMAND test_x1_matrix)

    # Motion packs, curves and the joint hierarchy on real character data.
    add_executable(test_x1_anim test_x1_anim.c)
    target_link_libraries(test_x1_anim PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_anim PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_anim COMMAND test_x1_anim)
    set_tests_properties(test_x1_anim PROPERTIES SKIP_RETURN_CODE 77)

    # The text tokenizer and the light text interpreter.
    add_executable(test_x1_js test_x1_js.c)
    target_link_libraries(test_x1_js PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_js PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_js COMMAND test_x1_js)

    # The window toolkit and the message windows with the user's converted data.
    add_executable(test_x1_window test_x1_window.c)
    target_link_libraries(test_x1_window PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_window PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    # The test's own stand-ins replace game functions that the linked files now define.
    target_link_options(test_x1_window PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_window COMMAND test_x1_window)
    set_tests_properties(test_x1_window PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # Map collision queries on the real collision files against a brute-force reference.
    add_executable(test_x1_collision test_x1_collision.c)
    target_link_libraries(test_x1_collision PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_collision PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_collision COMMAND test_x1_collision)
    set_tests_properties(test_x1_collision PROPERTIES SKIP_RETURN_CODE 77)

    # The height range in which a breakable map part can be aimed at, before and after a load.
    add_executable(test_x1_koware_aim test_x1_koware_aim.c)
    target_link_libraries(test_x1_koware_aim PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_koware_aim PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_koware_aim COMMAND test_x1_koware_aim)

    # The script natives of characters, units and cameras through peer handles.
    add_executable(test_x1_natives_actor test_x1_natives_actor.c)
    target_link_libraries(test_x1_natives_actor PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_natives_actor PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    # As for the script host test: the test's own definitions replace the game's.
    target_link_options(test_x1_natives_actor PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_natives_actor COMMAND test_x1_natives_actor)
    set_tests_properties(test_x1_natives_actor PROPERTIES SKIP_RETURN_CODE 77)

    # The effect library's pool, packs and script machine on real effect files.
    add_executable(test_x1_effect_data test_x1_effect_data.c)
    target_link_libraries(test_x1_effect_data PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_effect_data PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_effect_data COMMAND test_x1_effect_data)
    set_tests_properties(test_x1_effect_data PROPERTIES SKIP_RETURN_CODE 77)

    # The model library's entry side: routing, groups and the sort on real models.
    add_executable(test_x1_nml_entry test_x1_nml_entry.c)
    target_link_libraries(test_x1_nml_entry PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_nml_entry PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_nml_entry COMMAND test_x1_nml_entry)
    set_tests_properties(test_x1_nml_entry PROPERTIES SKIP_RETURN_CODE 77)

    # The script natives of the small classes on real scene volumes.
    add_executable(test_x1_natives test_x1_natives.c)
    target_link_libraries(test_x1_natives PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_natives PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_natives PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_natives COMMAND test_x1_natives)
    set_tests_properties(test_x1_natives PROPERTIES SKIP_RETURN_CODE 77)

    # The actor table, creation, update and release with a real character.
    add_executable(test_x1_actor test_x1_actor.c)
    target_link_libraries(test_x1_actor PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_actor PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_actor PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_actor COMMAND test_x1_actor)
    set_tests_properties(test_x1_actor PROPERTIES SKIP_RETURN_CODE 77)

    # A program stream movie through the game's movie module, with its sound.
    add_executable(test_x1_movie_pss test_x1_movie_pss.c)
    target_link_libraries(test_x1_movie_pss PRIVATE zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_movie_pss PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov02)
    target_link_options(test_x1_movie_pss PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_movie_pss COMMAND test_x1_movie_pss ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(test_x1_movie_pss PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu TIMEOUT 300)

    # Map loading, the map table and map units on real maps.
    add_executable(test_x1_map test_x1_map.c)
    target_link_libraries(test_x1_map PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_map PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_map COMMAND test_x1_map)
    set_tests_properties(test_x1_map PROPERTIES SKIP_RETURN_CODE 77)

    # The monitor unit (unit6003.c) playing a small movie of the user's pack on a real map.
    add_executable(test_x1_monitor test_x1_monitor.c)
    target_link_libraries(test_x1_monitor PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_monitor PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_monitor COMMAND test_x1_monitor)
    target_link_options(test_x1_monitor PRIVATE -Wl,--allow-multiple-definition)
    set_tests_properties(test_x1_monitor PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # The monitor unit's quad over its movie's picture and over a mod's form of another size, without data.
    add_executable(test_x1_monitor_form test_x1_monitor_form.c)
    target_link_libraries(test_x1_monitor_form PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_monitor_form PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_monitor_form PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_monitor_form COMMAND test_x1_monitor_form)

    # The actor update callbacks and motion sequences with a real character.
    add_executable(test_x1_actor_update test_x1_actor_update.c)
    target_link_libraries(test_x1_actor_update PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_actor_update PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_actor_update PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_actor_update COMMAND test_x1_actor_update)
    set_tests_properties(test_x1_actor_update PROPERTIES SKIP_RETURN_CODE 77)

    # The effect engine running real effect packs without drawing.
    add_executable(test_x1_sef test_x1_sef.c)
    target_link_libraries(test_x1_sef PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_sef PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_sef PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_sef COMMAND test_x1_sef)
    set_tests_properties(test_x1_sef PROPERTIES SKIP_RETURN_CODE 77)

    # The field loop: one session of Game() with the per-frame updates replaced by counters.
    add_executable(test_x1_game_loop test_x1_game_loop.c)
    target_link_libraries(test_x1_game_loop PRIVATE zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_game_loop PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    set(_x1_game_loop_wraps x1_SCRIPT_update x1_TWSYS_update x1_PLAY_ctrl x1_TCAMERA_update x1_ACT_update
        x1_MAP_updateUnit x1_VibrationEngine x1_xglStudioMainCameraMove x1_xglStudioMove x1_TWSYS_draw x1_MapDraw
        x1_ACT_draw x1_MAP_drawUnit x1_sefExecEffect x1_GameMovieMain x1_xglSoundStreamMain
        x1_SCRIPT_sceneChangeTimeDec x1_Disp_Homing x1_xglSleep x1_xglSleepFrame x1_xglTaskExecute x1_nmlModelSendPauseSignal)
    foreach(_wrap IN LISTS _x1_game_loop_wraps)
        target_link_options(test_x1_game_loop PRIVATE -Wl,--wrap=${_wrap})
    endforeach()
    target_link_options(test_x1_game_loop PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_game_loop COMMAND test_x1_game_loop)
    set_tests_properties(test_x1_game_loop PROPERTIES SKIP_RETURN_CODE 77)

    # The effect image mapper: effect pictures from the render pack drawn as particles.
    add_executable(test_x1_effect_image test_x1_effect_image.c)
    target_link_libraries(test_x1_effect_image PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_effect_image PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_effect_image COMMAND test_x1_effect_image)
    set_tests_properties(test_x1_effect_image PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # The save block of a session (party and data) through the memory card module.
    add_executable(test_x1_save_block test_x1_save_block.c)
    target_link_libraries(test_x1_save_block PRIVATE zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_save_block PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_save_block PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_save_block COMMAND test_x1_save_block ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(test_x1_save_block PROPERTIES SKIP_RETURN_CODE 77)

    # The script runtime natives on real scenes.
    add_executable(test_x1_runtime test_x1_runtime.c)
    target_link_libraries(test_x1_runtime PRIVATE zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_runtime PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_runtime PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_runtime COMMAND test_x1_runtime)
    set_tests_properties(test_x1_runtime PROPERTIES SKIP_RETURN_CODE 77)

    # The player character walking and running on a real field.
    add_executable(test_x1_player test_x1_player.c)
    target_link_libraries(test_x1_player PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_player PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_player PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_player COMMAND test_x1_player)
    set_tests_properties(test_x1_player PROPERTIES SKIP_RETURN_CODE 77)

    # The field cameras following the player.
    add_executable(test_x1_field_camera test_x1_field_camera.c)
    target_link_libraries(test_x1_field_camera PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_field_camera PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_field_camera PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_field_camera COMMAND test_x1_field_camera)
    set_tests_properties(test_x1_field_camera PROPERTIES SKIP_RETURN_CODE 77)

    # The model library's flush drawing a map and a character.
    add_executable(test_x1_nml_flush test_x1_nml_flush.c)
    target_link_libraries(test_x1_nml_flush PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_nml_flush PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_nml_flush PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_nml_flush COMMAND test_x1_nml_flush)
    set_tests_properties(test_x1_nml_flush PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    add_test(NAME test_x1_nml_flush_fast COMMAND test_x1_nml_flush)
    set_tests_properties(test_x1_nml_flush_fast PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu
        ENVIRONMENT "ZOHAR_VERTEX_STAGE=fast")

    # The effect scheduler's drawing: alters, specials, screen masks and effect objects.
    add_executable(test_x1_effect_draw test_x1_effect_draw.c)
    target_link_libraries(test_x1_effect_draw PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_effect_draw PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_effect_draw PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_effect_draw COMMAND test_x1_effect_draw)
    set_tests_properties(test_x1_effect_draw PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # Actor shadows and the model library's filters.
    add_executable(test_x1_shadow test_x1_shadow.c)
    target_link_libraries(test_x1_shadow PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_shadow PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_shadow PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_shadow COMMAND test_x1_shadow)
    set_tests_properties(test_x1_shadow PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # A scene's resources read from its archive: model twins of the members, window textures, sound.
    if(TARGET zohar_x1_ov01)
        add_executable(test_x1_scene_resources test_x1_scene_resources.c)
        target_link_libraries(test_x1_scene_resources PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_port zohar_x1_flags
            zohar_base)
        target_include_directories(test_x1_scene_resources PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
        target_link_options(test_x1_scene_resources PRIVATE -Wl,--allow-multiple-definition)
        add_test(NAME test_x1_scene_resources COMMAND test_x1_scene_resources)
        set_tests_properties(test_x1_scene_resources PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    endif()

    # The screens of the field loop: pause, defocus, backgrounds, snapshot, radar, game over.
    add_executable(test_x1_field_screens test_x1_field_screens.c)
    target_link_libraries(test_x1_field_screens PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_field_screens PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_field_screens PRIVATE -Wl,--allow-multiple-definition)
    target_compile_definitions(test_x1_field_screens PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_field_screens zohar_x1_project_pack)
    add_test(NAME test_x1_field_screens COMMAND test_x1_field_screens)
    set_tests_properties(test_x1_field_screens PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # The enemies of the first field, created by its script.
    add_executable(test_x1_enemy test_x1_enemy.c)
    target_link_libraries(test_x1_enemy PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_enemy PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_enemy PRIVATE -Wl,--allow-multiple-definition -Wl,--wrap=x1_ACT_createEnemy
        -Wl,--wrap=x1_ACT_initMotion -Wl,--wrap=x1_RES_loadFile)
    add_test(NAME test_x1_enemy COMMAND test_x1_enemy)
    set_tests_properties(test_x1_enemy PROPERTIES SKIP_RETURN_CODE 77)

    # The start of a battle and its loop on the tutorial battle: units, think program, stage and the first frames.
    add_executable(test_x1_battle_start test_x1_battle_start.c)
    target_link_libraries(test_x1_battle_start PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_battle_start PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_start PRIVATE -Wl,--allow-multiple-definition -Wl,--wrap=x1_xglCdReadFileCallback -Wl,--wrap=x1_xglCdReadFile -Wl,--wrap=x1_nmlModelEntry -Wl,--wrap=x1_GameSnapShotCheck -Wl,--wrap=x1_xglRenderEntry)
    add_test(NAME test_x1_battle_start COMMAND test_x1_battle_start)
    set_tests_properties(test_x1_battle_start PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    # The battle rules and the unit commands on the tutorial party and enemy.
    add_executable(test_x1_battle_rules test_x1_battle_rules.c)
    target_link_libraries(test_x1_battle_rules PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base)
    target_include_directories(test_x1_battle_rules PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_rules PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_battle_rules COMMAND test_x1_battle_rules)
    set_tests_properties(test_x1_battle_rules PROPERTIES SKIP_RETURN_CODE 77)
    # Field quick heal on synthetic Episode I battle data, party and inventory.
    add_executable(test_x1_quick_heal test_x1_quick_heal.c)
    target_link_libraries(test_x1_quick_heal PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port
                          zohar_x1_flags zohar_base)
    target_include_directories(test_x1_quick_heal PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_options(test_x1_quick_heal PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_quick_heal COMMAND test_x1_quick_heal)
    # Episode I runtime cheats (combat, loot, field stealth, multipliers, values).
    add_executable(test_x1_cheats test_x1_cheats.c)
    target_link_libraries(test_x1_cheats PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port
                          zohar_x1_flags zohar_base)
    target_include_directories(test_x1_cheats PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    target_link_options(test_x1_cheats PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_cheats COMMAND test_x1_cheats)
    # The think machine on every enemy program of the pack.
    add_executable(test_x1_battle_ai test_x1_battle_ai.c)
    target_link_libraries(test_x1_battle_ai PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base)
    target_include_directories(test_x1_battle_ai PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_ai PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_battle_ai COMMAND test_x1_battle_ai)
    set_tests_properties(test_x1_battle_ai PROPERTIES SKIP_RETURN_CODE 77)
    # The battle sound of the tutorial units on the sound module.
    add_executable(test_x1_battle_sound test_x1_battle_sound.c)
    target_link_libraries(test_x1_battle_sound PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base)
    target_include_directories(test_x1_battle_sound PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_sound PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_battle_sound COMMAND test_x1_battle_sound)
    set_tests_properties(test_x1_battle_sound PROPERTIES SKIP_RETURN_CODE 77)
    # The battle interface: status panels, command menu and name tables.
    # The test puts its own lookup in front of the glue's, which is built under another name.
    add_library(test_x1_battle_menu_ui OBJECT ${PROJECT_SOURCE_DIR}/games/x1/port/x1_battle_ui.c)
    target_link_libraries(test_x1_battle_menu_ui PRIVATE zohar_x1_flags)
    target_compile_definitions(test_x1_battle_menu_ui PRIVATE x1_battle_ui_texture_at=x1_battle_ui_texture_at_real)
    add_executable(test_x1_battle_menu test_x1_battle_menu.c $<TARGET_OBJECTS:test_x1_battle_menu_ui>)
    target_link_libraries(test_x1_battle_menu PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_battle_menu PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_menu PRIVATE -Wl,--allow-multiple-definition)
    # The test cuts window textures out of the pack with the converter of the build.
    target_compile_definitions(test_x1_battle_menu PRIVATE ZOHAR_ZCONV="$<TARGET_FILE:zconv>")
    add_dependencies(test_x1_battle_menu zconv)
    add_test(NAME test_x1_battle_menu COMMAND test_x1_battle_menu)
    set_tests_properties(test_x1_battle_menu PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    # The 2D print module of the menus and the settlement screen.
    add_executable(test_x1_end_print test_x1_end_print.c)
    target_link_libraries(test_x1_end_print PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_end_print PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_end_print PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_end_print COMMAND test_x1_end_print)
    set_tests_properties(test_x1_end_print PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    # The battle camera and the effect object core.
    add_executable(test_x1_battle_camera test_x1_battle_camera.c)
    target_link_libraries(test_x1_battle_camera PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base)
    target_include_directories(test_x1_battle_camera PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_camera PRIVATE -Wl,--allow-multiple-definition -Wl,--wrap=x1_MEfObjCreate -Wl,--wrap=x1_MEfObjDestroy)
    add_test(NAME test_x1_battle_camera COMMAND test_x1_battle_camera)
    set_tests_properties(test_x1_battle_camera PROPERTIES SKIP_RETURN_CODE 77)
    # The effect objects of the battle: every creator run over a dark background.
    add_executable(test_x1_battle_effects test_x1_battle_effects.c)
    target_link_libraries(test_x1_battle_effects PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_battle_effects PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_effects PRIVATE -Wl,--allow-multiple-definition -Wl,--wrap=x1_MEfObjCreate -Wl,--wrap=x1_MEfObjDestroy -Wl,--wrap=x1_nmlModelEntry -Wl,--wrap=x1_sefHitEffect)
    add_test(NAME test_x1_battle_effects COMMAND test_x1_battle_effects)
    set_tests_properties(test_x1_battle_effects PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    # The settlement screen after the tutorial battle won, stepped with the pad to its end.
    add_executable(test_x1_battle_result test_x1_battle_result.c)
    target_link_libraries(test_x1_battle_result PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_battle_result PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_result PRIVATE -Wl,--allow-multiple-definition -Wl,--wrap=x1_endPrintExtFunc)
    add_test(NAME test_x1_battle_result COMMAND test_x1_battle_result)
    set_tests_properties(test_x1_battle_result PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    # The transition from the field to a battle.
    add_executable(test_x1_battle_transition test_x1_battle_transition.c)
    target_link_libraries(test_x1_battle_transition PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_battle_transition PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_transition PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_battle_transition COMMAND test_x1_battle_transition)
    set_tests_properties(test_x1_battle_transition PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    # The battle data getters against the pack's battle data file: the one game file, with the
    # test's stand-ins for everything it calls.
    add_executable(test_x1_battle_units test_x1_battle_units.c ${PROJECT_SOURCE_DIR}/games/x1/src/ov01/data_unit_org_get.c
    ${PROJECT_SOURCE_DIR}/games/x1/port/x1_options.c)
    target_link_libraries(test_x1_battle_units PRIVATE zohar_x1_flags zohar_base)
    target_include_directories(test_x1_battle_units PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    add_test(NAME test_x1_battle_units COMMAND test_x1_battle_units)
    set_tests_properties(test_x1_battle_units PROPERTIES SKIP_RETURN_CODE 77)
    # The game's resource system against the user's converted data.
    add_executable(test_x1_resource test_x1_resource.c)
    target_link_libraries(test_x1_resource PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_resource PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_resource COMMAND test_x1_resource)
    set_tests_properties(test_x1_resource PROPERTIES SKIP_RETURN_CODE 77)

    # Overlay data restore, with stand-in files compiled the way the overlays' files are.
    foreach(_ov 01 12)
        math(EXPR _number "${_ov}")
        add_library(test_x1_overlay_ov${_ov} OBJECT x1_overlay/ov${_ov}_fixture.c)
        target_link_libraries(test_x1_overlay_ov${_ov} PRIVATE zohar_x1_flags)
        target_compile_definitions(test_x1_overlay_ov${_ov} PRIVATE X1_OVERLAY=${_number})
        target_compile_options(test_x1_overlay_ov${_ov} PRIVATE
            "SHELL:-include \"${PROJECT_SOURCE_DIR}/games/x1/include/x1_overlay_sections.h\"")
    endforeach()
    add_executable(test_x1_overlay test_x1_overlay.c
        $<TARGET_OBJECTS:test_x1_overlay_ov01> $<TARGET_OBJECTS:test_x1_overlay_ov12>)
    target_link_libraries(test_x1_overlay PRIVATE zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_overlay COMMAND test_x1_overlay)

    # The plain vector and matrix arithmetic of the game's math.
    add_executable(test_x1_vec test_x1_vec.c)
    target_link_libraries(test_x1_vec PRIVATE zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_vec COMMAND test_x1_vec)

    # The render services' projection of world effects against the game's own arithmetic.
    add_executable(test_x1_world_effects test_x1_world_effects.c)
    target_link_libraries(test_x1_world_effects PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_world_effects PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_world_effects PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_world_effects COMMAND test_x1_world_effects)

    # The robot, weapon and data side of the shooting game overlay on the user's real data.
    add_executable(test_x1_shooting_robot test_x1_shooting_robot.c)
    target_link_libraries(test_x1_shooting_robot PRIVATE zohar_x1_ov12 zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd
        zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_shooting_robot PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main
        ${PROJECT_SOURCE_DIR}/games/x1/src/ov12)
    target_link_options(test_x1_shooting_robot PRIVATE -Wl,--allow-multiple-definition)
    target_compile_definitions(test_x1_shooting_robot PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_shooting_robot zohar_x1_project_pack)
    add_test(NAME test_x1_shooting_robot COMMAND test_x1_shooting_robot)
    set_tests_properties(test_x1_shooting_robot PROPERTIES SKIP_RETURN_CODE 77)

    # The shooting game overlay: title, selection screens, the stage's camera, the 2D layer and the sound,
    # entered the way the field's minigame call enters it, with scripted pad input.
    add_executable(test_x1_shooting_main test_x1_shooting_main.c)
    target_link_libraries(test_x1_shooting_main PRIVATE zohar_x1_ov12 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port
        zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_shooting_main PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov12)
    target_link_options(test_x1_shooting_main PRIVATE -Wl,--allow-multiple-definition -Wl,--wrap=x1_xglPadRead
        -Wl,--wrap=x1_CreateRgTitle -Wl,--wrap=x1_CreateRgSelectAGWS -Wl,--wrap=x1_RgSelectAGWSPassTime
        -Wl,--wrap=x1_CreateRgBattleMgr -Wl,--wrap=x1_RgCameraControl -Wl,--wrap=x1_RgError -Wl,--wrap=x1_RgWarn
        -Wl,--wrap=x1_assert_prog -Wl,--wrap=x1_xglRenderEntry -Wl,--wrap=x1_xglSoundSendSmd2
        -Wl,--wrap=x1_xglSoundSequenceNormal2 -Wl,--wrap=x1_xglSoundEffectNormalID -Wl,--wrap=x1_xglSoundEffectParamID -Wl,--wrap=x1_bxx_picture_image)
    add_test(NAME test_x1_shooting_main COMMAND test_x1_shooting_main)
    set_tests_properties(test_x1_shooting_main PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

    # The card game (overlay 10): deck check, the tutorial, the start of a match and its first turns.
    if(TARGET zohar_x1_ov10)
        add_executable(test_x1_card_game test_x1_card_game.c)
        target_link_libraries(test_x1_card_game PRIVATE zohar_x1_ov10 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port
            zohar_x1_flags zohar_base)
        target_include_directories(test_x1_card_game PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
        add_test(NAME test_x1_card_game COMMAND test_x1_card_game)
        set_tests_properties(test_x1_card_game PROPERTIES SKIP_RETURN_CODE 77 ENVIRONMENT SDL_AUDIODRIVER=dummy)
    endif()

    # The card game's files, rules and View Cards screen (overlay 10) on the user's pack.
    add_executable(test_x1_card_data test_x1_card_data.c)
    target_link_libraries(test_x1_card_data PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov10>" zohar_x1_main
        zohar_x1_ov01 zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_card_data PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main
        ${PROJECT_SOURCE_DIR}/games/x1/src/ov10)
    target_link_options(test_x1_card_data PRIVATE -Wl,--allow-multiple-definition
        "LINKER:--undefined=x1_card_file_load" "LINKER:--undefined=x1_card_model_entry")
    add_test(NAME test_x1_card_data COMMAND test_x1_card_data)
    set_tests_properties(test_x1_card_data PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT "SDL_AUDIODRIVER=dummy")

    # The U.M.N. terminal of overlay 2, opened by the terminal entry and walked with the pad.
    if(TARGET zohar_x1_ov01)
        add_executable(test_x1_terminal test_x1_terminal.c)
        target_link_libraries(test_x1_terminal PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov02>" zohar_x1_ov01
            zohar_x1_main zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
        target_include_directories(test_x1_terminal PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
        target_compile_definitions(test_x1_terminal PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
        add_dependencies(test_x1_terminal zohar_x1_project_pack)
        # The test's x1_session_main_turn drives the pad from the main thread's turn.
        target_link_options(test_x1_terminal PRIVATE -Wl,--allow-multiple-definition)
        add_test(NAME test_x1_terminal COMMAND test_x1_terminal ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(test_x1_terminal PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu TIMEOUT 300)
    endif()
    # The map objects of a field scene, created by its script: item box, door, hit checks, opening the box.
    add_executable(test_x1_map_objects test_x1_map_objects.c)
    target_link_libraries(test_x1_map_objects PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_map_objects PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_map_objects PRIVATE -Wl,--allow-multiple-definition)
    add_dependencies(test_x1_map_objects zohar_x1_project_pack)
    add_test(NAME test_x1_map_objects COMMAND test_x1_map_objects)
    set_tests_properties(test_x1_map_objects PROPERTIES SKIP_RETURN_CODE 77)

    # The field units: the time chart of the disc, a door and the item-get window in cf0209,
    # and the drill of the Driller Game on its map.
    add_executable(test_x1_field_units test_x1_field_units.c)
    target_link_libraries(test_x1_field_units PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_field_units PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_field_units PRIVATE -Wl,--allow-multiple-definition)
    add_dependencies(test_x1_field_units zohar_x1_project_pack)
    add_test(NAME test_x1_field_units COMMAND test_x1_field_units)
    set_tests_properties(test_x1_field_units PROPERTIES SKIP_RETURN_CODE 77)

    # The save and load screen (main/file.c): a save and a load through the screen into a temporary save store.
    add_executable(test_x1_save_load test_x1_save_load.c)
    target_link_libraries(test_x1_save_load PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port
        zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_save_load PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_save_load PRIVATE -Wl,--allow-multiple-definition)
    target_compile_definitions(test_x1_save_load PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_save_load zohar_x1_project_pack)
    add_test(NAME test_x1_save_load COMMAND test_x1_save_load)
    set_tests_properties(test_x1_save_load PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT "SDL_AUDIODRIVER=dummy")

    # The shop: its stock, a purchase, the stack limit, a sale and the comparison panel.
    add_executable(test_x1_shop test_x1_shop.c)
    target_link_libraries(test_x1_shop PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_shop PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_shop PRIVATE -Wl,--allow-multiple-definition -Wl,--wrap=x1_endPrintExtFunc
        -Wl,--wrap=x1_xglSoundEffectNormalID)
    target_compile_definitions(test_x1_shop PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_shop zohar_x1_project_pack)
    add_test(NAME test_x1_shop COMMAND test_x1_shop)
    set_tests_properties(test_x1_shop PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT "SDL_AUDIODRIVER=dummy")

    # The ether, technique and skill pages of the main menu with a new game's party: the ether
    # trees against etree.bin, an evolution, the three technique upgrades and a skill extraction
    # driven with the pad, and pictures of the pages.
    add_executable(test_x1_menu_growth test_x1_menu_growth.c)
    target_link_libraries(test_x1_menu_growth PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_menu_growth PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_menu_growth PRIVATE -Wl,--allow-multiple-definition)
    target_compile_definitions(test_x1_menu_growth PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_menu_growth zohar_x1_project_pack)
    add_test(NAME test_x1_menu_growth COMMAND test_x1_menu_growth)
    set_tests_properties(test_x1_menu_growth PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT "SDL_AUDIODRIVER=dummy")

    # The status side of the main menu (menu_1.c, menu_para_pt_rate_get.c, menu_system.c,
    # menu_model.c): names, faces, parameters and point costs of a new game's party, and the
    # character menu run with the pad. The four files are compiled in so that they win over
    # the weak stand-ins of the port's library.
    add_executable(test_x1_menu_status test_x1_menu_status.c
        ${PROJECT_SOURCE_DIR}/games/x1/src/main/menu_1.c ${PROJECT_SOURCE_DIR}/games/x1/src/main/menu_para_pt_rate_get.c
        ${PROJECT_SOURCE_DIR}/games/x1/src/main/menu_system.c ${PROJECT_SOURCE_DIR}/games/x1/src/main/menu_model.c)
    target_link_libraries(test_x1_menu_status PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd
        zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_menu_status PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main
        ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_menu_status PRIVATE -Wl,--allow-multiple-definition)
    target_compile_definitions(test_x1_menu_status PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_menu_status zohar_x1_project_pack)
    add_test(NAME test_x1_menu_status COMMAND test_x1_menu_status)
    set_tests_properties(test_x1_menu_status PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT "SDL_AUDIODRIVER=dummy")

    # The stream rings between the game and the driver's streams, against the values of the
    # console's sound module. The driver's stream functions are replaced by recorders.
    if(TARGET zohar_x1_ssd)
        add_executable(test_x1_stream_rings test_x1_stream_rings.c)
        target_link_libraries(test_x1_stream_rings PRIVATE zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base)
        target_link_options(test_x1_stream_rings PRIVATE -Wl,--allow-multiple-definition)
        add_test(NAME test_x1_stream_rings COMMAND test_x1_stream_rings)
    endif()
    # The system library's debug menus (xgl_menu.c): open, animate, pad input and close, with
    # the debug font's print replaced by a recorder.
    add_executable(test_x1_xgl_menu test_x1_xgl_menu.c)
    target_link_libraries(test_x1_xgl_menu PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_link_options(test_x1_xgl_menu PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_xgl_menu COMMAND test_x1_xgl_menu)
    # The place lines of the save screen's slots (menu_1.c): a map with a save place row, a map of the
    # same area without one (a save away from a save point), an area without a row. Needs no game data.
    add_executable(test_x1_save_places test_x1_save_places.c)
    target_link_libraries(test_x1_save_places PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_save_places COMMAND test_x1_save_places)
    # The shooting game's models: every robot, weapon and background model registers its twin
    # when the game's file system reads it, with the counts of the file.
    add_executable(test_x1_shooting_models test_x1_shooting_models.c)
    target_link_libraries(test_x1_shooting_models PRIVATE zohar_x1_ov12 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd
        zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_shooting_models PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main
        ${PROJECT_SOURCE_DIR}/games/x1/src/ov12)
    target_link_options(test_x1_shooting_models PRIVATE -Wl,--allow-multiple-definition -Wl,--wrap=x1_xglRenderEntry)
    add_test(NAME test_x1_shooting_models COMMAND test_x1_shooting_models)
    set_tests_properties(test_x1_shooting_models PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT SDL_AUDIODRIVER=dummy)
    # The Network Casino of overlay 11 (ov11/mini_g.c, compiled into the test to reach its work):
    # CASINO.res, the poker and slot rules, and every screen run with the pad, with pictures.
    add_executable(test_x1_minig test_x1_minig.c ${PROJECT_SOURCE_DIR}/games/x1/src/ov11/cajino_get.c)
    target_link_libraries(test_x1_minig PRIVATE zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_minig PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main
        ${PROJECT_SOURCE_DIR}/games/x1/src/ov11)
    target_link_options(test_x1_minig PRIVATE -Wl,--allow-multiple-definition)
    target_compile_definitions(test_x1_minig PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_minig zohar_x1_project_pack)
    add_test(NAME test_x1_minig COMMAND test_x1_minig)
    set_tests_properties(test_x1_minig PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT "SDL_AUDIODRIVER=dummy")
    # The debug tools of the original (game_debug_menu.c, db_light_write.c, karakama_test.c,
    # ov01/debug_entry.c), opened in the field cf0210 with the debug option and walked with the pad.
    if(TARGET zohar_x1_ov01)
        add_executable(test_x1_debug_tools test_x1_debug_tools.c)
        target_link_libraries(test_x1_debug_tools PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov01>" zohar_x1_ov02
            zohar_x1_main zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base zohar_stb)
        target_include_directories(test_x1_debug_tools PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
        target_compile_definitions(test_x1_debug_tools PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
        add_dependencies(test_x1_debug_tools zohar_x1_project_pack)
        # The test's x1_session_main_turn drives the pad from the main thread's turn.
        target_link_options(test_x1_debug_tools PRIVATE -Wl,--allow-multiple-definition)
        add_test(NAME test_x1_debug_tools COMMAND test_x1_debug_tools ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(test_x1_debug_tools PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu TIMEOUT 300
            ENVIRONMENT "SDL_AUDIODRIVER=dummy;ZOHAR_GPU_UPLOAD_GUARD=0")
    endif()
    # The developers' test programs EndouTest and YajimaTest, entered through the title's
    # table of test programs and stepped with the pad on the game's threads.
    add_executable(test_x1_test_screens test_x1_test_screens.c)
    target_link_libraries(test_x1_test_screens PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov01>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_main>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov02>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov10>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov11>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov12>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ssd>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_port>" zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_test_screens PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_compile_definitions(test_x1_test_screens PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_test_screens zohar_x1_project_pack)
    # The test's Title, LogoFirst and session turn replace the game's.
    target_link_options(test_x1_test_screens PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_test_screens COMMAND test_x1_test_screens ${CMAKE_CURRENT_BINARY_DIR})
    set_tests_properties(test_x1_test_screens PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu TIMEOUT 600
        ENVIRONMENT "SDL_AUDIODRIVER=dummy")
    # The top menu's windows, the antialiased print lines and the display position setting.
    add_executable(test_x1_menu_flows test_x1_menu_flows.c)
    target_link_libraries(test_x1_menu_flows PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port zohar_x1_flags
        zohar_base zohar_stb)
    target_include_directories(test_x1_menu_flows PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_menu_flows PRIVATE -Wl,--allow-multiple-definition)
    target_compile_definitions(test_x1_menu_flows PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_menu_flows zohar_x1_project_pack)
    add_test(NAME test_x1_menu_flows COMMAND test_x1_menu_flows)
    set_tests_properties(test_x1_menu_flows PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu ENVIRONMENT "SDL_AUDIODRIVER=dummy")
    # The overlay round trip: the terminal and the three minigames entered from a field scene by
    # the game's own paths and left the way a player leaves them, with the field, memory, twin,
    # sound and fault checks after each round. A full run is 100 rounds
    # per entry: test_x1_overlay_round_trip <folder> 100.
    add_executable(test_x1_overlay_round_trip test_x1_overlay_round_trip.c)
    target_link_libraries(test_x1_overlay_round_trip PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov01>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_main>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov02>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov10>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov11>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov12>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ssd>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_port>" zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_overlay_round_trip PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_compile_definitions(test_x1_overlay_round_trip PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
    add_dependencies(test_x1_overlay_round_trip zohar_x1_project_pack)
    # The test's session turn replaces the game's, the wrappers watch the entries.
    target_link_options(test_x1_overlay_round_trip PRIVATE -Wl,--allow-multiple-definition
        -Wl,--wrap=x1_SCRIPT_incCfTime -Wl,--wrap=x1_RobotGameMain -Wl,--wrap=x1_CardGameRoot
        -Wl,--wrap=x1_TanakaTest -Wl,--wrap=x1_UmnMain -Wl,--wrap=x1_UmnMain2)
    add_test(NAME test_x1_overlay_round_trip COMMAND test_x1_overlay_round_trip ${CMAKE_CURRENT_BINARY_DIR} 3)
    set_tests_properties(test_x1_overlay_round_trip PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu TIMEOUT 900
        ENVIRONMENT "SDL_AUDIODRIVER=dummy")
    # Game sites that follow the console's float unit where IEEE gives infinity or NaN.
    add_executable(test_x1_console_float test_x1_console_float.c)
    target_link_libraries(test_x1_console_float PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov01>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_main>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov02>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov10>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov11>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ov12>" "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_ssd>"
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_port>" zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_console_float PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    add_test(NAME test_x1_console_float COMMAND test_x1_console_float)
    # Float words of the user's pack that only the console reads as numbers, by file format.
    # The stable keys of the model entries: one model's key over frames where other models enter
    # before it, leave or are culled, the fields of a key, children, copies and new owners.
    add_executable(test_x1_item_key test_x1_item_key.c)
    target_link_libraries(test_x1_item_key PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_item_key COMMAND test_x1_item_key)

    add_executable(test_x1_float_data_scan test_x1_float_data_scan.c)
    target_link_libraries(test_x1_float_data_scan PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_float_data_scan COMMAND test_x1_float_data_scan)
    set_tests_properties(test_x1_float_data_scan PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600)
    # The battle entry (--game-arg battle=THINK.SET): the argument, a battle definition read from
    # its think file, and the battle 68.0 run from the field to its end with the battle sweep's pad
    # policy, checked through the run report's battle section. Every game library is linked whole,
    # as in the program, so that no weak stand-in of the port's library hides a real function.
    if(TARGET zohar_x1_ov01)
        add_executable(test_x1_battle_entry test_x1_battle_entry.c)
        foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
            if(TARGET zohar_x1_${_unit})
                target_link_libraries(test_x1_battle_entry PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
            endif()
        endforeach()
        target_link_libraries(test_x1_battle_entry PRIVATE zohar_x1_flags zohar_base zohar_stb)
        target_include_directories(test_x1_battle_entry PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
        target_compile_definitions(test_x1_battle_entry PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk")
        add_dependencies(test_x1_battle_entry zohar_x1_project_pack)
        # The test's x1_session_main_turn drives the pad from the main thread's turn.
        target_link_options(test_x1_battle_entry PRIVATE -Wl,--allow-multiple-definition)
        add_test(NAME test_x1_battle_entry COMMAND test_x1_battle_entry ${CMAKE_CURRENT_BINARY_DIR})
        set_tests_properties(test_x1_battle_entry PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu TIMEOUT 300
            ENVIRONMENT "SDL_AUDIODRIVER=dummy")
    endif()
    # Enemy_Route's pause and threat marks past their rows reach the next members of the work
    # record as on the console (no game data needed).
    add_executable(test_x1_enemy_route_marks test_x1_enemy_route_marks.c)
    target_link_libraries(test_x1_enemy_route_marks PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_enemy_route_marks PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_enemy_route_marks PRIVATE -Wl,--wrap=x1_Enemy_ActionReady -Wl,--wrap=x1_Get_Rnd
        -Wl,--wrap=x1_GetBSplineLoopDummy -Wl,--wrap=x1_GetBSplineLoop)
    add_test(NAME test_x1_enemy_route_marks COMMAND test_x1_enemy_route_marks)

    # The translation sample: a mod folder of text tables and a glyph patch. zmod packs it into
    # the build folder, and the test mounts the folder and the pack over the game's packs, each
    # with the generated layer its text gives.
    set(_x1_sample "${CMAKE_CURRENT_SOURCE_DIR}/data/x1_translation_sample/mod")
    set(_x1_sample_out "${CMAKE_CURRENT_BINARY_DIR}/x1_translation_sample")
    add_test(NAME x1_translation_sample_pack
        COMMAND $<TARGET_FILE:zmod> pack --game x1 ${_x1_sample} ${_x1_sample_out}.zpk --quiet)
    set_tests_properties(x1_translation_sample_pack PROPERTIES FIXTURES_SETUP x1_translation_sample)
    add_executable(test_x1_translation test_x1_translation.c)
    target_link_libraries(test_x1_translation PRIVATE zohar_x1_main zohar_x1_port zohar_x1_flags zohar_zmod_games
        zohar_base)
    set_target_properties(test_x1_translation PROPERTIES LINKER_LANGUAGE CXX)
    add_dependencies(test_x1_translation zohar_x1_project_pack zmod)
    add_test(NAME test_x1_translation COMMAND test_x1_translation ${_zohar_folder}/x1.project.zpk
             ${_x1_sample} ${_x1_sample_out}.zpk ${_x1_sample_out}_layers)
    set_tests_properties(test_x1_translation PROPERTIES SKIP_RETURN_CODE 77 TIMEOUT 600
        FIXTURES_REQUIRED x1_translation_sample)
    # The registers an enemy's damage script receives from scenarioBatEnd (no game data needed).
    add_executable(test_x1_battle_dmgscript test_x1_battle_dmgscript.c)
    target_link_libraries(test_x1_battle_dmgscript PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd zohar_x1_port
        zohar_x1_flags zohar_base)
    target_include_directories(test_x1_battle_dmgscript PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    target_link_options(test_x1_battle_dmgscript PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_battle_dmgscript COMMAND test_x1_battle_dmgscript)

    # The end of a scene's event for automated runs (end=1): the settle frames, the first end
    # that counts and the report's end and movie members (no game data needed).
    add_executable(test_x1_scene_report test_x1_scene_report.c)
    target_link_libraries(test_x1_scene_report PRIVATE zohar_x1_port zohar_x1_flags zohar_base)
    add_test(NAME test_x1_scene_report COMMAND test_x1_scene_report)

    # The optional fixes and raised limits: both behaviours of each option, the battle's file
    # areas against the sizes of the user's files.
    if(TARGET zohar_x1_ov01)
        add_executable(test_x1_optional_fixes test_x1_optional_fixes.c)
        foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
            if(TARGET zohar_x1_${_unit})
                target_link_libraries(test_x1_optional_fixes PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
            endif()
        endforeach()
        target_link_libraries(test_x1_optional_fixes PRIVATE zohar_x1_flags zohar_lang zohar_base zohar_stb)
        add_test(NAME test_x1_optional_fixes COMMAND test_x1_optional_fixes ${ZOHAR_X1_DATA_DIR}/main.zpk)
        set_tests_properties(test_x1_optional_fixes PROPERTIES SKIP_RETURN_CODE 77)
    endif()

    # The map number that the achievement set sees over a scene change.
    if(TARGET zohar_x1_ov01)
        add_executable(test_x1_achievements test_x1_achievements.c)
        foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
            if(TARGET zohar_x1_${_unit})
                target_link_libraries(test_x1_achievements PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
            endif()
        endforeach()
        target_link_libraries(test_x1_achievements PRIVATE zohar_x1_flags zohar_lang zohar_base zohar_stb)
        add_test(NAME test_x1_achievements COMMAND test_x1_achievements)
    endif()

    # The file dialogs of the script debug menu (script.c, DB_scriptFileSelect): an empty list
    # and a list of one .rc file, on a test scheduler (no game data needed).
    add_executable(test_x1_script_dialog test_x1_script_dialog.c)
    target_link_libraries(test_x1_script_dialog PRIVATE zohar_x1_main zohar_x1_ov01 zohar_x1_main zohar_x1_ov02
        zohar_x1_ssd zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_script_dialog PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_link_options(test_x1_script_dialog PRIVATE -Wl,--allow-multiple-definition)
    add_test(NAME test_x1_script_dialog COMMAND test_x1_script_dialog ${CMAKE_CURRENT_BINARY_DIR})

    # The English labels of the original's developer tools: the lookup, the setting, every pair
    # of the table against its original, the debug cursor's formatter, and the generator's check
    # that the table is up to date with the sources and the overrides.
    add_executable(test_x1_debug_text test_x1_debug_text.c)
    foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
        if(TARGET zohar_x1_${_unit})
            target_link_libraries(test_x1_debug_text PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
        endif()
    endforeach()
    target_link_libraries(test_x1_debug_text PRIVATE zohar_x1_flags zohar_lang zohar_base zohar_stb)
    target_include_directories(test_x1_debug_text PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/port)
    add_test(NAME test_x1_debug_text COMMAND test_x1_debug_text)
    add_test(NAME x1_debug_text_check COMMAND ${Python3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/tools/port/x1_debug_text_gen.py check)

    # The main menu's formation pointer tasks: the party word of each of the four, what each
    # does for parties of one to three members and every reachable technique level, and the
    # menu's load count with the asynchronous font read.
    add_executable(test_x1_menu_pointa test_x1_menu_pointa.c)
    target_link_libraries(test_x1_menu_pointa PRIVATE zohar_x1_ov01 zohar_x1_main zohar_x1_ov02 zohar_x1_ssd
        zohar_x1_port zohar_x1_flags zohar_base)
    target_include_directories(test_x1_menu_pointa PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main
        ${PROJECT_SOURCE_DIR}/games/x1/src/ov01)
    add_test(NAME test_x1_menu_pointa COMMAND test_x1_menu_pointa)
    set_tests_properties(test_x1_menu_pointa PROPERTIES SKIP_RETURN_CODE 77)

    # The tester actions of the debug overlay on a New Game party: queued requests run by the
    # field gate, money, items, party, points and play time read back, and every interface string
    # of the tester panels in English and Spanish.
    add_executable(test_x1_debug_actions test_x1_debug_actions.c)
    foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
        if(TARGET zohar_x1_${_unit})
            target_link_libraries(test_x1_debug_actions PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
        endif()
    endforeach()
    target_link_libraries(test_x1_debug_actions PRIVATE zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_debug_actions PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_compile_definitions(test_x1_debug_actions PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk"
        SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    add_dependencies(test_x1_debug_actions zohar_x1_project_pack)
    add_test(NAME test_x1_debug_actions COMMAND test_x1_debug_actions)
    set_tests_properties(test_x1_debug_actions PROPERTIES SKIP_RETURN_CODE 77)

    # The tester actions of the debug overlay, part 2: story flags with the scripts that use them,
    # equipment, abilities and A.G.W.S. read back, and every interface string of those panels.
    add_executable(test_x1_debug_actions2 test_x1_debug_actions2.c)
    foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
        if(TARGET zohar_x1_${_unit})
            target_link_libraries(test_x1_debug_actions2 PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
        endif()
    endforeach()
    target_link_libraries(test_x1_debug_actions2 PRIVATE zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_debug_actions2 PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_compile_definitions(test_x1_debug_actions2 PRIVATE X1_PROJECT_PACK="${_zohar_folder}/x1.project.zpk"
        SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    add_dependencies(test_x1_debug_actions2 zohar_x1_project_pack)
    add_test(NAME test_x1_debug_actions2 COMMAND test_x1_debug_actions2)
    set_tests_properties(test_x1_debug_actions2 PROPERTIES SKIP_RETURN_CODE 77)

    # The game's layers of the world drawing on two maps of the pack: what each layer gives, and
    # the exits read from the scene scripts.
    add_executable(test_x1_debug_world test_x1_debug_world.c)
    foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
        if(TARGET zohar_x1_${_unit})
            target_link_libraries(test_x1_debug_world PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
        endif()
    endforeach()
    target_link_libraries(test_x1_debug_world PRIVATE zohar_x1_flags zohar_base zohar_stb)
    add_test(NAME test_x1_debug_world COMMAND test_x1_debug_world)
    set_tests_properties(test_x1_debug_world PROPERTIES SKIP_RETURN_CODE 77)

    # The lighting panel's actions on the game's records: each kind changed, restored bit for
    # bit, a value the scene writes again noted and held, bad numbers refused.
    add_executable(test_x1_debug_light test_x1_debug_light.c)
    foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
        if(TARGET zohar_x1_${_unit})
            target_link_libraries(test_x1_debug_light PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
        endif()
    endforeach()
    target_link_libraries(test_x1_debug_light PRIVATE zohar_x1_flags zohar_base zohar_stb)
    add_test(NAME test_x1_debug_light COMMAND test_x1_debug_light)
    set_tests_properties(test_x1_debug_light PROPERTIES SKIP_RETURN_CODE 77)

    # The world layers of a battle in the program: a battle started from a field place, the
    # units, the stage, the characters, the lights and the skeletons give shapes there.
    if(TARGET zohar)
        add_test(NAME x1_world_battle_layers COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:zohar>
                 -DPACK=${ZOHAR_X1_DATA_DIR}/main.zpk -DOUT=${CMAKE_CURRENT_BINARY_DIR}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/check_x1_world_battle.cmake)
        set_tests_properties(x1_world_battle_layers PROPERTIES SKIP_REGULAR_EXPRESSION "skipped: " LABELS gpu)
    endif()

    # The pick tool in the program: a field place and a battle, characters, floor and 2D picked at
    # the pixels where the game's records put them.
    if(TARGET zohar)
        # The launcher's conversion from the command line: the discs it refuses and why.
        add_test(NAME launcher_convert COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:zohar>
                 -DOUT=${CMAKE_CURRENT_BINARY_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_launcher_convert.cmake)
        set_tests_properties(launcher_convert PROPERTIES LABELS gpu)
        add_test(NAME x1_pick COMMAND ${CMAKE_COMMAND} -DPROGRAM=$<TARGET_FILE:zohar>
                 -DPACK=${ZOHAR_X1_DATA_DIR}/main.zpk -DOUT=${CMAKE_CURRENT_BINARY_DIR}
                 -P ${CMAKE_CURRENT_SOURCE_DIR}/check_x1_pick.cmake)
        set_tests_properties(x1_pick PROPERTIES SKIP_REGULAR_EXPRESSION "skipped: " LABELS gpu)
    endif()

    # The game's detectors: each fed the case that reports and the case that does not, switched
    # off and on; a stopped script reported once; the original's defects under their register
    # ids; the problems' texts in English and Spanish. No game data needed.
    add_executable(test_x1_detectors test_x1_detectors.c)
    foreach(_unit port main ssd ov01 ov02 ov10 ov11 ov12)
        if(TARGET zohar_x1_${_unit})
            target_link_libraries(test_x1_detectors PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x1_${_unit}>")
        endif()
    endforeach()
    target_link_libraries(test_x1_detectors PRIVATE zohar_x1_flags zohar_base zohar_stb)
    target_include_directories(test_x1_detectors PRIVATE ${PROJECT_SOURCE_DIR}/games/x1/src/main)
    target_compile_definitions(test_x1_detectors PRIVATE SOURCE_DIR="${PROJECT_SOURCE_DIR}")
    add_test(NAME test_x1_detectors COMMAND test_x1_detectors)
endif()

# The field's movers between two logic frames (main/field_step.c): placements and what a script
# carries on every logic frame, at several picture rates. The file is compiled into the test, which
# stands in for the tables it reads, so the test needs neither the other game libraries nor the
# options of the GNU linkers, and no game data: it is built wherever the game code is.
if(TARGET zohar_x1_flags)
    add_executable(test_x1_field_step test_x1_field_step.c ${PROJECT_SOURCE_DIR}/games/x1/src/main/field_step.c)
    target_link_libraries(test_x1_field_step PRIVATE zohar_x1_flags zohar_base)
    target_include_directories(test_x1_field_step PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
    add_test(NAME test_x1_field_step COMMAND test_x1_field_step)
endif()

# The render services on each graphics path of the machine.
add_executable(test_zr test_zr.cpp)
target_link_libraries(test_zr PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_zr_default COMMAND test_zr ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zr_default PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The scene renderer: the vertex stage against reference arithmetic and real models.
add_executable(test_zr_scene test_zr_scene.cpp)
target_link_libraries(test_zr_scene PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_scene PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/base)
add_test(NAME test_zr_scene_default COMMAND test_zr_scene ${CMAKE_CURRENT_BINARY_DIR} default
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(test_zr_scene_default PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
# The same with the stage on the graphics card (video.vertex_stage fast): the same pixels. A
# device that cannot run it falls back to the processor, and the test then checks that path.
add_test(NAME test_zr_scene_default_fast COMMAND test_zr_scene ${CMAKE_CURRENT_BINARY_DIR} default
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(test_zr_scene_default_fast PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu
    ENVIRONMENT "ZOHAR_VERTEX_STAGE=fast")
# And in the comparison (video.vertex_stage compare): the processor's pictures, with the card's
# vertices computed beside them and compared word by word.
add_test(NAME test_zr_scene_default_compare COMMAND test_zr_scene ${CMAKE_CURRENT_BINARY_DIR} default
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR})
set_tests_properties(test_zr_scene_default_compare PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu
    ENVIRONMENT "ZOHAR_VERTEX_STAGE=compare")
# The alpha range of the strips drawn from the card's stage: its arithmetic, and every model of
# the user's render pack against the processor's alphas.
add_executable(test_zr_alpha_range test_zr_alpha_range.cpp)
target_link_libraries(test_zr_alpha_range PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_alpha_range PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/base)
add_test(NAME test_zr_alpha_range COMMAND test_zr_alpha_range ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zr_alpha_range PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The extra outputs of the game target through the frame services.
add_executable(test_zr_effects test_zr_effects.cpp)
target_link_libraries(test_zr_effects PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_effects PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/base)
add_test(NAME test_zr_effects COMMAND test_zr_effects ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zr_effects PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

add_executable(test_zr_outputs test_zr_outputs.cpp)
target_link_libraries(test_zr_outputs PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_outputs PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/base)
add_test(NAME test_zr_outputs COMMAND test_zr_outputs ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zr_outputs PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The frame services: captures, capture redraw, hold, the auxiliary target and read-back.
add_executable(test_zr_services test_zr_services.cpp)
target_link_libraries(test_zr_services PRIVATE zohar_base zohar_stb zohar_warnings)
target_include_directories(test_zr_services PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_zr_services_default COMMAND test_zr_services ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zr_services_default PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The debug views of the picture: a known picture in every view, read back, and their actions.
add_executable(test_zr_views test_zr_views.cpp)
target_link_libraries(test_zr_views PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_views PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_zr_views_default COMMAND test_zr_views ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zr_views_default PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The internal resolution: the size choice, the window followed, the fallback, and known pictures
# at the original, raised and lowered sizes (edges, atlas pieces, a shifted copy, lines, read-back,
# the debug views and pick), without a window.
add_executable(test_zr_resolution test_zr_resolution.cpp)
target_link_libraries(test_zr_resolution PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_resolution PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_zr_resolution_default COMMAND test_zr_resolution ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zr_resolution_default PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# Image replacement: the content key and the alpha scales, 2x and 4x replacements drawn at the original
# size and at 1080 lines as the image itself, detail kept inside its texels, levels, refused
# replacements, the dump and the export of a twin loaded back, without a window.
add_executable(test_zr_image_replace test_zr_image_replace.cpp)
target_link_libraries(test_zr_image_replace PRIVATE zohar_base zohar_engine_convert zohar_stb zohar_warnings)
target_include_directories(test_zr_image_replace PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
                                                         ${PROJECT_SOURCE_DIR}/base/render/services)
add_test(NAME test_zr_image_replace_default COMMAND test_zr_image_replace ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zr_image_replace_default PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The pick tool: hit tests of world shapes on a synthetic view, the world point of a pixel, and the
# pick pass over a known frame read back without a window, with the tool's actions.
add_executable(test_zdbg_pick test_zdbg_pick.cpp)
target_link_libraries(test_zdbg_pick PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zdbg_pick PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_zdbg_pick_default COMMAND test_zdbg_pick ${CMAKE_CURRENT_BINARY_DIR} default)
set_tests_properties(test_zdbg_pick_default PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The render thread as a session uses it: turns with a main thread, overlay, resize, read-back.
add_executable(test_zr_render_thread test_zr_render_thread.cpp)
target_link_libraries(test_zr_render_thread PRIVATE zohar_base zohar_warnings)
target_include_directories(test_zr_render_thread PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_test(NAME test_zr_render_thread_default COMMAND test_zr_render_thread default)
set_tests_properties(test_zr_render_thread_default PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)

# The bytecode decoder and the script tool's listings on real volumes.
zohar_test(test_zbc test_zbc.cpp)
# The script panels of the overlay against a made-up script machine's inspection table.
zohar_test(test_zscript_inspect test_zscript_inspect.cpp)
target_include_directories(test_zscript_inspect PRIVATE ${PROJECT_SOURCE_DIR}/base/infra/dbg)
target_link_libraries(test_zscript_inspect PRIVATE zohar_imgui)
add_test(NAME test_zscript_disasm
    COMMAND ${CMAKE_COMMAND} -DZSCRIPT=$<TARGET_FILE:zscript> -DPACK=${ZOHAR_X1_DATA_DIR}/main.zpk
            -DOUT=${CMAKE_CURRENT_BINARY_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_zscript_disasm.cmake)
set_tests_properties(test_zscript_disasm PROPERTIES SKIP_REGULAR_EXPRESSION "skipped")
add_test(NAME test_zscript_cat
    COMMAND ${CMAKE_COMMAND} -DZSCRIPT=$<TARGET_FILE:zscript> -DZPACK=$<TARGET_FILE:zpack>
            -DOUT=${CMAKE_CURRENT_BINARY_DIR} -P ${CMAKE_CURRENT_SOURCE_DIR}/check_zscript_cat.cmake)

# The first game's saves on memory cards: import, export and the save screen's block check, on synthetic data.
zohar_test(test_x1_save_card test_x1_save_card.c)
target_link_libraries(test_x1_save_card PRIVATE zohar_x1_saves)

# Episode II's saves on the console's memory cards, on a synthetic image and card data.
zohar_test(test_x2_save_card test_x2_save_card.c)
target_link_libraries(test_x2_save_card PRIVATE zohar_x2_saves)

if(TARGET zohar_x2_port)
    # The sound system of Episode II on a voice bank of the test, rendered offline.
    zohar_test(test_x2_sound test_x2_sound.c)
    target_link_libraries(test_x2_sound PRIVATE zohar_x2_port)
  zohar_test(test_x2_boot test_x2_boot.c)
  target_link_libraries(test_x2_boot PRIVATE zohar_x2_port)
    # The script debugger and the detectors, on the game's own script machine. The whole game goes in, as it
    # goes into the program.
    if(ZOHAR_GAME_LINK_TESTS)
        foreach(_test test_x2_script_debug test_x2_detectors test_x2_probes test_x2_step test_x2_debug_actions test_x2_render test_x2_episode1_saves test_x2_quick_heal test_x2_cheats test_x2_mef_draw test_x2_objx)
            zohar_test(${_test} ${_test}.c)
            foreach(_unit port main ov01 ov02)
                target_link_libraries(${_test} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x2_${_unit}>")
            endforeach()
            target_link_libraries(${_test} PRIVATE zohar_x1_saves zohar_x1_convert zohar_x2_flags zohar_stb zohar_xxhash)
            target_link_options(${_test} PRIVATE -Wl,--allow-multiple-definition)
        endforeach()
        target_compile_definitions(test_x2_detectors PRIVATE SOURCE_DIR="${PROJECT_SOURCE_DIR}")
        target_compile_definitions(test_x2_debug_actions PRIVATE SOURCE_DIR="${PROJECT_SOURCE_DIR}")
        target_include_directories(test_x2_script_debug PRIVATE ${PROJECT_SOURCE_DIR}/games/x2/src/main)
        # The check for a finished Episode I at the start of a new game, on the game's card module.
        # The end of the frame on a graphics device: skipped without one.
        set_tests_properties(test_x2_render PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
        # The Xbox button symbols: the names of the buttons in the texts, the symbol glyphs of the font and the
        # painted pictures of buttons, on the text table of the project pack.
        add_executable(test_x2_symbols test_x2_symbols.c)
        foreach(_unit port main ov01 ov02)
            target_link_libraries(test_x2_symbols PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x2_${_unit}>")
        endforeach()
        target_link_libraries(test_x2_symbols PRIVATE zohar_x1_saves zohar_x1_convert zohar_x2_flags zohar_stb zohar_xxhash
                              zohar_base zohar_lang zohar_warnings)
        target_link_options(test_x2_symbols PRIVATE -Wl,--allow-multiple-definition)
        add_dependencies(test_x2_symbols zohar_x2_project_pack)
        get_target_property(_zohar_folder zohar BINARY_DIR)
        add_test(NAME test_x2_symbols COMMAND test_x2_symbols ${_zohar_folder}/x2.project.zpk)
    endif()
endif()

# ---- Episode III --------------------------------------------------------------------------------
# Episode III's saves on the console's memory cards, on synthetic data and on out/x3/main.zpk when present.
zohar_test(test_x3_save_card test_x3_save_card.c)
target_link_libraries(test_x3_save_card PRIVATE zohar_x3_saves)

if(TARGET zohar_x3_port)
    # The sound system of Episode III on a voice bank of the test, rendered offline. The linker of Windows wants
    # every function that the port's files name, also those of the game, which these tests do not link.
    if(NOT WIN32)
        zohar_test(test_x3_sound test_x3_sound.c)
        target_link_libraries(test_x3_sound PRIVATE zohar_x3_port)
        zohar_test(test_x3_boot test_x3_boot.c)
        target_link_libraries(test_x3_boot PRIVATE zohar_x3_port)
    endif()

    if(TARGET zohar_x3_main AND TARGET zohar_x3_ov01 AND TARGET zohar_x3_ov02 AND TARGET zohar_x3_ov04 AND ZOHAR_GAME_LINK_TESTS)
        # The Xbox button symbols: the names of the buttons in the texts, the symbols of the font that name a button
        # and the painted menu atlas, on the text table of the project pack.
        add_executable(test_x3_symbols test_x3_symbols.c)
        foreach(_unit port main ov01 ov02 ov04)
            target_link_libraries(test_x3_symbols PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x3_${_unit}>")
        endforeach()
        target_link_libraries(test_x3_symbols PRIVATE zohar_x3_flags zohar_stb zohar_xxhash zohar_base zohar_lang
                              zohar_warnings)
        target_link_options(test_x3_symbols PRIVATE -Wl,--allow-multiple-definition)
        add_dependencies(test_x3_symbols zohar_x3_project_pack)
        get_target_property(_zohar_folder zohar BINARY_DIR)
        add_test(NAME test_x3_symbols COMMAND test_x3_symbols ${_zohar_folder}/x3.project.zpk)
        # The script debugger, detectors, debug actions, probes, step, render, and Episode II clear-data check
        # on the game's own code.
        foreach(_test test_x3_script_debug test_x3_detectors test_x3_debug_actions test_x3_probes test_x3_step test_x3_render test_x3_episode2_saves test_x3_quick_heal test_x3_cheats test_x3_puzzle_text test_x3_focus_target test_x3_sef_frame_line)
            zohar_test(${_test} ${_test}.c)
            foreach(_unit port main ov01 ov02 ov04)
                target_link_libraries(${_test} PRIVATE "$<LINK_LIBRARY:WHOLE_ARCHIVE,zohar_x3_${_unit}>")
            endforeach()
            target_link_libraries(${_test} PRIVATE zohar_x3_flags zohar_stb zohar_xxhash)
            target_link_options(${_test} PRIVATE -Wl,--allow-multiple-definition)
        endforeach()
        target_compile_definitions(test_x3_detectors PRIVATE SOURCE_DIR="${PROJECT_SOURCE_DIR}")
        target_compile_definitions(test_x3_debug_actions PRIVATE SOURCE_DIR="${PROJECT_SOURCE_DIR}")
        target_include_directories(test_x3_script_debug PRIVATE ${PROJECT_SOURCE_DIR}/games/x3/src/main)
        # The end of the frame on a graphics device: skipped without one.
        set_tests_properties(test_x3_render PROPERTIES SKIP_RETURN_CODE 77 LABELS gpu)
    endif()
endif()
