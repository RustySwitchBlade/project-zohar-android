# Code that the game modules share. The converter library holds the parts of the disc
# conversion that do not depend on one game, built with every compiler.
add_library(zohar_engine_convert STATIC convert/zgc_arx.cpp convert/zgc_archive.cpp convert/zgc_gsmem.cpp
    convert/zgc_font_twin.cpp convert/zgc_xtx.cpp convert/zgc_texture_twin.cpp
    convert/zgc_model_twin.cpp convert/zgc_pxy.cpp convert/zgc_pxy_twin.cpp convert/zgc_txy.cpp convert/zgc_effect_twin.cpp
    convert/zgc_container.cpp convert/zgc_glyph_patch.cpp
    convert/zgc_game_text.cpp convert/zgc_text_table.cpp convert/zgc_sound.cpp convert/zgc_json.cpp
    convert/zgc_model_gltf.cpp convert/zgc_xhr.cpp convert/zgc_release.cpp convert/zgc_data_table.cpp)
target_include_directories(zohar_engine_convert PUBLIC include)
target_link_libraries(zohar_engine_convert PUBLIC zohar_base PRIVATE zohar_warnings zohar_xxhash)

# Where each game of the series keeps its saves (include/engine/zgs_saves.h), built with every
# compiler: the save transfer of the program and zconv uses it as well as the games.
add_library(zohar_engine_saves STATIC support/zgs_saves.c)
target_include_directories(zohar_engine_saves PUBLIC include)
target_link_libraries(zohar_engine_saves PUBLIC zohar_base PRIVATE zohar_warnings)

# The support library holds what every game's code needs
# from the port and what does not depend on one game: the replacements for the console's
# runtime library, the rules of the console's float units and the vector library.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    add_library(zohar_engine_support STATIC support/zgs_compat.c support/zgs_vec.c
        support/zgs_minimap.c
        support/zgs_texture_set.c support/zgs_loaded.c support/zgs_text.c support/zgs_card.c support/zgs_save_picture.c support/zgs_sound_clock.c support/zgs_quick_heal.c)
    target_include_directories(zohar_engine_support PUBLIC include)
    target_compile_options(zohar_engine_support PRIVATE -std=gnu17 -fno-strict-aliasing -fwrapv -fsigned-char)
    target_link_libraries(zohar_engine_support PUBLIC zohar_base PRIVATE zohar_fp_strict zohar_console_casts zohar_float_trap)
endif()
