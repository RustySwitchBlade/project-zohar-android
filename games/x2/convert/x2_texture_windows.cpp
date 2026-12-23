#include "x2_texture_windows.h"

#include <cctype>
#include <cstring>

namespace x2 {
namespace {

struct SetWindow {
    const char *path;
    uint32_t base_block, buffer_width, pixel_format, palette_block, width, height;
};

const uint32_t kT8 = zgc::kPixelFormatT8;
const uint32_t kT4 = zgc::kPixelFormatT4;

/* clang-format off */
const SetWindow kWindows[] = {
    /* The frame of the talk windows: main/talk_script.c, talkWindowPieces. Pieces of 32 texels
     * across, each with one of five palettes; the page cursor is the last line
     * (TALK_CURSOR_TEXTURE with TALK_CURSOR_CLUT, read down to row 181). */
    {"omiya\\talk01.xtx", 0, 8, kT8, 32, 32, 64},
    {"omiya\\talk01.xtx", 8, 8, kT8, 32, 32, 64},
    {"omiya\\talk01.xtx", 4, 8, kT8, 32, 32, 64},
    {"omiya\\talk01.xtx", 12, 8, kT8, 32, 32, 64},
    {"omiya\\talk01.xtx", 16, 8, kT8, 40, 32, 64},
    {"omiya\\talk01.xtx", 24, 8, kT8, 40, 32, 64},
    {"omiya\\talk01.xtx", 20, 8, kT8, 40, 32, 64},
    {"omiya\\talk01.xtx", 28, 8, kT8, 40, 32, 64},
    {"omiya\\talk01.xtx", 516, 8, kT8, 544, 32, 64},
    {"omiya\\talk01.xtx", 528, 8, kT8, 544, 32, 64},
    {"omiya\\talk01.xtx", 532, 8, kT8, 544, 32, 64},
    {"omiya\\talk01.xtx", 284, 8, kT8, 544, 32, 64},
    {"omiya\\talk01.xtx", 276, 8, kT8, 544, 32, 64},
    {"omiya\\talk01.xtx", 512, 8, kT8, 288, 32, 64},
    {"omiya\\talk01.xtx", 264, 8, kT8, 288, 32, 64},
    {"omiya\\talk01.xtx", 256, 8, kT8, 288, 32, 64},
    {"omiya\\talk01.xtx", 260, 8, kT8, 288, 32, 64},
    {"omiya\\talk01.xtx", 272, 8, kT8, 288, 32, 64},
    {"omiya\\talk01.xtx", 536, 8, kT8, 296, 32, 64},
    {"omiya\\talk01.xtx", 524, 8, kT8, 296, 32, 64},
    {"omiya\\talk01.xtx", 520, 8, kT8, 296, 32, 64},
    {"omiya\\talk01.xtx", 520, 8, kT8, 552, 64, 192},
    /* The texture test of the debug menu: main/debug_test.c, debugCounterStepAndDraw, with the
     * palette of the counter's first value. */
    {"yosikawa\\battle01.xtx", 0, 16, kT8, 128, 256, 256},
    /* The battle interface: ov01/menu_tex_state.c, the texture state records (texture 1024 x 256). */
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x308, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x30C, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x318, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x31C, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x328, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x32C, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x338, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x33C, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x348, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x34C, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x358, 1024, 256},
    {"yamamoto\\stat\\stat.xtx", 0, 16, kT8, 0x3AC, 1024, 256},
    /* The face cells (menuTexStateTable, menuTexStateAltTable). */
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x380, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x384, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x388, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x38C, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x390, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x394, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x398, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x39C, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x3A0, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0x80, 16, kT8, 0x3A8, 512, 256},
    {"yamamoto\\stat\\stat.xtx", 0xC0, 16, kT8, 0x3C4, 256, 256},
    {"yamamoto\\stat\\stat.xtx", 0xC0, 16, kT8, 0x3C8, 256, 256},
    {"yamamoto\\stat\\stat.xtx", 0xC0, 16, kT8, 0x3D0, 256, 256},
    /* The field interface: the button icons of talk text (main/text_tag.c), the portraits, item
     * pictures and their alpha masks (main/render_sprite.c, drawn by yg2path.c and ysegf.c), and
     * the font objects (main/font_obj.c, fontObjCellTable: one line per file and palette, sized to
     * the cells that use it). */
    {"yosikawa\\font.xtx", 0, 8, kT8, 220, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT4, 256, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT4, 257, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT4, 260, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT4, 261, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 340, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 360, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 364, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 376, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 816, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 820, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 828, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 832, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 836, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 840, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 844, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 888, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 892, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 948, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 960, 512, 512},
    {"yosikawa\\font.xtx", 0, 8, kT8, 964, 512, 512},
    {"yosikawa\\bg01.xtx", 0, 8, kT8, 960, 512, 512},
    {"yosikawa\\bg01.xtx", 0, 8, kT8, 964, 512, 512},
    {"yosikawa\\bg01.xtx", 0, 8, kT8, 976, 512, 512},
    {"yosikawa\\bg01.xtx", 0, 8, kT8, 980, 512, 512},
    {"yosikawa\\bg01.xtx", 0, 8, kT8, 992, 512, 512},
    {"yosikawa\\bg01.xtx", 0, 8, kT8, 996, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 48, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 56, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 100, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 108, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 112, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 116, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 120, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 124, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 176, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 240, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 244, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 252, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 372, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 380, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 500, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 508, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 636, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 756, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 764, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 868, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 876, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 880, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 884, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 888, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 892, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 996, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 1004, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 1008, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 1012, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 1016, 512, 512},
    {"yosikawa\\obj01.xtx", 0, 8, kT8, 1020, 512, 512},
    {"yosikawa\\g2_00.xtx", 0, 8, kT8, 1016, 512, 512},
    {"yosikawa\\g2_00.xtx", 0, 8, kT8, 1020, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 632, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 636, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 904, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 908, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 920, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 924, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 936, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 940, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 952, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 956, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 968, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 972, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 984, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 988, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 1000, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 1004, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 1016, 512, 512},
    {"yosikawa\\g2_01.xtx", 0, 8, kT8, 1020, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 116, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 124, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 244, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 248, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 252, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 368, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 372, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 376, 512, 512},
    {"yosikawa\\seg01.xtx", 0, 8, kT8, 380, 512, 512},
    {"yosikawa\\battle01.xtx", 0, 16, kT8, 32, 128, 64},
    {"yosikawa\\battle01.xtx", 0, 16, kT8, 36, 160, 160},
    {"yosikawa\\battle01.xtx", 0, 16, kT8, 40, 64, 64},
    {"yosikawa\\battle01.xtx", 0, 16, kT8, 44, 128, 160},
    {"yosikawa\\battle01.xtx", 0, 16, kT8, 48, 128, 208},
    {"yosikawa\\battle01.xtx", 0, 16, kT8, 292, 96, 176},
    {"yosikawa\\battle01.xtx", 0, 16, kT8, 300, 160, 192},
    {"yosikawa\\ctrl_pic.xtx", 0, 8, kT8, 648, 512, 512},
    {"yosikawa\\ctrl_pic.xtx", 0, 8, kT8, 652, 512, 512},
    {"yosikawa\\ctrl_pic.xtx", 0, 8, kT8, 664, 512, 512},
    {"yosikawa\\ctrl01.xtx", 0, 8, kT4, 1023, 512, 1024},
    {"yosikawa\\g2_02.xtx", 0, 16, kT8, 520, 240, 80},
    {"yosikawa\\g2_02.xtx", 0, 16, kT8, 524, 192, 144},
    {"yosikawa\\g2_02.xtx", 0, 16, kT8, 536, 240, 128},
    {"yosikawa\\g2_02.xtx", 0, 16, kT8, 540, 192, 144},
    {"omiya\\botan.xtx", 0, 16, kT8, 16, 64, 36},
    {"iwase\\img\\citizen\\ctz_alpha.xtx", 0, 16, kT8, 32, 128, 128},
    {"iwase\\img\\item\\item_alpha.xtx", 0, 16, kT8, 32, 128, 144},
    {"iwase\\img\\door\\door_alpha.xtx", 0, 16, kT8, 32, 80, 66},
};

struct NumberedWindow {
    const char *prefix;
    const char *suffix;
    uint32_t base_block, buffer_width, pixel_format, palette_block, width, height;
};

/* Numbered texture sets sharing a window layout: <prefix><digits><suffix> (lowercase). */
const NumberedWindow kNumberedWindows[] = {
    /* The 50 citizen portraits (main/yg2path.c, iwase\img\citizen\c01.xtx .. c50.xtx), the 18
     * segment item previews (main/ysegf.c, iwase\img\item\item00.xtx .. item17.xtx), and the 18
     * packed segment door thumbnails (main/ysegf.c, iwase\img\door\doorimg.dat#0 .. #17). */
    {"iwase\\img\\citizen\\c", ".xtx", 0, 16, kT8, 32, 128, 128},
    {"iwase\\img\\item\\item", ".xtx", 0, 16, kT8, 32, 128, 144},
    {"iwase\\img\\door\\doorimg.dat#", "", 0, 16, kT8, 32, 80, 66},
};
/* clang-format on */

bool same_path(const std::string &path, const char *line) {
    size_t i = 0;
    for (; i < path.size() && line[i] != 0; i++) {
        if (std::tolower(static_cast<unsigned char>(path[i])) != line[i])
            return false;
    }
    return i == path.size() && line[i] == 0;
}

bool match_numbered_path(const std::string &path, const char *prefix, const char *suffix) {
    const size_t prefix_len = std::strlen(prefix);
    const size_t suffix_len = std::strlen(suffix);
    if (path.size() <= prefix_len + suffix_len)
        return false;
    for (size_t i = 0; i < prefix_len; i++) {
        if (std::tolower(static_cast<unsigned char>(path[i])) != prefix[i])
            return false;
    }
    const size_t suffix_start = path.size() - suffix_len;
    for (size_t i = prefix_len; i < suffix_start; i++) {
        if (path[i] < '0' || path[i] > '9')
            return false;
    }
    for (size_t i = 0; i < suffix_len; i++) {
        if (std::tolower(static_cast<unsigned char>(path[suffix_start + i])) != suffix[i])
            return false;
    }
    return true;
}

} // namespace

void texture_set_windows(const std::string &path, std::vector<zgc::TextureWindow> &windows) {
    for (const SetWindow &line : kWindows) {
        if (!same_path(path, line.path))
            continue;
        zgc::TextureWindow window = {};
        window.base_block = line.base_block;
        window.buffer_width = line.buffer_width;
        window.pixel_format = line.pixel_format;
        window.palette_block = line.palette_block;
        window.x = 0;
        window.y = 0;
        window.width = line.width;
        window.height = line.height;
        windows.push_back(window);
    }
    for (const NumberedWindow &line : kNumberedWindows) {
        if (!match_numbered_path(path, line.prefix, line.suffix))
            continue;
        zgc::TextureWindow window = {};
        window.base_block = line.base_block;
        window.buffer_width = line.buffer_width;
        window.pixel_format = line.pixel_format;
        window.palette_block = line.palette_block;
        window.x = 0;
        window.y = 0;
        window.width = line.width;
        window.height = line.height;
        windows.push_back(window);
    }
}

} // namespace x2
