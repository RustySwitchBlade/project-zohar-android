# The launcher's conversion driven from the command line (--launcher-open convert=DISC), in hidden
# runs on small folders written here: a file that is not a disc, a disc of no game the program
# has, packed files that cannot be read, discs of Episode II and Episode III without the game's archives, those discs given to
# Episode I's section, and render packs asked for games without data. Each run must end with an
# error status, say why in the log and leave no pack. Last the main screen is drawn with
# no data. Needs -DPROGRAM=<zohar> -DOUT=<folder>.
set(ENV{SDL_AUDIODRIVER} dummy)
set(_root "${OUT}/launcher_convert")
file(REMOVE_RECURSE "${_root}")

# A folder disc whose boot program is NAME, without the game's archives.
function(folder_disc dir name)
    file(WRITE "${dir}/SYSTEM.CNF" "BOOT2 = cdrom0:\\${name};1\r\n")
    file(WRITE "${dir}/${name}" "a boot program")
endfunction()
folder_disc("${_root}/discs/other_game" "SLUS_999.99")
folder_disc("${_root}/discs/x2_disc2" "SLUS_211.33")
folder_disc("${_root}/discs/x3_disc2" "SLUS_214.17")
file(WRITE "${_root}/discs/not_a_disc.iso" "not a disc image")
string(ASCII 80 75 3 4 _zip)
file(WRITE "${_root}/discs/packed.zip" "${_zip} the first part of a file of 7 GB, and no more of it")
string(ASCII 82 97 114 33 26 7 _rar)
file(WRITE "${_root}/discs/packed.rar" "${_rar} a disc image may be inside")

# launcher(NAME OPEN): one hidden run of the launcher with --launcher-open OPEN on a data folder of
# its own, its log in _log and its exit status in _result.
function(launcher name open)
    set(_data "${_root}/${name}")
    file(MAKE_DIRECTORY "${_data}/config")
    file(WRITE "${_data}/config/settings.toml" "ui.language = \"en\"\n")
    execute_process(COMMAND "${PROGRAM}" --data-dir "${_data}" --hidden --launcher-open "${open}" ${ARGN}
                    OUTPUT_VARIABLE _out ERROR_VARIABLE _out RESULT_VARIABLE _status TIMEOUT 300)
    file(WRITE "${_data}/log.txt" "${_out}")
    set(_log "${_out}" PARENT_SCOPE)
    set(_result "${_status}" PARENT_SCOPE)
endfunction()

# refused(NAME OPEN TEXT): the run ends with an error, its log holds TEXT and no pack was written.
function(refused name open text)
    launcher(${name} "${open}")
    if(_result EQUAL 0)
        message(FATAL_ERROR "${name}: the launcher ended without an error; log in ${_root}/${name}/log.txt")
    endif()
    string(FIND "${_log}" "${text}" _at)
    if(_at LESS 0)
        message(FATAL_ERROR "${name}: the log does not say '${text}'; log in ${_root}/${name}/log.txt")
    endif()
    file(GLOB_RECURSE _packs "${_root}/${name}/data/*.zpk" "${_root}/${name}/data/*.part")
    if(_packs)
        message(FATAL_ERROR "${name}: packs were written: ${_packs}")
    endif()
endfunction()

refused(not_a_disc "convert=${_root}/discs/not_a_disc.iso" "This file is not a disc image the program can read.")
refused(packed_part "convert=${_root}/discs/packed.zip" "The file with the disc is damaged or not complete.")
refused(packed_rar "convert=${_root}/discs/packed.rar" "The disc image in this packed file cannot be read here.")
refused(other_game "convert=${_root}/discs/other_game" "This disc is not from a game the program knows.")
refused(incomplete "convert=${_root}/discs/x2_disc2"
        "This is Disc 2 of this game, but some files are missing or cannot be read")
refused(wrong_game "game=x1,convert=${_root}/discs/x2_disc2"
        "This is Disc 2 of Episode II. Convert it in the Episode II section.")
refused(render_without_data "render=x2" "The graphics could not be prepared:")
refused(x3_incomplete "convert=${_root}/discs/x3_disc2"
        "This is Disc 2 of this game, but some files are missing or cannot be read")
refused(x3_wrong_game "game=x1,convert=${_root}/discs/x3_disc2"
        "This is Disc 2 of Episode III. Convert it in the Episode III section.")
refused(x3_render_without_data "render=x3" "The graphics could not be prepared:")

# The main screen without any data: every game is greyed.
launcher(page "" --launcher-frames 30 --capture "${_root}/page/page.png")
if(NOT _result EQUAL 0 OR NOT EXISTS "${_root}/page/page.png")
    message(FATAL_ERROR "the main screen was not drawn (${_result}); log in ${_root}/page/log.txt")
endif()
