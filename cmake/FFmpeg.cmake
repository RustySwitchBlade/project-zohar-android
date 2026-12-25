# The movie decoding library: prebuilt shared libraries from tools/build/build_ffmpeg.sh.
# Defines the imported target zohar_ffmpeg and ZOHAR_HAVE_FFMPEG when the build is present. The
# build is looked for in the download cache (ZOHAR_DEP_CACHE, cmake/Dependencies.cmake). For Android
# android/build_ffmpeg.sh makes it.
set(_ffmpeg_tag n9.0.2)
# The name of the component set of tools/build/build_ffmpeg.sh (FFMPEG_COMPONENTS).
set(_ffmpeg_components c2)
string(TOLOWER "${CMAKE_SYSTEM_NAME}" _ffmpeg_system)
set(_ffmpeg_dir "${ZOHAR_DEP_CACHE}/ffmpeg-${_ffmpeg_tag}-${_ffmpeg_components}-${_ffmpeg_system}-${CMAKE_SYSTEM_PROCESSOR}")
set(ZOHAR_HAVE_FFMPEG OFF)
# Looked for again at every configure, so that another cache folder takes effect, and so that no path stays
# behind when the library is gone: the scripts that make the Android package read it.
foreach(_lib avformat avcodec swresample avutil)
    unset(_ffmpeg_${_lib} CACHE)
endforeach()
if(EXISTS "${_ffmpeg_dir}/.complete")
    add_library(zohar_ffmpeg INTERFACE)
    target_include_directories(zohar_ffmpeg SYSTEM INTERFACE "${_ffmpeg_dir}/include")
    foreach(_lib avformat avcodec swresample avutil)
        # On Windows the program links the import library: NAME.lib, which FFmpeg's install
        # puts in bin when the toolchain has a dlltool, else libNAME.dll.a in lib, which the
        # linker takes as well.
        find_library(_ffmpeg_${_lib} NAMES ${_lib} lib${_lib}.dll.a
            PATHS "${_ffmpeg_dir}/lib" "${_ffmpeg_dir}/bin" NO_DEFAULT_PATH
            NO_CMAKE_FIND_ROOT_PATH REQUIRED) # the NDK's toolchain file looks inside the NDK only
        target_link_libraries(zohar_ffmpeg INTERFACE "${_ffmpeg_${_lib}}")
    endforeach()
    set(ZOHAR_FFMPEG_LIBRARY_DIR "${_ffmpeg_dir}/lib")
    # Windows keeps the libraries themselves in bin, beside their import libraries' folder.
    set(ZOHAR_FFMPEG_RUNTIME_DIRS "${_ffmpeg_dir}/lib" "${_ffmpeg_dir}/bin")
    if(WIN32)
        # Windows finds a library beside the program or on the search path, and has no run
        # path: the libraries are copied beside every program of the build tree that links
        # them (zohar_ffmpeg_copy_dlls), and the archive puts them beside the program.
        file(GLOB ZOHAR_FFMPEG_DLLS "${_ffmpeg_dir}/bin/*.dll")
    endif()
    set(ZOHAR_HAVE_FFMPEG ON)
    message(STATUS "zohar: movie decoding library found in ${_ffmpeg_dir}")
else()
    set(_ffmpeg_script tools/build/build_ffmpeg.sh)
    if(ANDROID)
        set(_ffmpeg_script android/build_ffmpeg.sh)
    endif()
    message(STATUS "zohar: movie decoding library not built (run ${_ffmpeg_script}). Movies are disabled in this build")
endif()

# On Windows, copies the movie decoding libraries beside every program of the calling folder
# after each link of it, so that the program, the tools and the tests start from where they are
# built. Elsewhere the run path that CMake records finds them, and this does nothing. A folder
# that makes programs calls it once, deferred to the end of its list:
#   cmake_language(DEFER CALL zohar_ffmpeg_copy_dlls)
function(zohar_ffmpeg_copy_dlls)
    if(NOT (WIN32 AND ZOHAR_HAVE_FFMPEG AND ZOHAR_FFMPEG_DLLS))
        return()
    endif()
    get_property(_targets DIRECTORY PROPERTY BUILDSYSTEM_TARGETS)
    foreach(_target IN LISTS _targets)
        get_target_property(_type ${_target} TYPE)
        if(_type STREQUAL "EXECUTABLE")
            add_custom_command(TARGET ${_target} POST_BUILD
                COMMAND ${CMAKE_COMMAND} -E copy_if_different ${ZOHAR_FFMPEG_DLLS} "$<TARGET_FILE_DIR:${_target}>"
                VERBATIM)
        endif()
    endforeach()
endfunction()
