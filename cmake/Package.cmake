# The portable release archive: install rules of the files a player gets, and the target
# zohar_archive that installs them into a folder and packs the folder (cmake/PackageArchive.cmake).
#
# The archive holds the program, the converter a player runs on their own disc, the project data
# pack of each game, the interface language files, the shared libraries that are not part of the
# operating system, the project's license, the license texts of every third-party component
# (licenses/) and README.txt. It never holds game data: the player converts their own disc.
#
#   zohar-<version>-<system>-<processor>/
#       zohar, zconv, zmod      the program, the converter and the modding tool (.exe on Windows)
#       x1.project.zpk          the game text tables of each game, made by the build
#       x2.project.zpk
#       x3.project.zpk
#       lang/                   interface language files
#       ui/                     the launcher's main screen: its document, style sheet and fonts
#       lib/                    shared libraries (beside the program on Windows)
#       LICENSE.txt, README.txt
#       licenses/               one folder per third-party component, and its index README.md

set(ZOHAR_PACKAGE_COMPONENT zohar_release)

string(TOLOWER "${CMAKE_SYSTEM_NAME}" _package_system)
if(_package_system STREQUAL "darwin")
    set(_package_system macos)
endif()
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR}" _package_cpu)
if(_package_cpu MATCHES "^(amd64|x64)$")
    set(_package_cpu x86_64)
elseif(_package_cpu STREQUAL "aarch64")
    set(_package_cpu arm64)
endif()
set(ZOHAR_PACKAGE_NAME "zohar-${PROJECT_VERSION}-${_package_system}-${_package_cpu}")
if(WIN32)
    set(ZOHAR_PACKAGE_FORMAT zip)
else()
    set(ZOHAR_PACKAGE_FORMAT tar.gz)
endif()
set(ZOHAR_PACKAGE_DIR "${CMAKE_BINARY_DIR}/package")
set(ZOHAR_PACKAGE_FILE "${ZOHAR_PACKAGE_DIR}/${ZOHAR_PACKAGE_NAME}.${ZOHAR_PACKAGE_FORMAT}")

# Shared libraries go to lib/ and the programs find them through a run path relative to their
# own folder. Windows looks for them beside the program.
if(WIN32)
    set(_package_lib_dir .)
elseif(APPLE)
    set(_package_lib_dir lib)
    set_target_properties(zohar zconv zmod PROPERTIES INSTALL_RPATH "@executable_path/lib")
else()
    set(_package_lib_dir lib)
    set_target_properties(zohar zconv zmod PROPERTIES INSTALL_RPATH "$ORIGIN/lib")
endif()

# On Windows the programs load no library of their own beside the movie decoding library and the
# shader compiler of Direct3D 12 (SDL and the graphics library are linked in), and the search for
# what they load runs through the system's own libraries until one is missing. The archive takes
# the movie decoding libraries by the list the build has of them (cmake/FFmpeg.cmake) and the
# shader compiler from cmake/Dependencies.cmake instead.
if(WIN32)
    install(TARGETS zohar_achievements zohar_dxc_cache RUNTIME DESTINATION . COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
    install(TARGETS zohar zconv zmod RUNTIME DESTINATION . COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
    if(ZOHAR_FFMPEG_DLLS)
        install(FILES ${ZOHAR_FFMPEG_DLLS} DESTINATION ${_package_lib_dir} COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
    endif()
    install(FILES "${ZOHAR_DXC_DLL}" DESTINATION . COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
else()
    # The achievements module beside the program, where the program looks for it (achievements_module.cpp).
    install(TARGETS zohar_achievements LIBRARY DESTINATION . COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
    install(TARGETS zohar zconv zmod
        RUNTIME_DEPENDENCY_SET zohar_release_libraries
        RUNTIME DESTINATION . COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
endif()

# The libraries that every system of the platform has stay out of the archive. Everything else
# that the programs load is copied: the movie decoding library, and SDL when the build uses a
# shared SDL from outside the system folders.
set(_package_system_libraries
    "^/lib/" "^/lib32/" "^/lib64/" "^/usr/lib/" "^/usr/lib32/" "^/usr/lib64/" "^/System/"
    ".*[Ww][Ii][Nn][Dd][Oo][Ww][Ss]/[Ss][Yy][Ss][Tt][Ee][Mm]32/.*"
    ".*[Ww][Ii][Nn][Dd][Oo][Ww][Ss]/[Ss][Yy][Ss][Ww][Oo][Ww]64/.*")
set(_package_search_dirs "")
if(ZOHAR_HAVE_FFMPEG)
    # The libraries themselves: lib on Linux and macOS, bin on Windows (tools/build/build_ffmpeg.sh).
    list(APPEND _package_search_dirs ${ZOHAR_FFMPEG_RUNTIME_DIRS})
endif()
# Windows programs built for the MSVC runtime load vcruntime140.dll, vcruntime140_1.dll and
# msvcp140.dll, which only a machine with the Visual C++ Redistributable has (the universal C
# runtime, ucrtbase.dll and the api-ms-win-crt-* sets, is part of Windows 10 and later). The
# archive does not carry them, and README.txt names the Redistributable as a requirement.
# Linking the runtime into the programs is not possible while the pinned wgpu-native binary is
# built for the runtime's DLLs (its own wgpu_native.dll imports VCRUNTIME140.dll), because one
# program must not mix the two kinds of runtime.
if(NOT WIN32)
    install(RUNTIME_DEPENDENCY_SET zohar_release_libraries
        DESTINATION ${_package_lib_dir} COMPONENT ${ZOHAR_PACKAGE_COMPONENT}
        PRE_EXCLUDE_REGEXES "^[Aa][Pp][Ii]-[Mm][Ss]-.*" "^[Ee][Xx][Tt]-[Mm][Ss]-.*"
        POST_EXCLUDE_REGEXES ${_package_system_libraries}
        DIRECTORIES ${_package_search_dirs})
endif()

if(APPLE)
    # Changing the run path and stripping break the signature that the linker gives every
    # program on ARM64, and the system then refuses to start it. The installed files get a
    # local signature again. It names no one and needs no certificate.
    install(CODE [[
        file(GLOB _signed "${CMAKE_INSTALL_PREFIX}/zohar" "${CMAKE_INSTALL_PREFIX}/zconv" "${CMAKE_INSTALL_PREFIX}/zmod"
             "${CMAKE_INSTALL_PREFIX}/lib/*.dylib" "${CMAKE_INSTALL_PREFIX}/zohar-achievements.dylib")
        foreach(_file IN LISTS _signed)
            execute_process(COMMAND codesign --force --sign - "${_file}" RESULT_VARIABLE _result)
            if(NOT _result EQUAL 0)
                message(FATAL_ERROR "codesign failed on ${_file}")
            endif()
        endforeach()
    ]] COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
endif()

# The project data pack of each game, made beside the program by app/CMakeLists.txt.
get_target_property(_package_program_dir zohar BINARY_DIR)
foreach(_game x1 x2 x3)
    if(TARGET zohar_${_game}_project_pack)
        install(FILES "${_package_program_dir}/${_game}.project.zpk" DESTINATION .
                COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
    endif()
endforeach()

install(DIRECTORY "${PROJECT_SOURCE_DIR}/app/lang/" DESTINATION lang COMPONENT ${ZOHAR_PACKAGE_COMPONENT}
    FILES_MATCHING PATTERN "*.toml")
install(DIRECTORY "${PROJECT_SOURCE_DIR}/app/ui/" DESTINATION ui COMPONENT ${ZOHAR_PACKAGE_COMPONENT}
    FILES_MATCHING PATTERN "*.rml" PATTERN "*.rcss" PATTERN "*.ttf" PATTERN "*.wav")

install(FILES "${PROJECT_SOURCE_DIR}/LICENSE" DESTINATION . RENAME LICENSE.txt COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
configure_file("${PROJECT_SOURCE_DIR}/app/package/README.txt.in" "${CMAKE_BINARY_DIR}/package-files/README.txt" @ONLY)
install(FILES "${CMAKE_BINARY_DIR}/package-files/README.txt" DESTINATION . COMPONENT ${ZOHAR_PACKAGE_COMPONENT})

# Every component folder of licenses/ with its license and notice texts, and the index.
file(GLOB _package_components LIST_DIRECTORIES true "${PROJECT_SOURCE_DIR}/licenses/*")
foreach(_component IN LISTS _package_components)
    get_filename_component(_name "${_component}" NAME)
    if(IS_DIRECTORY "${_component}" AND NOT _name STREQUAL "_cache")
        install(DIRECTORY "${_component}" DESTINATION licenses COMPONENT ${ZOHAR_PACKAGE_COMPONENT})
    endif()
endforeach()
install(FILES "${PROJECT_SOURCE_DIR}/licenses/README.md" DESTINATION licenses COMPONENT ${ZOHAR_PACKAGE_COMPONENT})

# zohar_archive: the archive of this build in build/<preset>/package/.
set(ZOHAR_PACKAGE_STRIP ON)
if(MSVC OR NOT CMAKE_STRIP)
    set(ZOHAR_PACKAGE_STRIP OFF)
endif()
add_custom_target(zohar_archive
    COMMAND ${CMAKE_COMMAND} -DBUILD_DIR=${CMAKE_BINARY_DIR} -DOUT_DIR=${ZOHAR_PACKAGE_DIR}
            -DNAME=${ZOHAR_PACKAGE_NAME} -DFORMAT=${ZOHAR_PACKAGE_FORMAT} -DCOMPONENT=${ZOHAR_PACKAGE_COMPONENT}
            -DSTRIP=${ZOHAR_PACKAGE_STRIP} -P ${PROJECT_SOURCE_DIR}/cmake/PackageArchive.cmake
    COMMENT "Writing the release archive ${ZOHAR_PACKAGE_FILE}"
    USES_TERMINAL VERBATIM)
add_dependencies(zohar_archive zohar zconv zmod)
foreach(_game x1 x2 x3)
    if(TARGET zohar_${_game}_project_pack)
        add_dependencies(zohar_archive zohar_${_game}_project_pack)
    endif()
endforeach()
