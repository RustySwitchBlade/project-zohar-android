# Game modules. Each game has a converter part (used by the program and zconv) and its game code.
add_library(zohar_x1_convert STATIC x1/convert/x1_convert.cpp x1/convert/x1_modding.cpp x1/convert/x1_model_forms.cpp
    x1/convert/x1_motion.cpp x1/convert/x1_movie_form.cpp
    x1/convert/x1_texture_twin.cpp
    x1/convert/x1_lex.cpp x1/convert/x1_model_twin.cpp x1/convert/x1_script_volume.cpp
    x1/convert/x1_text_forms.cpp x1/convert/x1_sound_forms.cpp
    x1/convert/x1_table_forms.cpp x1/convert/x1_terminal_tables.cpp)
target_include_directories(zohar_x1_convert PUBLIC x1/convert)
find_package(Threads REQUIRED)
target_link_libraries(zohar_x1_convert PUBLIC zohar_base zohar_engine_convert PRIVATE zohar_warnings zohar_xxhash Threads::Threads)

add_library(zohar_x2_convert STATIC x2/convert/x2_convert.cpp x2/convert/x2_modding.cpp x2/convert/x2_model_forms.cpp
    x2/convert/x2_texture_windows.cpp
    x2/convert/x2_text_forms.cpp x2/convert/x2_tables.cpp x2/convert/x2_sound_forms.cpp x2/convert/x2_movie_form.cpp)
target_include_directories(zohar_x2_convert PUBLIC x2/convert)
target_link_libraries(zohar_x2_convert PUBLIC zohar_base zohar_engine_convert PRIVATE zohar_warnings zohar_xxhash)

# Episode III's converter. The texture sets and the effect files have Episode II's form, read by the
# engine's readers (engine/zgc_txy.h, engine/zgc_effect_twin.h).
add_library(zohar_x3_convert STATIC x3/convert/x3_convert.cpp x3/convert/x3_texture_windows.cpp x3/convert/x3_xc.cpp x3/convert/x3_font_twin.cpp
    x3/convert/x3_pxy.cpp x3/convert/x3_model_twin.cpp x3/convert/x3_effect_twin.cpp x3/convert/x3_sound_forms.cpp
    x3/convert/x3_model_forms.cpp x3/convert/x3_text_forms.cpp x3/convert/x3_tables.cpp
    x3/convert/x3_glyph_patch.cpp x3/convert/x3_movie_form.cpp x3/convert/x3_modding.cpp)
target_include_directories(zohar_x3_convert PUBLIC x3/convert)
target_link_libraries(zohar_x3_convert PUBLIC zohar_base zohar_engine_convert PRIVATE zohar_warnings zohar_xxhash)

# Each game's save store (xN/include/xN_saves.h) and its saves on the console's memory cards: import
# into the save slots and export from them (xN/include/xN_save_card.h). New code, built with every
# compiler, used by the program and by zconv.
add_library(zohar_x1_saves STATIC x1/port/x1_saves.c x1/port/x1_save_card.c)
target_include_directories(zohar_x1_saves PUBLIC x1/include)
target_link_libraries(zohar_x1_saves PUBLIC zohar_base zohar_engine_saves PRIVATE zohar_warnings zohar_fp_strict)

add_library(zohar_x2_saves STATIC x2/port/x2_saves.c x2/port/x2_save_card.c)
target_include_directories(zohar_x2_saves PUBLIC x2/include)
target_link_libraries(zohar_x2_saves PUBLIC zohar_base zohar_engine_saves PRIVATE zohar_warnings zohar_fp_strict)

add_library(zohar_x3_saves STATIC x3/port/x3_saves.c x3/port/x3_save_card.c)
target_include_directories(zohar_x3_saves PUBLIC x3/include)
# x3_save_card.c only uses its own offset constants and zohar/zfs.h, not any type of
# main/mcSaveImage.h, whose transitive game headers rely on Clang-only layout attributes.
target_compile_definitions(zohar_x3_saves PRIVATE INCLUDE_MAIN_MCSAVEIMAGE_H)
target_link_libraries(zohar_x3_saves PUBLIC zohar_base zohar_engine_saves PRIVATE zohar_warnings zohar_fp_strict)

# ---- Episode I game code -------------------------------------------------
# Game code is compiled with Clang only.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    # The compiler policy for game code: no strict aliasing assumptions, wrapping signed
    # arithmetic, signed char, zero-initialised automatic variables, and pointer-size
    # mistakes as errors.
    add_library(zohar_x1_flags INTERFACE)
    target_compile_options(zohar_x1_flags INTERFACE
        -std=gnu17 -fno-strict-aliasing -fwrapv -fsigned-char -ftrivial-auto-var-init=zero
        -Wno-everything
        -Werror=int-to-pointer-cast -Werror=pointer-to-int-cast -Werror=void-pointer-to-int-cast
        -Werror=int-conversion -Werror=incompatible-pointer-types
        -Werror=implicit-function-declaration -Werror=implicit-int -Werror=return-type
        -Werror=excess-initializers -Werror=many-braces-around-scalar-init
        # Older versions of Clang count a lost const among the incompatible pointer types.
        -Wno-incompatible-pointer-types-discards-qualifiers)
    # Every file of the game code sees the port's definitions first, also the files of the
    # sound driver, which include none of the game's common headers.
    target_compile_options(zohar_x1_flags INTERFACE "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/x1/include/x1_port.h\"")
    target_include_directories(zohar_x1_flags INTERFACE x1/include)
    # Every float operation of the game rounded on its own, as on the console (no fused
    # multiply-add): every game library and the port's code link these flags.
    target_link_libraries(zohar_x1_flags INTERFACE zohar_base zohar_engine_support zohar_fp_strict zohar_console_casts
        zohar_float_trap)

    # One static library per unit of the original: the main program, the five overlays
    # and the sound driver.
    function(zohar_x1_unit unit folder overlay)
        file(GLOB_RECURSE _sources CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "x1/src/${folder}/*.c")
        list(SORT _sources)
        if(NOT _sources)
            return()
        endif()
        add_library(zohar_x1_${unit} STATIC ${_sources})
        target_link_libraries(zohar_x1_${unit} PRIVATE zohar_x1_flags)
        target_include_directories(zohar_x1_${unit} PRIVATE x1/src/${folder})
        if(overlay)
            # An overlay's writable data lives in its own sections so that a load can reset it.
            target_compile_definitions(zohar_x1_${unit} PRIVATE X1_OVERLAY=${overlay})
            target_compile_options(zohar_x1_${unit} PRIVATE
                "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/x1/include/x1_overlay_sections.h\"")
        endif()
        set_property(GLOBAL APPEND PROPERTY ZOHAR_X1_UNITS zohar_x1_${unit})
    endfunction()

    # Code written for the port: replacements for the console's runtime library.
    add_library(zohar_x1_port STATIC x1/port/x1_achievements.c x1/port/x1_overlay.c x1/port/x1_text.c x1/port/x1_bxx_pictures.c x1/port/x1_xrg_models.c x1/port/x1_card_files.c x1/port/x1_card_models.c x1/port/x1_module.c x1/port/x1_options.c x1/port/x1_utic_question.c x1/port/x1_data.c x1/port/x1_files.c x1/port/x1_frame.c x1/port/x1_step_audit.c x1/port/x1_pending.c x1/port/x1_autosave.c x1/port/x1_quick_heal.c x1/port/x1_save_picture.c x1/port/x1_sound_hw.c x1/port/x1_movie.c x1/port/x1_picture.c x1/port/x1_font.c x1/port/x1_random.c x1/port/x1_boot.c x1/port/x1_script_mem.c x1/port/x1_resource.c x1/port/x1_window.c x1/port/x1_script_peers.c x1/port/x1_effect.c x1/port/x1_nml.c x1/port/x1_effect_image.c x1/port/x1_field_screens.c x1/port/x1_minimap.c x1/port/x1_think_map.c x1/port/x1_battle_ui.c x1/port/x1_buttons.c x1/port/x1_script_debug.c x1/port/x1_debug_panels.c x1/port/x1_debug_content.c x1/port/x1_debug_actions.c x1/port/x1_debug_tester.c x1/port/x1_debug_actions2.c x1/port/x1_debug_tester2.c x1/port/x1_debug_flag_scripts.c x1/port/x1_run_report.c x1/port/x1_debug_tools.c x1/port/x1_sound_probe.c x1/port/x1_debug_text.c)
    target_sources(zohar_x1_port PRIVATE x1/port/x1_battle_report.c x1/port/x1_battle_pilot.c)
    target_sources(zohar_x1_port PRIVATE x1/port/x1_scene_report.c x1/port/x1_release.c)
    target_sources(zohar_x1_port PRIVATE x1/port/x1_effect_probe.c)
    target_sources(zohar_x1_port PRIVATE x1/port/x1_detectors.c x1/port/x1_detector_hooks.c)
    target_sources(zohar_x1_port PRIVATE x1/port/x1_freecam.c x1/port/x1_freecam_game.c x1/port/x1_freecam_state.c)
    target_sources(zohar_x1_port PRIVATE x1/port/x1_debug_world.c x1/port/x1_debug_light.c x1/port/x1_debug_pick.c x1/port/x1_pick.c)
    target_sources(zohar_x1_port PRIVATE x1/port/x1_item_key.c x1/port/x1_item_key_owner.c)
    target_sources(zohar_x1_port PRIVATE x1/port/x1_cheats_state.c x1/port/x1_cheats.c)
    # The port's glue calls into the game's main unit and the other way round.
    target_link_libraries(zohar_x1_port PUBLIC zohar_x1_main)
    target_include_directories(zohar_x1_port PUBLIC x1/include)
    target_link_libraries(zohar_x1_port PRIVATE zohar_x1_flags zohar_warnings)
    # The module's descriptor names the game's converter.
    target_link_libraries(zohar_x1_port PUBLIC zohar_x1_convert)
    target_link_libraries(zohar_x1_port PUBLIC zohar_x1_saves)

    zohar_x1_unit(main main 0)
    zohar_x1_unit(ov01 ov01 1)
    zohar_x1_unit(ov02 ov02 2)
    zohar_x1_unit(ov10 ov10 10)
    zohar_x1_unit(ov11 ov11 11)
    zohar_x1_unit(ov12 ov12 12)
    zohar_x1_unit(ssd audio/ssd 0)
    target_link_libraries(zohar_x1_main PUBLIC zohar_x1_port)
    target_link_libraries(zohar_x1_ssd PUBLIC zohar_x1_port)
    target_link_libraries(zohar_x1_main PUBLIC zohar_x1_ssd)
    # The boot path runs from the main unit into overlay 2 (logos and title), which uses the main unit's headers.
    target_link_libraries(zohar_x1_main PUBLIC zohar_x1_ov02)
    target_link_libraries(zohar_x1_ov02 PUBLIC zohar_x1_main zohar_x1_port)
    target_include_directories(zohar_x1_ov02 PRIVATE x1/src/main)
    # The battle overlay is reached from the field (battleProc), the card game and the shooting
    # game from the minigame call and the menu. Each of these libraries is linked whole into the program so that no weak
    # stand-in of the port can take the place of one of its functions.
    foreach(_overlay ov01 ov10 ov11 ov12)
        if(TARGET zohar_x1_${_overlay})
            target_link_libraries(zohar_x1_${_overlay} PUBLIC zohar_x1_main zohar_x1_port)
            target_link_libraries(zohar_x1_main PUBLIC zohar_x1_${_overlay})
            target_include_directories(zohar_x1_${_overlay} PRIVATE x1/src/main)
        endif()
    endforeach()
endif()

# ---- Episode II game code ------------------------------------------------
# Game code is compiled with Clang only.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    add_library(zohar_x2_flags INTERFACE)
    target_compile_options(zohar_x2_flags INTERFACE
        -std=gnu17 -fno-strict-aliasing -fwrapv -fsigned-char -ftrivial-auto-var-init=zero
        -Wno-everything
        -Werror=int-to-pointer-cast -Werror=pointer-to-int-cast -Werror=void-pointer-to-int-cast
        -Werror=int-conversion -Werror=incompatible-pointer-types
        -Werror=implicit-function-declaration -Werror=implicit-int -Werror=return-type
        -Werror=excess-initializers -Werror=many-braces-around-scalar-init
        # Older versions of Clang count a lost const among the incompatible pointer types.
        -Wno-incompatible-pointer-types-discards-qualifiers)
    target_compile_options(zohar_x2_flags INTERFACE "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/x2/include/x2_port.h\"")
    target_include_directories(zohar_x2_flags INTERFACE x2/include)
    target_link_libraries(zohar_x2_flags INTERFACE zohar_base zohar_engine_support zohar_fp_strict zohar_console_casts
        zohar_float_trap)

    # One static library per unit of the original: the main program and the two overlays.
    function(zohar_x2_unit unit overlay)
        file(GLOB_RECURSE _sources CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "x2/src/${unit}/*.c")
        list(SORT _sources)
        if(NOT _sources)
            return()
        endif()
        add_library(zohar_x2_${unit} STATIC ${_sources})
        target_link_libraries(zohar_x2_${unit} PRIVATE zohar_x2_flags)
        target_include_directories(zohar_x2_${unit} PRIVATE x2/src/${unit} x2/src/main)
        if(overlay)
            # An overlay's writable data lives in its own sections so that a load can reset it.
            target_compile_definitions(zohar_x2_${unit} PRIVATE X2_OVERLAY=${overlay})
            target_compile_options(zohar_x2_${unit} PRIVATE
                "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/x2/include/x2_overlay_sections.h\"")
        endif()
    endfunction()

    # Code written for the port.
    add_library(zohar_x2_port STATIC x2/port/x2_overlay.c x2/port/x2_files.c x2/port/x2_frame.c x2/port/x2_module.c x2/port/x2_pending.c x2/port/x2_font.c x2/port/x2_picture.c x2/port/x2_text.c x2/port/x2_models.c x2/port/x2_nml.c x2/port/x2_sb_ref.c x2/port/x2_autosave.c x2/port/x2_quick_heal.c x2/port/x2_save_picture.c x2/port/x2_draw.c x2/port/x2_symbols.c x2/port/x2_sound.c x2/port/x2_sound_bank.c x2/port/x2_sound_seq.c x2/port/x2_sound_adx.c x2/port/x2_movie.c x2/port/x2_effect.c
    x2/port/x2_boot.c x2/port/x2_options.c x2/port/x2_release.c x2/port/x2_debug_tools.c x2/port/x2_run_report.c x2/port/x2_scene_report.c
    x2/port/x2_debug_content.c x2/port/x2_debug_data.c x2/port/x2_debug_actions.c x2/port/x2_debug_panels.c x2/port/x2_debug_world.c x2/port/x2_debug_world_map.c x2/port/x2_debug_world_stage.c x2/port/x2_debug_places.c x2/port/x2_debug_tester2.c x2/port/x2_freecam.c x2/port/x2_pick.c
    x2/port/x2_script_debug.c x2/port/x2_script_flags.c x2/port/x2_detectors.c x2/port/x2_detector_hooks.c
    x2/port/x2_battle_report.c x2/port/x2_battle_tools.c x2/port/x2_battle_pilot.c x2/port/x2_effect_probe.c x2/port/x2_sound_probe.c x2/port/x2_debug_tester.c
    x2/port/x2_step_audit.c x2/port/x2_achievements.c)
    target_sources(zohar_x2_port PRIVATE x2/port/x2_minimap.c x2/port/x2_cheats_state.c x2/port/x2_cheats.c)
    target_include_directories(zohar_x2_port PUBLIC x2/include)
    target_link_libraries(zohar_x2_port PRIVATE zohar_x2_flags zohar_warnings)
    # The module's descriptor names the game's converter.
    target_link_libraries(zohar_x2_port PUBLIC zohar_x2_convert)
    # Its saves and those of Episode I, which it reads (engine/zgs_saves.h).
    target_link_libraries(zohar_x2_port PUBLIC zohar_x2_saves)

    zohar_x2_unit(main 0)
    zohar_x2_unit(ov01 1)
    zohar_x2_unit(ov02 2)
    foreach(_unit main ov01 ov02)
        if(TARGET zohar_x2_${_unit})
            target_link_libraries(zohar_x2_${_unit} PUBLIC zohar_x2_port)
        endif()
    endforeach()
endif()

# ---- Episode III game code -----------------------------------------------
# Game code is compiled with Clang only.
if(CMAKE_C_COMPILER_ID MATCHES "Clang")
    add_library(zohar_x3_flags INTERFACE)
    target_compile_options(zohar_x3_flags INTERFACE
        -std=gnu17 -fno-strict-aliasing -fwrapv -fsigned-char -ftrivial-auto-var-init=zero
        -Wno-everything
        -Werror=int-to-pointer-cast -Werror=pointer-to-int-cast -Werror=void-pointer-to-int-cast
        -Werror=int-conversion -Werror=incompatible-pointer-types
        -Werror=implicit-function-declaration -Werror=implicit-int -Werror=return-type
        -Werror=excess-initializers -Werror=many-braces-around-scalar-init
        # Older versions of Clang count a lost const among the incompatible pointer types.
        -Wno-incompatible-pointer-types-discards-qualifiers)
    target_compile_options(zohar_x3_flags INTERFACE "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/x3/include/x3_port.h\"")
    target_include_directories(zohar_x3_flags INTERFACE x3/include)
    target_link_libraries(zohar_x3_flags INTERFACE zohar_base zohar_engine_support zohar_fp_strict zohar_console_casts
        zohar_float_trap)

    # One static library per unit of the original: the main program and the three overlays.
    function(zohar_x3_unit unit overlay)
        file(GLOB_RECURSE _sources CONFIGURE_DEPENDS RELATIVE "${CMAKE_CURRENT_SOURCE_DIR}" "x3/src/${unit}/*.c")
        list(SORT _sources)
        if(NOT _sources)
            return()
        endif()
        add_library(zohar_x3_${unit} STATIC ${_sources})
        target_link_libraries(zohar_x3_${unit} PRIVATE zohar_x3_flags)
        target_include_directories(zohar_x3_${unit} PRIVATE x3/src/${unit} x3/src/main)
        if(overlay)
            # An overlay's writable data lives in its own sections so that a load can reset it.
            target_compile_definitions(zohar_x3_${unit} PRIVATE X3_OVERLAY=${overlay})
            target_compile_options(zohar_x3_${unit} PRIVATE
                "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/x3/include/x3_overlay_sections.h\"")
        endif()
    endfunction()

    # Code written for the port.
    add_library(zohar_x3_port STATIC x3/port/x3_achievements.c x3/port/x3_autosave.c x3/port/x3_quick_heal.c x3/port/x3_balloon.c x3/port/x3_boot.c
        x3/port/x3_debug_content.c x3/port/x3_detector_hooks.c x3/port/x3_detectors.c x3/port/x3_script_debug.c x3/port/x3_script_flags.c x3/port/x3_draw.c x3/port/x3_effect.c
        x3/port/x3_files.c x3/port/x3_flare.c x3/port/x3_font.c x3/port/x3_frame.c x3/port/x3_gs_page.c x3/port/x3_last_save.c
        x3/port/x3_memory.c x3/port/x3_models.c x3/port/x3_module.c x3/port/x3_movie.c x3/port/x3_nj_draw.c
        x3/port/x3_nml.c x3/port/x3_options.c x3/port/x3_options_tabs.c x3/port/x3_overlay.c x3/port/x3_page.c x3/port/x3_picture.c
        x3/port/x3_png.c x3/port/x3_release.c x3/port/x3_run_report.c x3/port/x3_save_picture.c
        x3/port/x3_sb_ref.c x3/port/x3_scene_report.c x3/port/x3_shard.c
        x3/port/x3_sound_adx.c x3/port/x3_sound_bank.c x3/port/x3_sound.c x3/port/x3_sound_probe.c
        x3/port/x3_sound_seq.c x3/port/x3_step_audit.c x3/port/x3_symbols.c x3/port/x3_text.c x3/port/x3_ui2d.c
        x3/port/x3_pending.c
        x3/port/x3_debug_tools.c x3/port/x3_debug_data.c x3/port/x3_debug_places.c x3/port/x3_debug_actions.c
        x3/port/x3_debug_panels.c x3/port/x3_debug_tester.c x3/port/x3_debug_world.c x3/port/x3_freecam.c x3/port/x3_pick.c
        x3/port/x3_battle_report.c x3/port/x3_battle_pilot.c x3/port/x3_battle_tools.c x3/port/x3_effect_probe.c)
    target_sources(zohar_x3_port PRIVATE x3/port/x3_minimap.c x3/port/x3_cheats_state.c x3/port/x3_cheats.c)
    target_include_directories(zohar_x3_port PUBLIC x3/include)
    target_link_libraries(zohar_x3_port PRIVATE zohar_x3_flags zohar_warnings)
    # The module's descriptor names the game's converter.
    target_link_libraries(zohar_x3_port PUBLIC zohar_x3_convert)
    # Its saves and those of Episode II, which it reads (engine/zgs_saves.h).
    target_link_libraries(zohar_x3_port PUBLIC zohar_x3_saves)

    zohar_x3_unit(main 0)
    zohar_x3_unit(ov01 1)
    zohar_x3_unit(ov02 2)
    zohar_x3_unit(ov04 4)
    foreach(_unit main ov01 ov02 ov04)
        if(TARGET zohar_x3_${_unit})
            target_link_libraries(zohar_x3_${_unit} PUBLIC zohar_x3_port)
        endif()
    endforeach()
endif()
