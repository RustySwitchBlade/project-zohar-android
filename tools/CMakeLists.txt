# Command-line tools.

# The movie decoding libraries beside the programs of this folder on Windows (cmake/FFmpeg.cmake).
cmake_language(DEFER CALL zohar_ffmpeg_copy_dlls)

add_executable(zconv zconv/main.cpp zconv/saves.cpp zconv/glyphs.cpp)
target_link_libraries(zconv PRIVATE zohar_utf8 zohar_base zohar_app_convert zohar_x1_convert zohar_x2_convert zohar_x3_convert zohar_x1_saves zohar_x2_saves zohar_x3_saves zohar_stb zohar_warnings)
zohar_add_windows_resources(zconv
    DESCRIPTION "Project Zohar Disc Converter"
    ICON "${PROJECT_SOURCE_DIR}/app/package/zohar.ico")

add_library(zohar_imgcmp STATIC zimgcmp/compare.cpp)
target_include_directories(zohar_imgcmp PUBLIC zimgcmp)
target_link_libraries(zohar_imgcmp PRIVATE zohar_warnings)
add_executable(zimgcmp zimgcmp/main.cpp)
target_link_libraries(zimgcmp PRIVATE zohar_imgcmp zohar_stb zohar_warnings)

add_library(zohar_audcmp STATIC zaudcmp/audcmp.cpp)
target_include_directories(zohar_audcmp PUBLIC zaudcmp)
target_link_libraries(zohar_audcmp PRIVATE zohar_warnings)
add_executable(zaudcmp zaudcmp/main.cpp)
target_link_libraries(zaudcmp PRIVATE zohar_audcmp zohar_warnings)

add_executable(zspike zspike/main.cpp)
target_link_libraries(zspike PRIVATE zohar_base zohar_stb zohar_warnings)

add_executable(zmodel zmodel/main.cpp)
target_link_libraries(zmodel PRIVATE zohar_base zohar_x1_convert zohar_warnings)

add_executable(zscript zscript/main.cpp)
target_link_libraries(zscript PRIVATE zohar_base zohar_x1_convert zohar_warnings)

add_executable(zview zview/main.cpp)
target_link_libraries(zview PRIVATE zohar_base zohar_stb zohar_warnings)

# The cost of the vertex arithmetic on the processor and on the card (the integer float library
# and the card's own floats), run by hand.
add_executable(zvbench zvbench/main.cpp)
target_include_directories(zvbench PRIVATE ${PROJECT_SOURCE_DIR}/base)
target_link_libraries(zvbench PRIVATE zohar_base zohar_warnings zohar_fp_strict)

# The modding tool: a library over any list of games (the tests give it games of their own) and
# the program over the games of the project.
add_library(zohar_zmod_tool STATIC zmod/zmod_tool.cpp)
target_include_directories(zohar_zmod_tool PUBLIC zmod)
target_link_libraries(zohar_zmod_tool PUBLIC zohar_base PRIVATE zohar_engine_convert zohar_xxhash zohar_warnings)
add_library(zohar_zmod_games STATIC zmod/zmod_games.cpp)
target_include_directories(zohar_zmod_games PUBLIC zmod)
target_link_libraries(zohar_zmod_games PUBLIC zohar_base zohar_x1_convert zohar_x2_convert zohar_x3_convert PRIVATE
    zohar_warnings)
add_executable(zmod zmod/main.cpp)
target_link_libraries(zmod PRIVATE zohar_utf8 zohar_zmod_tool zohar_zmod_games zohar_warnings)
zohar_add_windows_resources(zmod
    DESCRIPTION "Project Zohar Modding Tool"
    ICON "${PROJECT_SOURCE_DIR}/app/package/zohar.ico")

add_executable(zpack zpack/main.cpp)
target_link_libraries(zpack PRIVATE zohar_base zohar_warnings)

# The project data pack of each game beside the program: text tables and project assets.
# The session mounts it below the user's packs.
foreach(_game x1 x2 x3)
    if(TARGET zohar_${_game}_port)
        file(GLOB _project_files CONFIGURE_DEPENDS
            "${PROJECT_SOURCE_DIR}/games/${_game}/text/*.txt"
            "${PROJECT_SOURCE_DIR}/games/${_game}/zohar/${_game}/field-minimap.txt")
        # Beside the program: the folder the program is built in (it sets no output folder of its own).
        get_target_property(_zohar_folder zohar BINARY_DIR)
        set(_project_pack "${_zohar_folder}/${_game}.project.zpk")
        add_custom_command(OUTPUT "${_project_pack}"
            COMMAND zpack "${_project_pack}" "${PROJECT_SOURCE_DIR}/games/${_game}" ${_project_files}
            DEPENDS zpack ${_project_files}
            COMMENT "Writing the project data pack ${_game}.project.zpk"
            VERBATIM)
        add_custom_target(zohar_${_game}_project_pack ALL DEPENDS "${_project_pack}")
        add_dependencies(zohar zohar_${_game}_project_pack)
    endif()
endforeach()
