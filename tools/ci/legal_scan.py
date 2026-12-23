#!/usr/bin/env python3
"""Legal scans of the repository and of built programs.

  legal_scan.py source [root]      scans the tracked source tree
  legal_scan.py binary [--text <folder>]... <file>...   scans built executables
  legal_scan.py archive [--repo <root>] [--text <folder>]... [--forbid-path <folder>]...
                [--list] [--expect-movies] <archive or folder>   checks a release archive

The source scan fails on:
  - files that are disc data by their first bytes (packed game files, console
    executables, program streams, console image formats, disc images)
  - headers and call prefixes of the console's development kit
  - assembly source files
It also reports the number of inline assembly statements. That number does not
fail the scan.

The binary scan fails on title, publisher and character names inside the program, on
imports of network functions and libraries (the achievements module may need any, and the
program zohar.exe WinHTTP for its opt-in update check) and, with --text, on any string of the game text tables in
the folder that the program holds as a whole string of its own (the text
lives in the project data pack, not in the program). Strings shorter than six bytes or
with fewer than three letters are not looked for, they match words of the code by chance.

The archive check unpacks a release archive (.zip, .tar.gz or an unpacked folder) into a
temporary folder and runs every check of the release checklist that a program can run, each
with its own result line: the files are only those a release holds (programs, their shared
libraries, project data packs, language files, the launcher's interface documents and fonts,
license texts and the player's README), no
file is disc data or converted from a disc (known first bytes, packs other than the project
data pack, pictures, sounds, movies, saves and recordings), no development kit name, no
title, publisher or character name and no emulator name in any file or file name (the
project data packs are exempt: they hold the game text tables), no network import beyond those, the
license texts of every component of the repository's licenses/ (with --repo, byte for
byte), every shared library belongs to a listed component, every library a program needs is
in the archive or part of the system, run paths are relative to the program, and no file
names a folder of the build machine (--repo, --forbid-path). With --expect-movies the
archive must hold the movie decoding libraries (avformat, avcodec, avutil and swresample, in
the system's naming: libavcodec.so.N, libavcodec.N.dylib or avcodec-N.dll) and a program
must need each of them, as every release does.

The words searched for are stored here in a shifted form so that this script
does not trip its own scan and no such name sits in the repository in clear.
"""
import os
import re
import struct
import subprocess
import sys
import tarfile
import tempfile
import zipfile


def unshift(text):
    return "".join(chr(ord(c) - 1) for c in text)


# Names that must not appear in a released program (stored shifted by one).
DENY_NAMES = [unshift(w) for w in ("yfoptbhb", "obndp", "npopmjuitpgu", "npopmjui!tpgu", "tpoz!dpnqvufs", "lpt.npt")]
# Short marks that must not appear either (stored shifted by one). A short name can occur by
# chance in binary data, so it only counts as a word inside a run of printable characters.
DENY_SHORT_NAMES = [unshift(w) for w in ("qt3", "qtuxp")]
DENY_LONG_MARKS = [unshift(w) for w in ("qmbztubujpo",)]
# Prefixes and headers of the development kit, and the call prefixes of the sound and movie
# middleware that Episodes II and III were linked with (stored shifted by one).
SDK_CALL = re.compile(r"\b(" + "|".join(unshift(w) for w in (
    "tdf", "Tdf", "TDF`", "lpshFwbh", "BEYU`", "BEYG`", "BEYN`", "BEYC`", "nxQmz", "nxTge", "NXTGE",
    "toeg", "TOEG`", "tpvoeJpq", "jogmbuf",
)) + r")[A-Z_][A-Za-z0-9_]*")
SDK_HEADERS = [unshift(w) for w in (
    "fflfsofm/i", "mjchsbqi/i", "mjcewq/i", "mjcqbe/i", "mjcdewe/i", "tjgsqd/i", "tjgefw/i", "mjcnd/i",
    "mjctes/i", "mjcjqv/i", "mjcnqfh/i", "mjcqd/i", "mjcwv1/i", "mjchq/i", "fftsfht/i", "mjcqlu/i",
)]
NETWORK_IMPORTS = {
    "socket", "connect", "bind", "listen", "accept", "getaddrinfo", "gethostbyname", "recvfrom", "sendto",
    "WSAStartup", "curl_easy_init", "SSL_connect",
}
# First bytes of files that can only come from a disc or a console.
MAGIC = [
    (b"ARX\x00", "packed game file"),
    (b"\x7fELF\x01\x01\x01\x00\x00\x00\x00\x00\x00\x00\x00\x00\x02\x00\x08\x00", "console executable"),
    (b"\x00\x00\x01\xba", "program stream"),
    (b"TIM2", "console image"),
    (b"FPK\x00", "motion pack"),
    (b"MComprHD", "compressed disc image"),
    (b"CISO", "compressed disc image"),
    (b"ZISO", "compressed disc image"),
]
ASSEMBLY_EXT = (".s", ".S", ".asm", ".vsm", ".dsm")
INLINE_ASM = re.compile(r"\b(__asm__|__asm|asm)\b\s*(__volatile__|volatile)?\s*\(")
TEXT_EXT = (".c", ".h", ".cpp", ".hpp", ".cc", ".inc", ".py", ".cmake", ".txt", ".md", ".json", ".yml", ".wgsl", ".toml")
SKIP_DIRS = {".git", "build", "out", "plan", "_cache"}
# Absolute paths of the machine that runs the scan do not belong in tracked files: its home
# folder (the checkout usually lies below it), the checkout itself, and per-user temporary
# folders (a name and a user number joined by a dash under /tmp). Paths of the original's
# development host inside the game code are data and do not match.
USER_TEMP_PATH = re.compile(r"/tmp/[A-Za-z_]+-[0-9]+\b")


def machine_paths(root):
    paths = {os.path.abspath(root)}
    home = os.path.expanduser("~")
    if home and home not in ("/", "~") and len(home.strip("/").split("/")) >= 2:
        paths.add(home.rstrip("/") + "/")
    return sorted(paths, key=len, reverse=True)


def tracked_files(root):
    try:
        out = subprocess.run(["git", "-C", root, "ls-files"], capture_output=True, text=True, check=True).stdout
        files = [line for line in out.splitlines() if line]
        if files:
            return files
    except (subprocess.CalledProcessError, FileNotFoundError):
        pass
    files = []
    for folder, dirs, names in os.walk(root):
        dirs[:] = [d for d in dirs if d not in SKIP_DIRS]
        for name in names:
            files.append(os.path.relpath(os.path.join(folder, name), root).replace(os.sep, "/"))
    return files


def scan_source(root):
    problems = []
    inline_asm = 0
    compat_sdk = 0
    own_paths = machine_paths(root)
    for rel in tracked_files(root):
        path = os.path.join(root, rel)
        if not os.path.isfile(path):
            continue
        with open(path, "rb") as handle:
            head = handle.read(32)
        for magic, what in MAGIC:
            if head.startswith(magic):
                problems.append(f"{rel}: looks like disc data ({what})")
        if rel.endswith(ASSEMBLY_EXT):
            problems.append(f"{rel}: assembly source file")
        if os.path.getsize(path) == 0x163B0 or rel.lower().endswith((".iso", ".chd", ".cso", ".zso", ".pss", ".ipu")):
            problems.append(f"{rel}: has the size or the extension of disc or save data")
        if not rel.endswith(TEXT_EXT):
            continue
        # Compatibility headers under games/<game>/include (and reference/) may name original
        # console symbols for layout/port shims; game source files under src/ must have none.
        parts = rel.split("/")
        compat_header = len(parts) > 3 and parts[0] == "games" and parts[2] in ("include", "reference")
        with open(path, encoding="utf-8", errors="replace") as handle:
            for number, line in enumerate(handle, 1):
                if SDK_CALL.search(line):
                    if compat_header:
                        compat_sdk += 1
                    else:
                        problems.append(f"{rel}:{number}: development kit name '{SDK_CALL.search(line).group(0)}'")
                for header in SDK_HEADERS:
                    if header in line and "#include" in line:
                        problems.append(f"{rel}:{number}: development kit header '{header}'")
                found = next((p for p in own_paths if p in line), None) or USER_TEMP_PATH.search(line)
                if found:
                    found = found if isinstance(found, str) else found.group(0)
                    problems.append(f"{rel}:{number}: absolute path of the build machine '{found}'")
                if rel.endswith((".c", ".h", ".cpp", ".hpp", ".inc")) and INLINE_ASM.search(line):
                    inline_asm += 1
    for problem in problems:
        print(problem)
    print(f"inline assembly statements: {inline_asm}")
    print(f"development kit names in compatibility headers: {compat_sdk} line(s)")
    print(f"source scan: {len(problems)} problem(s)")
    return 1 if problems else 0


C_ESCAPES = {"n": 10, "t": 9, "r": 13, "a": 7, "b": 8, "f": 12, "v": 11, "e": 27, "\\": 92, '"': 34, "'": 39, "?": 63}


def decode_c_literal(body):
    """The bytes of the inside of one C string literal."""
    out = bytearray()
    raw = body.encode("utf-8", errors="surrogateescape")
    i = 0
    while i < len(raw):
        c = raw[i]
        i += 1
        if c != 0x5C:
            out.append(c)
            continue
        n = chr(raw[i])
        i += 1
        if n == "x":
            j = i
            while j < len(raw) and chr(raw[j]) in "0123456789abcdefABCDEF":
                j += 1
            out.append(int(raw[i:j], 16) & 0xFF)
            i = j
        elif n in "01234567":
            j = i
            while j < len(raw) and j < i + 2 and chr(raw[j]) in "01234567":
                j += 1
            out.append(int(raw[i - 1:j], 8) & 0xFF)
            i = j
        else:
            out.append(C_ESCAPES[n])
    return bytes(out)


def table_strings(folders):
    """The strings of the text tables in the folders: (table, key, bytes)."""
    for folder in folders:
        for name in sorted(os.listdir(folder)):
            if not name.endswith(".txt"):
                continue
            with open(os.path.join(folder, name), encoding="utf-8", errors="surrogateescape") as handle:
                for line in handle:
                    line = line.rstrip("\n")
                    if not line.strip() or line.startswith("#"):
                        continue
                    key, _, value = line.partition(" ")
                    pieces = re.findall(r'"((?:\\.|[^"\\])*)"', value)
                    yield name, key, b"".join(decode_c_literal(p) for p in pieces)


# Plain English words that a linked third party library holds as its own strings: a table text
# with exactly these bytes is not a trace of the game in the program. Selection and Result come
# from the debug panels, Cancel from SDL's key names and Location from the symbol names of the
# graphics library, when SDL and the graphics library are linked in statically.
# (Select is the name of a key in SDL's table of key names. Characters is a keyword of FreeType's
# reader of font metrics files, src/psaux/afmparse.c.)
LIBRARY_WORDS = {b"Selection", b"Result", b"Cancel", b"Location", b"Vibration", b"Select", b"Characters"}


# Whole strings that linked third-party libraries hold and that name the hardware and formats
# they support. They are the libraries' own words, not names the project gives its programs, so
# the console's name inside them does not count (stored lowered, matched against whole strings).
THIRD_PARTY_RUNS = [
    # SDL's database of gamepads: a GUID of 32 hexadecimal digits, the pad's name, its mapping.
    re.compile(rb"[0-9a-f]{32},[^,]*,.*"),
    # SDL's names of its source files and of its gamepad driver functions.
    re.compile(rb"(sdl|hidapi)_[a-z0-9_]*\.c|hidapi_[a-z0-9_]+"),
    # FFmpeg's table of codec names, which lists every codec it knows, also those not built.
    re.compile(rb"adpcm playstation( c)?|sony playstation mdec \(motion decoder\)"),
]
_MARK_LONG = unshift("qmbztubujpo")
_MARK_LONG_BYTES = _MARK_LONG.encode()
_MARK_SHORT = unshift("qt3")
# rcheevos' table of console names and internal memory region symbols (consoleinfo.c),
# held by the achievements module only.
ACHIEVEMENTS_RUNS = [
    re.compile(_MARK_LONG_BYTES + rb"( 2| 3| portable)?"),
    re.compile(rb"_{0,2}rc_memory_regions_" + _MARK_LONG_BYTES + rb"[23]?"),
]
# Pre-existing embedded shader comment (base/render/gpu/shaders/lighting.wgsl) allowed in zohar binaries only.
ALLOWED_PROGRAM_STRINGS = [
    (text, text.decode().encode("utf-16-le"))
    for text in (
        b"// calibrated to preserve " + unshift("yfoptbhb").encode() + b"'s exposure and artistic palette.",
    )
]
# Whole strings of the project that name an emulator for interchange, not code of it: the save
# import skips the metadata files that the emulator's folder memory cards keep beside the saves
# (base/services/save/zsv_card.cpp).
EMULATOR_INTERCHANGE = {b"_pcsx2"}
# Whole strings of the project that hold the console's short name as a file extension: the kinds of
# memory card image the launcher offers when it exports a save (app/launcher/launcher.cpp).
CARD_EXTENSIONS = {b"ps2;mcd;mc2;bin"}
# External web URLs that the launcher opens in the user's browser on confirmation (app/launcher.cpp).
# A fan project's own URL slug can carry a word from DENY_NAMES, so only these exact URLs are exempt.
ALLOWED_EXTERNAL_URLS = [
    (
        url,
        re.compile(rb"(?<![a-z0-9._/-])" + re.escape(url) + rb"(?![a-z0-9._/-])"),
        url.decode().encode("utf-16-le"),
    )
    for url in (
        b"https://cyclonefox.itch.io/" + unshift("yfoptbhb").encode() + b"-pied-piper",
    )
]


def printable_runs(data, length=6):
    return re.findall(rb"[\x20-\x7e]{%d,}" % length, data)


def names_in(data, lowered=None, module=False, program=False):
    """Title, publisher, character, console and emulator names in the bytes of a file."""
    if lowered is None and data[:4] == b"\x7fELF":
        elf_bytes = elf_data_bytes(data)
        if elf_bytes is not None:
            data = elf_bytes
    lowered = data.lower() if lowered is None else lowered
    for url, pattern, utf16 in ALLOWED_EXTERNAL_URLS:
        if url in lowered:
            lowered = pattern.sub(b"\0", lowered)
        if utf16 in lowered:
            lowered = lowered.replace(utf16, b"\0\0")
    if program:
        for text, utf16 in ALLOWED_PROGRAM_STRINGS:
            if text in lowered:
                lowered = lowered.replace(text, b"\0")
            if utf16 in lowered:
                lowered = lowered.replace(utf16, b"\0\0")
    found = []
    for name in DENY_NAMES:
        if name.encode() in lowered or name.encode("utf-16-le") in lowered:
            found.append(name)
    for name in DENY_LONG_MARKS + DENY_EMULATORS:
        if name.encode("utf-16-le") in lowered:
            found.append(name)
    for run in printable_runs(lowered):
        if run.startswith(b"_z"):
            continue  # a mangled symbol name of the toolchain
        if any(pattern.fullmatch(run) for pattern in THIRD_PARTY_RUNS + (ACHIEVEMENTS_RUNS if module else [])):
            continue
        for name in DENY_LONG_MARKS:
            if name.encode() in run:
                found.append(f"{name}' in the string '{run[:60].decode()}")
        for name in DENY_EMULATORS:
            if name.encode() in run and run not in EMULATOR_INTERCHANGE:
                found.append(f"{name}' in the string '{run[:60].decode()}")
        for name in DENY_SHORT_NAMES:
            if re.search(rb"(?<![a-z0-9])" + re.escape(name.encode()) + rb"(?![a-z0-9])", run) and run not in CARD_EXTENSIONS:
                found.append(f"{name}' in the string '{run[:60].decode()}")
    return found


# The font's style commands ("$zoom12;", "$prop1;") carry no text: a table text of commands alone is
# no text that a player reads, and the drawing code holds such strings of its own.
STYLE_COMMANDS = re.compile(rb"(?:\$[a-z]+[-+0-9a-f,]*;)+")


def is_game_text(piece):
    """Whether a piece of a table text is one that a program must not hold as a string of its own."""
    return (piece not in LIBRARY_WORDS and not STYLE_COMMANDS.fullmatch(piece) and len(piece) >= 6 and
            sum(1 for b in piece if b < 0x80 and chr(b).isalpha()) >= 3)


def scan_binary(paths, text_folders=()):
    problems = []
    moved = {}
    for table, key, data in table_strings(text_folders):
        # A text with font control codes holds zero bytes: each run between them is a string.
        for piece in data.split(b"\0"):
            if is_game_text(piece):
                moved.setdefault(piece, f"{table}:{key}")
    for path in paths:
        with open(path, "rb") as handle:
            data = handle.read()
        scan_data = elf_data_bytes(data)
        if scan_data is None:
            scan_data = data
        if moved:
            strings = set(scan_data.split(b"\0"))
            for piece, where in sorted(moved.items(), key=lambda item: item[1]):
                if piece in strings:
                    problems.append(f"{path}: holds the text {where} of the text tables")
        leaf = leaf_of(path)
        for name in names_in(scan_data, module=leaf in ACHIEVEMENTS_MODULES, program=leaf in ("zohar", "zohar.exe")):
            if not allowed_name(path, name):
                problems.append(f"{path}: contains the name '{name}'")
        imports = set()
        # Parse ELF and PE headers directly so network import checks work even on stripped binaries
        # or without nm (and on Windows, where ws2_32 imports are mostly by ordinal).
        elf = elf_info(data)
        pe = None if elf is not None else pe_info(data)
        if elf is not None:
            imports |= elf["imports"]
            for needed in elf["needed"]:
                leaf = re.split(r"[\\/]", needed)[-1]
                if NETWORK_LIBRARIES.match(leaf) and not network_library_allowed(path, needed):
                    problems.append(f"{path}: needs the network library '{needed}'")
        if pe is not None:
            imports |= pe["imports"]
            for needed in pe["needed"]:
                if NETWORK_LIBRARIES.match(needed) and not network_library_allowed(path, needed):
                    problems.append(f"{path}: needs the network library '{needed}'")
        for tool in ([] if pe is not None else [["nm", "-D", "--undefined-only", path], ["nm", "--undefined-only", path]]):
            try:
                out = subprocess.run(tool, capture_output=True, text=True).stdout
            except FileNotFoundError:
                out = ""
            for line in out.splitlines():
                fields = line.split()
                if fields:
                    imports.add(fields[-1].split("@")[0])
        for name in sorted(imports & NETWORK_IMPORTS):
            problems.append(f"{path}: imports the network function '{name}'")
    for problem in problems:
        print(problem)
    print(f"binary scan: {len(problems)} problem(s)")
    return 1 if problems else 0


# ---- The release archive ---------------------------------------------------------------

# Emulator names that must not appear in a release (stored shifted by one).
DENY_EMULATORS = [unshift(w) for w in ("qdty3", "bfuifsty3", "ofuifsty3", "epcjftubujpo")]
# Files a release may hold, by path inside the archive's top folder.
ALLOWED_FILES = [
    (re.compile(r"(zohar|zconv|zmod)(\.exe)?"), "program"),
    (re.compile(r"[a-z0-9]+\.project\.zpk"), "project data pack"),
    (re.compile(r"lang/[A-Za-z0-9_-]+\.toml"), "language file"),
    (re.compile(r"ui/[A-Za-z0-9_-]+\.(rml|rcss)"), "interface document"),
    (re.compile(r"ui/fonts/[A-Za-z0-9_-]+\.ttf"), "font"),
    (re.compile(r"ui/sounds/[A-Za-z0-9_-]+\.wav"), "sound"),
    (re.compile(r"zohar-achievements\.(so|dylib)"), "shared library"),
    (re.compile(r"lib/[A-Za-z0-9_.+-]+\.(so(\.[0-9]+)*|dylib)"), "shared library"),
    (re.compile(r"[A-Za-z0-9_.+-]+\.dll"), "shared library"),
    (re.compile(r"(LICENSE|README)\.txt"), "text"),
    (re.compile(r"licenses/README\.md"), "license index"),
    (re.compile(r"licenses/[A-Za-z0-9_.-]+/[A-Za-z0-9_.-]+\.txt"), "license text"),
]
# The achievements module, by the name each platform gives it. It may speak to the network for RetroAchievements.
ACHIEVEMENTS_MODULES = ("zohar-achievements.dll", "zohar-achievements.so", "zohar-achievements.dylib")
# The program may need the system's HTTP library of Windows for the launcher's opt-in update check
# (app/update/update.h), which only asks where GitHub's latest release is. On Linux and macOS it loads
# libcurl while it runs, so nothing is imported there.
UPDATE_CHECK_PROGRAMS = ("zohar.exe",)
UPDATE_CHECK_LIBRARIES = re.compile(r"^winhttp(\.dll)?$", re.IGNORECASE)


def network_library_allowed(path, needed):
    """Whether a program or library may need a network library: the achievements module any, and the
    program the HTTP library of its update check."""
    leaf = leaf_of(path)
    name = re.split(r"[\\/]", needed)[-1]
    return leaf in ACHIEVEMENTS_MODULES or (leaf in UPDATE_CHECK_PROGRAMS and bool(UPDATE_CHECK_LIBRARIES.match(name)))


# Extensions of disc images, pictures, sounds, movies, saves and recordings.
DATA_EXT = (".iso", ".chd", ".cso", ".zso", ".img", ".bin", ".mdf", ".pss", ".ipu", ".png", ".jpg", ".jpeg", ".bmp",
            ".tga", ".ppm", ".gif", ".dds", ".ktx2", ".wav", ".ogg", ".mp3", ".flac", ".opus", ".vag", ".mp4", ".mkv",
            ".webm", ".avi", ".zsav", ".zrec", ".psu", ".ps2", ".max", ".mcd", ".mc2", ".sav")
# The pack container: first bytes, and the kind of a project data pack (zohar/zfs.h).
ZPK_MAGIC = b"ZPK1"
ZPK_KINDS = {1: "main pack (converted from a disc)", 2: "render pack (converted from a disc)", 3: "project data pack",
             4: "override pack"}
ZPK_KIND_PROJECT = 3
# Shared libraries a release may carry, by the component folder of licenses/ that they belong to.
LIBRARY_COMPONENTS = [
    (re.compile(r"^(lib)?(avcodec|avformat|avutil|swresample)\b"), "ffmpeg"),
    (re.compile(r"^(lib)?SDL3\b"), "sdl"),
    (re.compile(r"^(vcruntime140|vcruntime140_1|msvcp140)\.dll$", re.IGNORECASE), "msvc-runtime"),
    (re.compile(r"^dxcompiler\.dll$", re.IGNORECASE), "dxc"),
    (re.compile(r"^zohar-dxc-cache\.dll$", re.IGNORECASE), "dxc"),
    (re.compile(r"^zohar-achievements\.(dll|so|dylib)$", re.IGNORECASE), "rcheevos"),
]
# The movie decoding libraries of every release (--expect-movies).
MOVIE_LIBRARIES = ("avformat", "avcodec", "avutil", "swresample")


def leaf_of(path):
    return re.split(r"[\\/]", str(path))[-1]


def movie_library(leaf, name):
    """Whether the file name is a shared library of the movie decoding library name."""
    return re.fullmatch(rf"lib{name}\.so(\.[0-9]+)*|lib{name}(\.[0-9]+)*\.dylib|{name}-[0-9]+\.dll", leaf,
                        re.IGNORECASE) is not None
# Names the program already carried before the achievements work, allowed for the release by the
# maintainer: each is a file's name and the start of the finding in it (shifted words decoded above).
ALLOWED_NAME_FINDINGS = [
    ("zohar.exe", f"{_MARK_SHORT}' in the string '{_MARK_SHORT}_uv"),
    ("zohar.exe", f"{_MARK_LONG}' in the string '\"settings.input.button_symbols\""),
    ("zohar.exe", f"{_MARK_SHORT}' in the string '// auto-derives"),
    ("zohar", f"{_MARK_SHORT}' in the string '{_MARK_SHORT}_uv"),
    ("zohar", f"{_MARK_LONG}' in the string '\"settings.input.button_symbols\""),
    ("zohar", f"{_MARK_SHORT}' in the string '// auto-derives"),
    ("en.toml", f"{_MARK_LONG}' in the string '\"settings.input.button_symbols\""),
    ("es.toml", f"{_MARK_LONG}' in the string 'mbolos originales"),
    ("launcher.rcss", f"{_MARK_LONG}' in the string '/* {_MARK_LONG} face buttons"),
]


def allowed_name(rel, name):
    leaf = leaf_of(rel)
    return any(leaf == file and name.startswith(start) for file, start in ALLOWED_NAME_FINDINGS)


# Libraries of the operating system that a program may need without the archive carrying them.
SYSTEM_LIBRARIES = re.compile(
    r"^(libc\.so\.6|libm\.so\.6|libdl\.so\.2|libpthread\.so\.0|librt\.so\.1|libstdc\+\+\.so\.6|libgcc_s\.so\.1|"
    r"ld-linux-x86-64\.so\.2|ld-linux-aarch64\.so\.1|"
    r"/usr/lib/.*|/System/Library/.*|"
    r"(kernel32|user32|gdi32|advapi32|shell32|ole32|oleaut32|ntdll|bcrypt|bcryptprimitives|combase|userenv|d3dcompiler_47|opengl32|propsys|"
    r"runtimeobject|imm32|setupapi|version|winmm|dwmapi|uxtheme|hid|cfgmgr32|dxgi|d3d12|d3d11|dbghelp|comdlg32|"
    r"shlwapi|winhttp|vcruntime140|vcruntime140_1|msvcp140|msvcrt|ucrtbase|winspool|dinput8|xinput1_4|powrprof|"
    r"api-ms-win-[a-z0-9-]+|ext-ms-win-[a-z0-9-]+)\.dll)$", re.IGNORECASE)
NETWORK_LIBRARIES = re.compile(r"^(ws2_32|wsock32|winhttp|wininet|libcurl|libssl|libcrypto|libsocket)\b",
                               re.IGNORECASE)


SHF_EXECINSTR = 0x4
SHT_NOBITS = 8


def elf_sections(data):
    """Parsed ELF section headers as a list of dicts, or None if not an ELF file."""
    if data[:4] != b"\x7fELF" or len(data) < 0x34:
        return None
    wide = data[4] == 2
    end = "<" if data[5] == 1 else ">"
    if wide:
        if len(data) < 0x40:
            return None
        shoff, = struct.unpack_from(end + "Q", data, 0x28)
        shentsize, shnum, shstrndx = struct.unpack_from(end + "HHH", data, 0x3A)
        min_entsize = 64
    else:
        shoff, = struct.unpack_from(end + "I", data, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from(end + "HHH", data, 0x2E)
        min_entsize = 40
    if shoff == 0 or shnum == 0 or shentsize < min_entsize or shoff + shnum * shentsize > len(data):
        return []
    raw = []
    for i in range(shnum):
        base = shoff + i * shentsize
        if wide:
            name_off, kind, flags, _, off, size, link, _, _, entsize = struct.unpack_from(end + "IIQQQQIIQQ", data, base)
        else:
            name_off, kind, flags, _, off, size, link, _, _, entsize = struct.unpack_from(end + "IIIIIIIIII", data, base)
        raw.append((name_off, kind, flags, off, size, link, entsize))
    if shstrndx == 0xFFFF and raw:
        shstrndx = raw[0][5]
    strtab_off, strtab_size = (0, 0)
    if 0 < shstrndx < len(raw):
        strtab_off, strtab_size = raw[shstrndx][3], raw[shstrndx][4]
    sections = []
    for name_off, kind, flags, off, size, link, entsize in raw:
        name = ""
        if strtab_size and name_off < strtab_size and strtab_off + name_off < len(data):
            start = strtab_off + name_off
            limit = min(len(data), strtab_off + strtab_size)
            end_pos = data.find(b"\0", start, limit)
            if end_pos < 0:
                end_pos = limit
            name = data[start:end_pos].decode("utf-8", "replace")
        sections.append({
            "name": name, "kind": kind, "flags": flags,
            "off": off, "size": size, "link": link, "entsize": entsize,
        })
    return sections


def elf_data_bytes(data):
    """Bytes of non-executable, non-debug sections of an ELF file joined by zero bytes, or None."""
    sections = elf_sections(data)
    if not sections:
        return None
    chunks = []
    for sec in sections:
        if sec["kind"] in (0, SHT_NOBITS) or sec["size"] == 0:
            continue
        if sec["flags"] & SHF_EXECINSTR:
            continue
        if sec["name"] in (".debug_str", ".debug_line_str") or sec["name"].startswith((".debug_", ".zdebug_")):
            continue
        off, size = sec["off"], sec["size"]
        if off < len(data):
            chunks.append(data[off:min(len(data), off + size)])
    return b"\0".join(chunks)


def elf_info(data):
    """NEEDED, run paths and undefined dynamic symbols of an ELF file, or None."""
    sections = elf_sections(data)
    if sections is None:
        return None
    wide = data[4] == 2
    end = "<" if data[5] == 1 else ">"

    def string(table, offset):
        if table >= len(sections):
            return ""
        start = sections[table]["off"] + offset
        if start >= len(data):
            return ""
        end_pos = data.find(b"\0", start)
        if end_pos < 0:
            end_pos = len(data)
        return data[start:end_pos].decode("utf-8", "replace")

    info = {"needed": [], "runpath": [], "imports": set()}
    for sec in sections:
        kind, off, size, link, entsize = sec["kind"], sec["off"], sec["size"], sec["link"], sec["entsize"]
        if off + size > len(data):
            continue
        if kind == 6:  # dynamic section
            step = entsize if entsize >= (16 if wide else 8) else (16 if wide else 8)
            for pos in range(off, off + size - step + 1, step):
                tag, value = struct.unpack_from(end + ("qQ" if wide else "iI"), data, pos)
                if tag == 0:
                    break
                if tag == 1:
                    info["needed"].append(string(link, value))
                elif tag in (15, 29):  # run path, old and new form
                    info["runpath"] += [p for p in string(link, value).split(":") if p]
        elif kind == 11:  # dynamic symbols
            step = entsize if entsize >= (24 if wide else 16) else (24 if wide else 16)
            for pos in range(off + step, off + size - step + 1, step):
                if wide:
                    name, _, _, shndx = struct.unpack_from(end + "IBBH", data, pos)
                else:
                    name, _, _, _, _, shndx = struct.unpack_from(end + "IIIBBH", data, pos)
                if shndx == 0 and name:
                    info["imports"].add(string(link, name))
    return info


def pe_info(data):
    """Imported libraries and functions of a PE file (normal and delayed imports), or None."""
    if data[:2] != b"MZ" or len(data) < 0x40:
        return None
    pe, = struct.unpack_from("<I", data, 0x3C)
    if data[pe:pe + 4] != b"PE\0\0":
        return None
    count, = struct.unpack_from("<H", data, pe + 6)
    optional_size, = struct.unpack_from("<H", data, pe + 20)
    optional = pe + 24
    if optional + 2 > len(data):
        return None
    magic, = struct.unpack_from("<H", data, optional)
    wide = magic == 0x20B
    dir_offset = 112 if wide else 96
    directories = optional + dir_offset
    if optional_size >= dir_offset and directories <= len(data):
        num_dirs, = struct.unpack_from("<I", data, directories - 4)
        num_dirs = min(num_dirs, (optional_size - dir_offset) // 8)
    else:
        num_dirs = 0
    sections = []
    for i in range(count):
        base = optional + optional_size + 40 * i
        if base + 24 > len(data):
            break
        vsize, vaddr, rawsize, rawptr = struct.unpack_from("<IIII", data, base + 8)
        sections.append((vaddr, max(vsize, rawsize), rawsize, rawptr))

    def offset(rva):
        for vaddr, size, rawsize, rawptr in sections:
            if vaddr <= rva < vaddr + size:
                voff = rva - vaddr
                if voff < rawsize and rawptr + voff < len(data):
                    return rawptr + voff
                return None
        return None

    def cstring(rva):
        start = offset(rva)
        if start is None:
            return ""
        end_pos = data.find(b"\0", start)
        return data[start:len(data) if end_pos < 0 else end_pos].decode("ascii", "replace")

    def names(table_rva):
        out = []
        pos = offset(table_rva) if table_rva else None
        step, flag = (8, 1 << 63) if wide else (4, 1 << 31)
        while pos is not None and pos + step <= len(data):
            entry, = struct.unpack_from("<Q" if wide else "<I", data, pos)
            if entry == 0:
                break
            if not entry & flag:
                out.append(cstring((entry & 0x7FFFFFFF) + 2))
            pos += step
        return out

    info = {"needed": [], "runpath": [], "imports": set()}
    if num_dirs > 1 and directories + 8 * 2 <= len(data):
        rva, _ = struct.unpack_from("<II", data, directories + 8 * 1)
        pos = offset(rva) if rva else None
        while pos is not None and pos + 20 <= len(data):
            lookup, _, _, name, first = struct.unpack_from("<IIIII", data, pos)
            if name == 0:
                break
            info["needed"].append(cstring(name))
            info["imports"].update(names(lookup or first))
            pos += 20
    if num_dirs > 13 and directories + 8 * 14 <= len(data):
        rva, _ = struct.unpack_from("<II", data, directories + 8 * 13)
        pos = offset(rva) if rva else None
        while pos is not None and pos + 32 <= len(data):
            _, name, _, _, lookup = struct.unpack_from("<IIIII", data, pos)
            if name == 0:
                break
            info["needed"].append(cstring(name))
            info["imports"].update(names(lookup))
            pos += 32
    return info


def macho_info(path, data):
    """Libraries, run paths and undefined symbols of a Mach-O file through the system's tools."""
    if data[:4] not in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe"):
        return None
    info = {"needed": [], "runpath": [], "imports": set(), "tool_missing": False}
    try:
        listing = subprocess.run(["otool", "-L", path], capture_output=True, text=True, check=True).stdout
        commands = subprocess.run(["otool", "-l", path], capture_output=True, text=True, check=True).stdout
        symbols = subprocess.run(["nm", "-u", path], capture_output=True, text=True).stdout
    except (FileNotFoundError, subprocess.CalledProcessError):
        info["tool_missing"] = True
        return info
    for line in listing.splitlines()[1:]:
        line = line.strip()
        if line:
            info["needed"].append(line.split(" (")[0])
    lines = commands.splitlines()
    for i, line in enumerate(lines):
        if line.strip() == "cmd LC_RPATH":
            for follow in lines[i + 1:i + 4]:
                follow = follow.strip()
                if follow.startswith("path "):
                    info["runpath"].append(follow[5:].split(" (offset")[0])
    info["imports"] = {s.strip().lstrip("_") for s in symbols.splitlines() if s.strip()}
    return info


def plain_link(link):
    """A symbolic link of a library to the file of its full version, in the same folder."""
    return bool(link) and "/" not in link and "\\" not in link and link not in (".", "..")


def safe_unpack(path, target):
    """Unpacks a .zip or .tar.* archive. Members outside the target or of special kinds are problems."""
    problems = []
    if zipfile.is_zipfile(path):
        with zipfile.ZipFile(path) as archive:
            for member in archive.infolist():
                name = member.filename
                if name.startswith(("/", "\\")) or ".." in name.replace("\\", "/").split("/"):
                    problems.append(f"archive member with an unsafe path: {name}")
                    continue
                if (member.external_attr >> 16) & 0o170000 == 0o120000:
                    link = archive.read(member).decode("utf-8", "replace")
                    if not plain_link(link):
                        problems.append(f"archive member is a link out of its folder: {name} -> {link}")
                        continue
                    os.makedirs(os.path.dirname(os.path.join(target, name)), exist_ok=True)
                    os.symlink(link, os.path.join(target, name))
                    continue
                archive.extract(member, target)
    elif tarfile.is_tarfile(path):
        with tarfile.open(path) as archive:
            for member in archive.getmembers():
                name = member.name
                if name.startswith("/") or ".." in name.split("/"):
                    problems.append(f"archive member with an unsafe path: {name}")
                elif member.islnk() or (member.issym() and not plain_link(member.linkname)):
                    problems.append(f"archive member is a link out of its folder: {name} -> {member.linkname}")
                elif not (member.isfile() or member.isdir() or member.issym()):
                    problems.append(f"archive member of a special kind: {name}")
                else:
                    archive.extract(member, target, set_attrs=False)
    else:
        problems.append(f"{path}: not a zip or tar archive")
    return problems


def zpk_keys(data):
    """The keys of a pack, or None when this Python has no zstd decoder."""
    try:
        from compression import zstd  # Python 3.14 and later
    except ImportError:
        return None
    index_offset, index_size, count = struct.unpack_from("<QQQ", data, 16)
    blob = zstd.decompress(data[index_offset:index_offset + index_size])
    keys = []
    for i in range(count):
        key_offset, key_length = struct.unpack_from("<II", blob, 64 * i + 8)
        keys.append(blob[key_offset:key_offset + key_length].decode("utf-8", "replace"))
    return keys


def scan_archive(path, repo=None, text_folders=(), forbid=(), listing=False, expect_movies=False):
    results = {}  # check -> list of problems
    checks = ["layout", "disc data", "development kit", "names", "emulator", "network", "licenses", "libraries",
              "run paths", "build paths", "game text"]
    for check in checks:
        results[check] = []
    with tempfile.TemporaryDirectory(prefix="zohar-archive-") as scratch:
        if os.path.isdir(path):
            root_parent = path
        else:
            root_parent = scratch
            results["layout"] += safe_unpack(path, scratch)
        tops = [n for n in os.listdir(root_parent) if not n.startswith(".")]
        if len(tops) != 1 or not os.path.isdir(os.path.join(root_parent, tops[0])):
            results["layout"].append(f"the archive must hold one top folder, it holds {sorted(tops)}")
            return report_archive(results, checks)
        top = os.path.join(root_parent, tops[0])
        if not tops[0].startswith("zohar-"):
            results["layout"].append(f"the top folder '{tops[0]}' is not named zohar-<version>-<platform>")

        files = []
        for folder, dirs, names in os.walk(top):
            dirs.sort()
            for name in sorted(names):
                full = os.path.join(folder, name)
                files.append((os.path.relpath(full, top).replace(os.sep, "/"), full))
        if listing:
            for rel, full in files:
                print(f"  {os.path.getsize(full):>12,}  {rel}")

        kinds = {}
        for rel, full in files:
            kind = next((k for pattern, k in ALLOWED_FILES if pattern.fullmatch(rel)), None)
            if kind is None:
                results["layout"].append(f"{rel}: not a file a release holds")
            kinds[rel] = kind

        # The table texts that the programs must not hold: the text lives in the project data pack.
        moved = {}
        for table, key, data in table_strings(text_folders):
            for piece in data.split(b"\0"):
                if is_game_text(piece):
                    moved.setdefault(piece, f"{table}:{key}")

        forbidden = set()
        for folder in forbid:
            folder = folder.rstrip("/\\")
            if len(folder) < 4:
                continue
            for variant in (folder, folder.replace("\\", "/"), folder.replace("/", "\\"), os.path.realpath(folder)):
                forbidden.add(variant.encode())

        present = {rel.split("/")[-1] for rel, _ in files}
        libraries = {rel for rel, kind in kinds.items() if kind == "shared library"}
        program_needs = set()  # the file names of the libraries that the programs need
        for rel, full in files:
            if os.path.islink(full):
                # A link of a library to its full version: the file it names is checked itself.
                if not plain_link(os.readlink(full)) or not os.path.isfile(full):
                    results["layout"].append(f"{rel}: a link to '{os.readlink(full)}', which is not in the archive")
                continue
            with open(full, "rb") as handle:
                data = handle.read()
            lowered = data.lower()
            base = rel.split("/")[-1].lower()

            # Disc data and data converted from it.
            for magic, what in MAGIC:
                if data.startswith(magic):
                    results["disc data"].append(f"{rel}: looks like disc data ({what})")
            # The one sound the program ships (ALLOWED_FILES) is the exception to the extension rule.
            if (base.endswith(DATA_EXT) and rel != "ui/sounds/achievement_unlock.wav") or len(data) == 0x163B0:
                results["disc data"].append(f"{rel}: has the extension or size of disc, picture, sound, movie or "
                                            "save data")
            if data.startswith(ZPK_MAGIC):
                kind, = struct.unpack_from("<I", data, 8)
                if kind != ZPK_KIND_PROJECT or not base.endswith(".project.zpk"):
                    results["disc data"].append(f"{rel}: a {ZPK_KINDS.get(kind, f'pack of kind {kind}')}")
                else:
                    keys = zpk_keys(data)
                    if keys is None:
                        print(f"note: {rel}: entries not listed (this Python has no zstd decoder), kind checked")
                    else:
                        game = base.removesuffix(".project.zpk")
                        for key in keys:
                            if game in ("x1", "x2", "x3") and key.replace("\\", "/") == f"zohar/{game}/field-minimap.txt":
                                continue
                            if not re.fullmatch(r"text[\\/][A-Za-z0-9_]+\.[a-z]{2}\.txt", key):
                                results["disc data"].append(f"{rel}: holds '{key}', not a text table")
            elif kinds[rel] == "project data pack":
                results["disc data"].append(f"{rel}: named as a project data pack but is not a pack")

            # File names and contents. The project data packs hold the text tables (rule 2).
            scan_data = elf_data_bytes(data)
            if scan_data is None:
                scan_data = data
            scan_lowered = scan_data.lower() if scan_data is not data else lowered
            for name in names_in(rel.lower().encode(), rel.lower().encode()):
                results["names"].append(f"{rel}: the file name holds '{name}'")
            if kinds[rel] != "project data pack":
                leaf = leaf_of(rel)
                for name in names_in(scan_data, scan_lowered, leaf in ACHIEVEMENTS_MODULES,
                                     leaf in ("zohar", "zohar.exe")):
                    if allowed_name(rel, name):
                        continue
                    (results["emulator"] if name.split("'")[0] in DENY_EMULATORS else results["names"]).append(
                        f"{rel}: contains the name '{name}'")
                # Whole strings only (text files, and the zero-ended strings and symbol names of
                # programs): runs of printable bytes inside machine code match by chance.
                pieces = [data] if kinds[rel] in ("text", "language file", "interface document", "license text",
                                                  "license index") \
                    else scan_data.split(b"\0")
                for run in pieces:
                    if len(run) < 4 or not re.fullmatch(rb"[\x20-\x7e\t\r\n]+", run):
                        continue
                    text = run.decode("ascii")
                    match = SDK_CALL.search(text)
                    if match:
                        results["development kit"].append(f"{rel}: development kit name '{match.group(0)}'")
                    for header in SDK_HEADERS:
                        if header in text:
                            results["development kit"].append(f"{rel}: development kit header '{header}'")
                for folder in sorted(forbidden):
                    if folder.lower() in lowered or folder.decode().encode("utf-16-le").lower() in lowered:
                        results["build paths"].append(f"{rel}: names the build machine's folder {folder.decode()}")

            # Programs and libraries.
            info = elf_info(data) or pe_info(data) or macho_info(full, data)
            if info is None:
                if kinds[rel] in ("program", "shared library"):
                    results["layout"].append(f"{rel}: not a program or library of a known format")
                continue
            if info.get("tool_missing"):
                results["network"].append(f"{rel}: a Mach-O file, and otool or nm is missing: not checked")
                continue
            for name in sorted(info["imports"] & NETWORK_IMPORTS):
                results["network"].append(f"{rel}: imports the network function '{name}'")
            for needed in info["needed"]:
                leaf = re.split(r"[\\/]", needed)[-1]
                if kinds[rel] == "program":
                    program_needs.add(leaf)
                if NETWORK_LIBRARIES.match(leaf) and not network_library_allowed(rel, needed):
                    results["network"].append(f"{rel}: needs the network library '{needed}'")
                if leaf not in present and not SYSTEM_LIBRARIES.match(needed) and not SYSTEM_LIBRARIES.match(leaf):
                    results["libraries"].append(f"{rel}: needs '{needed}', which is neither in the archive nor a "
                                                "library of the system")
            for entry in info["runpath"]:
                if not entry.startswith(("$ORIGIN", "${ORIGIN}", "@executable_path", "@loader_path")):
                    results["run paths"].append(f"{rel}: the run path '{entry}' is not relative to the program")
            if kinds[rel] == "program" and moved:
                strings = set(scan_data.split(b"\0"))
                for piece, where in sorted(moved.items(), key=lambda item: item[1]):
                    if piece in strings:
                        results["game text"].append(f"{rel}: holds the text {where} of the text tables")

        # License texts.
        if "LICENSE.txt" not in kinds:
            results["licenses"].append("LICENSE.txt (the project's license) is missing")
        index_path = os.path.join(top, "licenses", "README.md")
        index = open(index_path, encoding="utf-8").read() if os.path.exists(index_path) else ""
        if not index:
            results["licenses"].append("licenses/README.md (the list of components) is missing")
        licenses = os.path.join(top, "licenses")
        components = sorted(d for d in os.listdir(licenses) if os.path.isdir(os.path.join(licenses, d))) \
            if os.path.isdir(licenses) else []
        for component in components:
            texts = [n for n in os.listdir(os.path.join(licenses, component))
                     if os.path.getsize(os.path.join(licenses, component, n)) > 0]
            if not texts:
                results["licenses"].append(f"licenses/{component}: no license text")
            if f"`{component}`" not in index:
                results["licenses"].append(f"licenses/{component}: not listed in licenses/README.md")
        if repo:
            third_party = os.path.join(repo, "licenses")
            expected = sorted(d for d in os.listdir(third_party)
                              if os.path.isdir(os.path.join(third_party, d)) and not d.startswith(("_", ".")))
            for component in expected:
                if component not in components:
                    results["licenses"].append(f"licenses/{component}: its license texts are not in the archive")
                    continue
                for name in sorted(os.listdir(os.path.join(third_party, component))):
                    shipped = os.path.join(licenses, component, name)
                    with open(os.path.join(third_party, component, name), "rb") as handle:
                        source = handle.read()
                    if not os.path.exists(shipped):
                        results["licenses"].append(f"licenses/{component}/{name} is missing")
                    elif open(shipped, "rb").read() != source:
                        results["licenses"].append(f"licenses/{component}/{name} differs from licenses/")
            for component in components:
                if component not in expected:
                    results["licenses"].append(f"licenses/{component}: no such component in licenses/")
            with open(os.path.join(repo, "licenses", "README.md"), "rb") as handle:
                if handle.read() != index.encode("utf-8"):
                    results["licenses"].append("licenses/README.md differs from licenses/README.md")
        for rel in sorted(libraries):
            leaf = rel.split("/")[-1]
            component = next((c for pattern, c in LIBRARY_COMPONENTS if pattern.search(leaf)), None)
            if component is None:
                results["licenses"].append(f"{rel}: a shared library of no listed component")
            elif component not in components:
                results["licenses"].append(f"{rel}: its component '{component}' has no license texts in the archive")
        if expect_movies:
            for name in MOVIE_LIBRARIES:
                if not any(movie_library(rel.split("/")[-1], name) for rel in libraries):
                    results["libraries"].append(f"the movie decoding library {name} is not in the archive")
                if not any(movie_library(leaf, name) for leaf in program_needs):
                    results["libraries"].append(f"no program needs the movie decoding library {name}")
    return report_archive(results, checks)


def report_archive(results, checks):
    failed = 0
    for check in checks:
        problems = results[check]
        for problem in problems:
            print(f"{check}: {problem}")
    for check in checks:
        count = len(results[check])
        failed += count
        print(f"  {check:<16} {'ok' if count == 0 else f'{count} problem(s)'}")
    print(f"archive check: {failed} problem(s)")
    return 1 if failed else 0


def main():
    if len(sys.argv) >= 2 and sys.argv[1] == "source":
        return scan_source(sys.argv[2] if len(sys.argv) > 2 else os.getcwd())
    if len(sys.argv) >= 3 and sys.argv[1] == "binary":
        args = sys.argv[2:]
        folders = []
        while len(args) >= 2 and args[0] == "--text":
            folders.append(args[1])
            args = args[2:]
        return scan_binary(args, folders) if args else 2
    if len(sys.argv) >= 3 and sys.argv[1] == "archive":
        args = sys.argv[2:]
        repo, folders, forbid, listing, expect_movies = None, [], [], False, False
        while args and args[0].startswith("--"):
            if args[0] == "--list":
                listing, args = True, args[1:]
                continue
            if args[0] == "--expect-movies":
                expect_movies, args = True, args[1:]
                continue
            if len(args) < 2:
                break
            if args[0] == "--repo":
                repo = args[1]
            elif args[0] == "--text":
                folders.append(args[1])
            elif args[0] == "--forbid-path":
                forbid.append(args[1])
            else:
                break
            args = args[2:]
        if len(args) != 1:
            print(__doc__)
            return 2
        if repo:
            forbid.append(os.path.abspath(repo))
        return scan_archive(args[0], repo, folders, forbid, listing, expect_movies)
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main())
