# The base: infrastructure and services behind C interfaces.

# Shader sources are embedded as string constants.
set(ZOHAR_SHADER_SOURCES)
foreach(shader area bounce cinema contact draw lighting present picture shadow shadow_receiver shadow_tiles views soft_float vstage_vertices vstage_triangles vstage_integer vstage_native reflect)
    set(_in "${CMAKE_CURRENT_SOURCE_DIR}/render/gpu/shaders/${shader}.wgsl")
    set(_out "${CMAKE_CURRENT_BINARY_DIR}/shaders/${shader}.wgsl.cpp")
    add_custom_command(OUTPUT "${_out}"
        COMMAND ${CMAKE_COMMAND} -DINPUT=${_in} -DOUTPUT=${_out} -DNAME=zr_gpu_shader_${shader}
                -P "${PROJECT_SOURCE_DIR}/cmake/EmbedText.cmake"
        DEPENDS "${_in}" "${PROJECT_SOURCE_DIR}/cmake/EmbedText.cmake"
        VERBATIM)
    list(APPEND ZOHAR_SHADER_SOURCES "${_out}")
endforeach()

add_library(zohar_base STATIC
    infra/log/zlog.cpp
    infra/cfg/zcfg.cpp
    infra/cfg/zsettings.cpp
    infra/cfg/zsettings_page.cpp
    infra/str/zstr.cpp
    infra/platform/zp.cpp
    infra/platform/zp_pace.cpp
    services/disc/zd.cpp
    services/disc/zd_compressed.cpp
    services/disc/zd_packed.cpp
    services/fs/zpk.cpp
    services/fs/zfs.cpp
    services/mod/zmod.cpp
    services/mod/zmod_text.cpp
    services/mod/zmod_tables.cpp
    services/input/zi.cpp
    services/save/zsv.cpp
    services/save/zsv_card.cpp
    services/save/zsv_transfer.cpp
    services/save/zsv_lzari.cpp
    services/save/zsv_picture.cpp
    services/video/zv.cpp
    services/video/zv_convert.cpp
    services/video/zv_pss.cpp
    services/video/zv_pss_reader.cpp
    services/video/zv_sfd.cpp
    services/video/zv_sound.cpp
    services/video/zv_export.cpp
    render/gpu/zr_gpu.cpp
    render/gpu/zr_gpu_styled.cpp
    render/gpu/zr_wgsl_handles.cpp
    render/services/zr_contact.cpp
    render/services/zr_effects.cpp
    render/services/zr_frame.cpp
    render/services/zr_dds.cpp
    render/services/zr_levels.cpp
    render/services/zr_replace.cpp
    render/services/zr_bounce.cpp
    render/services/zr_cinema.cpp
    render/services/zr_picture.cpp
    render/services/zr_reflect.cpp
    render/services/zr_scene.cpp
    render/services/zr_scene_history.cpp
    render/services/zr_step_scan.cpp
    render/services/zr_vstage.cpp
    render/services/zr_views.cpp
    runtime/zmem.cpp
    audio/za_voice_bank.cpp
    audio/za_reverb.cpp
    audio/za_stretch.cpp
    audio/za_dev.cpp
    runtime/zrt.cpp
    runtime/zrt_float_trap.cpp
    runtime/zstep.cpp
    runtime/zrt_watchdog.cpp
    script/zbc.cpp
    infra/dbg/zdbg_overlay.cpp
    infra/ui/zui.cpp
    infra/dbg/zdbg_ui.cpp
    infra/dbg/zdbg_registry.cpp
    infra/dbg/zdbg_cheats.cpp
    infra/dbg/zdbg_console.cpp
    infra/dbg/zdbg_script_panels.cpp
    infra/dbg/zdbg_problems.cpp
    infra/dbg/zdbg_log_panel.cpp
    infra/dbg/zdbg_stand_in.cpp
    infra/dbg/zreport.cpp
    infra/dbg/zdbg_detectors.cpp
    infra/dbg/zdbg_world.cpp
    infra/dbg/zdbg_freecam.cpp
    infra/dbg/zdbg_pick.cpp
    infra/dbg/zdbg_render_views.cpp
    ${ZOHAR_SHADER_SOURCES}
)
target_include_directories(zohar_base PUBLIC include PRIVATE infra/platform)
# The runtime (the console's float conversions, the frame clock) and the script machine compute
# what the game state reads: no fused multiply-add there (zohar_fp_strict). The vertex stage of
# the scene renderer is the reference that every platform must reproduce bit for bit, and the
# game reads its pixels back: zr_scene.cpp computes the vertices and zr_frame.cpp converts them
# for the device, so both are strict too, and so is zr_scene_history.cpp, whose products of the
# frame before are compared with zr_scene.cpp's. zr_effects.cpp projects the game's world effects
# in the game's own arithmetic, strict for the same reason. The rest of the base computes only what
# is shown or heard (movie pictures, the mix of the output), or no float values at all.
get_target_property(_fp_strict_options zohar_fp_strict INTERFACE_COMPILE_OPTIONS)
set_source_files_properties(runtime/zrt.cpp runtime/zmem.cpp script/zbc.cpp render/services/zr_scene.cpp
    render/services/zr_scene_history.cpp render/services/zr_frame.cpp render/services/zr_vstage.cpp
    render/services/zr_effects.cpp render/services/zr_levels.cpp PROPERTIES COMPILE_OPTIONS "${_fp_strict_options}")
target_link_libraries(zohar_base PRIVATE zohar_warnings zohar_stb zohar_toml zohar_xxhash zohar_zstd zohar_lz4 zohar_chdr chdr-lzma zohar_wgpu zohar_imgui zohar_rmlui zohar_smaa SDL3::SDL3)

# The compiled shaders are kept between two starts (zr_vk_cache.h): the call with which the graphics library
# finds the driver goes through that file.
if(ANDROID)
    target_sources(zohar_base PRIVATE render/gpu/zr_vk_cache.cpp infra/platform/zp_perf_hint.cpp)
    target_link_options(zohar_base INTERFACE -Wl,--wrap=dlsym)
endif()

# Movie decoding uses the separately built shared libraries when they are present.
if(ZOHAR_HAVE_FFMPEG)
    target_compile_definitions(zohar_base PRIVATE ZOHAR_HAVE_FFMPEG)
    target_link_libraries(zohar_base PUBLIC zohar_ffmpeg)
    # Programs of the build tree find the libraries through the run path that CMake records
    # for every shared library linked by its full path. The installed programs get the run
    # path of the release archive instead (cmake/Package.cmake).
endif()

# Persistent DXIL bytecode cache store (unit-tested on all platforms; wrapped into a lightweight
# dxcompiler.dll proxy DLL on Windows so D3D12 skips redundant DXC compilation on relaunch).
add_library(zohar_dxc_cache_store STATIC render/gpu/zr_dxc_cache_store.cpp)
target_include_directories(zohar_dxc_cache_store PUBLIC render/gpu)
target_link_libraries(zohar_dxc_cache_store PRIVATE zohar_xxhash zohar_warnings)

if(WIN32)
    add_library(zohar_dxc_cache SHARED render/gpu/zr_dxc_cache_dll.cpp)
    set_target_properties(zohar_dxc_cache PROPERTIES
        PREFIX ""
        OUTPUT_NAME zohar-dxc-cache)
    target_include_directories(zohar_dxc_cache SYSTEM PRIVATE "${ZOHAR_DXC_INCLUDE_DIR}")
    target_link_libraries(zohar_dxc_cache PRIVATE zohar_dxc_cache_store zohar_warnings ole32)
endif()
