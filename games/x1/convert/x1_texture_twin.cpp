#include "x1_texture_twin.h"

#include "x1_font_twin.h"
#include "x1_gsmem.h"
#include "x1_xtx.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <string>

namespace x1 {

namespace {

/* data\yajima\title_obj.xtx, drawn by the title screen (src/ov02/title.c).
 *
 * The title uploads every rectangle of the set with the set's own buffer width at the word
 * address 0xE0000 plus the rectangle's address, which is block 0x3800. The menu labels are
 * then drawn with a texture base of 0x3800, a buffer width of 8 (512 pixels) and 32-bit
 * pixels, so the window starts at block 0 of the set. The label sprites take the texels from
 * (0, 0) to (120, 72): four rows of 18 pixels, one per menu entry. */
const TextureWindow kTitleObjects[] = {
    {0, 8, kPixelFormatCt32, kTextureTwinNoPalette, 0, 0, 120, 72},
};

/* data\\endou\\cfwin.xtx, the window texture of the field, drawn by the window toolkit
 * (src/main/ew_sprt_set_cursor_uv.c).
 *
 * The set is one upload of 512 by 128 pixels with 32 bits each, sent to the word address
 * 0xF0000, which is block 0x3C00. The toolkit samples that memory with a texture base of
 * 0x3C00, a buffer width of 16 (1024 texels) and 8-bit indices, through the palette at
 * block 0x3F78: the palette lies inside the same upload, 0x378 blocks behind its start. Read
 * that way the upload is a sheet of 1024 by 256 texels. The frames take the texels from
 * (0, 0) to (160, 160) and the cursors those from (0, 160) to (128, 208). */
const TextureWindow kFieldWindow[] = {
    {0, 16, kPixelFormatT8, 0x378, 0, 0, 1024, 256},
    /* The credit line that a snapshot carries (src/main/game_pause_disp.c, DrawCredit):
     * texels (256, 27) to (672, 47) of the same window through the palette at block 0x36C. */
    {0, 16, kPixelFormatT8, 0x36C, 0, 0, 1024, 256},
    /* The print module of the menus and the battle (src/main/end_print.c) reads the same
     * window through the palettes of its other text and frame cells. Of those it names, the
     * set holds these three. The others (0x37C, 0x38C, 0x398, 0x39C, 0x3A8, 0x3AC, 0x3B8,
     * 0x3BC) are zero here: they are palettes of menu01.xtx, which the main menu reads into the
     * same buffer (src/main/window_tex_load.c). */
    {0, 16, kPixelFormatT8, 0x368, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x35C, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x358, 0, 0, 1024, 256},
    /* With no palette the print module reads the area as 32-bit pixels in rows of 128, where
     * a save thumbnail of 128 by 112 pixels is put at run time. The twin holds what the set
     * has there, which the thumbnail replaces. */
    {0, 2, kPixelFormatCt32, kTextureTwinNoPalette, 0, 0, 128, 112},
};

/* data\\endou\\menu01.xtx and menu02.xtx, the sheets of the main menu, which the window
 * texture loader reads into the buffer of cfwin.xtx (menu01) or a buffer of their own
 * (menu02), laid out like cfwin.xtx: one upload of 512 by 128 32-bit pixels that the print
 * module reads as 1024 by 256 8-bit texels through the palettes it names, those that the
 * set holds. Each palette of menu01 colours one character's portrait. Blocks 0x358 and 0x35C
 * (and 0x368 of menu01) hold pixels in these sets, not palettes. The upload itself as 32-bit pixels comes last, the image these sets had before
 * they were listed here. */
const TextureWindow kMenuSheet1[] = {
    {0, 16, kPixelFormatT8, 0x378, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x36C, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x37C, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x3BC, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x3B8, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x38C, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x398, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x39C, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x3A8, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x3AC, 0, 0, 1024, 256},
    {0, 2, kPixelFormatCt32, kTextureTwinNoPalette, 0, 0, 128, 112},
    {0, 8, kPixelFormatCt32, kTextureTwinNoPalette, 0, 0, 512, 128},
};
const TextureWindow kMenuSheet2[] = {
    {0, 16, kPixelFormatT8, 0x378, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x36C, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x37C, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x368, 0, 0, 1024, 256},
    {0, 8, kPixelFormatCt32, kTextureTwinNoPalette, 0, 0, 512, 128},
};

/* data\\endou\\umn\\umn00.xtx, the sheet of the U.M.N. terminal (src/ov02), laid out like
 * menu01.xtx: one upload of 512 by 128 32-bit pixels at block 0. The terminal makes it the
 * window texture of its print commands (END_PRINT_CMD_FONT_TEX_CHANGE), which read it as
 * 1024 by 256 8-bit texels through the palettes of the print module's cells. */
const TextureWindow kUmnSheet[] = {
    {0, 16, kPixelFormatT8, 0x378, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x37C, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x36C, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x368, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x38C, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x398, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x39C, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x3A8, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x3AC, 0, 0, 1024, 256}, {0, 16, kPixelFormatT8, 0x3B8, 0, 0, 1024, 256},
    {0, 16, kPixelFormatT8, 0x3BC, 0, 0, 1024, 256},
    {0, 8, kPixelFormatCt32, kTextureTwinNoPalette, 0, 0, 512, 128},
};

/* data\\yajima\\cf_rader00.xtx, the radar of the field (src/main/game_radar.c).
 *
 * The set is one upload of 128 by 128 pixels with 32 bits each and a buffer width of 8,
 * which covers two pages across and four down. The radar samples it from the set's first
 * block with a buffer width of 16 (1024 texels) and 8-bit indices, which reads those pages
 * as 256 by 256 texels, through the palette at block 0x338 for the grid (texels (0, 0) to
 * (128, 128)) or the one at block 0x33C for the side bars (texels (128, 0) to (144, 144)).
 * Both palettes lie inside the upload. */
const TextureWindow kRadar[] = {
    {0, 16, kPixelFormatT8, 0x338, 0, 0, 256, 256},
    {0, 16, kPixelFormatT8, 0x33C, 0, 0, 256, 256},
};

/* data\\yamamoto\\stat\\stat.xtx, the status sheet of the battle (src/ov01/menu.c).
 *
 * Two uploads of 32-bit pixels with a buffer width of 8: 384 by 128 at block 0 and 128 by 80
 * at block 0xC0. The battle sends them to block 0x3800 and its interface reads them as 8-bit
 * indices with a buffer width of 16 (1024 by 256 texels) from the texture bases and through
 * the palettes of the table xtxAdr (src/ov01/data_unit_org_get.c), all inside the second
 * upload. Counted from the set's first block: the status frame from base 0 through 0x2E4
 * (menuStatEnvMake) and its icons through 0x2E0 (menuStatIconEnvMake), the time gauge from
 * base 0xC0 through 0x2F4, 0x2E4 or 0x2D4 (menuATBEnvMake, menuATBEnvPalSet), the faces from
 * base 0x40 through 0x2F0 (menuFaceEnvMake) and the battle font from base 0x80 through 0x2D0
 * (menuFontEnvMake). */
const TextureWindow kBattleStatus[] = {
    {0x000, 16, kPixelFormatT8, 0x2E4, 0, 0, 1024, 256}, {0x000, 16, kPixelFormatT8, 0x2E0, 0, 0, 1024, 256},
    {0x0C0, 16, kPixelFormatT8, 0x2F4, 0, 0, 1024, 256}, {0x0C0, 16, kPixelFormatT8, 0x2E4, 0, 0, 1024, 256},
    {0x0C0, 16, kPixelFormatT8, 0x2D4, 0, 0, 1024, 256}, {0x040, 16, kPixelFormatT8, 0x2F0, 0, 0, 1024, 256},
    {0x080, 16, kPixelFormatT8, 0x2D0, 0, 0, 1024, 256},
};

/* data\\yamamoto\\stat\\manu.xtx, the command menu of the battle (src/ov01/menu.c,
 * menuEnvMake). An upload of 128 by 76 32-bit pixels at block 0 and its palette of 16 by 16 at
 * block 0x40, read like the status sheet from base 0 through the palette at 0x40. */
const TextureWindow kBattleMenu[] = {
    {0x000, 16, kPixelFormatT8, 0x040, 0, 0, 1024, 256},
};

/* data\\yamamoto\\stat\\cur.xtx, the target cursor of the battle (src/ov01/battle_init.c,
 * curEnvMake). The battle sends the set to block 0x3800 and reads 128 by 128 8-bit texels
 * from its first block with a buffer width of 16, through the palette at block 0x20 for an
 * enemy target or the one at block 0x28 for an ally (table xtxAdr, entries 0xF, 0x10 and
 * 0x12). The arrow's six frames and the ground mark are parts of that one picture. */
const TextureWindow kBattleCursor[] = {
    {0x000, 16, kPixelFormatT8, 0x020, 0, 0, 128, 128},
    {0x000, 16, kPixelFormatT8, 0x028, 0, 0, 128, 128},
};

/* The sets of the Network Casino, data\\tanaka (src/ov11/mini_g.c).
 *
 * Each set is uploaded to block 0x3800, where the casino draws from, so the window bases count
 * from the set's first block. A sprite descriptor (SpriteTex) names a palette block (clut_base)
 * and a format, which MakeSprite turns into the texture word: format 0 reads 512 by 512 8-bit
 * texels with a buffer width of 8 from the first block, format 2 reads 256 by 256 8-bit texels
 * with a buffer width of 16 and format 3 reads 1024 by 1024 4-bit texels with a buffer width
 * of 16. Format 1 (4-bit at the descriptor's own base) is in the code but no descriptor uses
 * it. The windows below are the pairs of a set and a palette that the drawing code reaches:
 * which set is uploaded when a descriptor is drawn follows the order of the draw calls. */
#define CASINO_T8(palette) {0, 8, kPixelFormatT8, palette, 0, 0, 512, 512}

/* The menu background, the slot and Nine Reel backgrounds, the poker table and the two
 * exchange screens: one picture each through the palette at block 1020. */
const TextureWindow kCasinoBackground[] = {CASINO_T8(1020)};
/* The parts of the slot machine (base.xtx): the reels through 188, the reel windows through
 * 316, the large digits through 692, the spin and gets-down buttons through 436, the stop
 * buttons, guide points and time bars through 564, the pay table, small digits and labels
 * through 444, the pay lines, bonus bar and reel change panel through 180, the pay windows
 * and lamps through 572 and the Nine Reel symbols through 308. The background of the test
 * mode (BGTEST_Tex) is drawn from the same set through block 1136, which lies behind the set's
 * upload: that window holds no colours (the mode is not reachable). */
const TextureWindow kCasinoBase[] = {
    CASINO_T8(180), CASINO_T8(188), CASINO_T8(308), CASINO_T8(316), CASINO_T8(436),
    CASINO_T8(444), CASINO_T8(564), CASINO_T8(572), CASINO_T8(692), CASINO_T8(1136),
};
/* The menu window, its cursor, the level and exchange labels and the digits of the exchange
 * screens (window.xtx): format 2 through block 564. */
const TextureWindow kCasinoWindow[] = {
    {0, 16, kPixelFormatT8, 564, 0, 0, 256, 256},
};
/* The prize banners of the slot machine (w1.xtx). */
const TextureWindow kCasinoPrizeBanner[] = {CASINO_T8(64)};
/* The help pages of the slot machine and of Nine Reel (help_all.xtx). */
const TextureWindow kCasinoHelp[] = {CASINO_T8(508)};
/* The poker parts (poker_2.xtx): the message window, dialogs, rate table and bonus panel
 * through 1020, the dialog choices and card selectors through 988, the cursor through 1000,
 * the result lamp through 756, the coin frames through 636, the digits through 1016 and the
 * bonus markers and pointers through 1004. */
const TextureWindow kCasinoPoker[] = {
    CASINO_T8(636), CASINO_T8(756), CASINO_T8(988), CASINO_T8(1000), CASINO_T8(1004), CASINO_T8(1016), CASINO_T8(1020),
};
/* The cards of one suit (spade, clover, heart, dia): ranks 1 to 10 through 1016, the court
 * cards through 1020 and the card back through 1004. */
const TextureWindow kCasinoCards[] = {CASINO_T8(1004), CASINO_T8(1016), CASINO_T8(1020)};
/* The data viewer's background and key help (dataviewer.xtx). */
const TextureWindow kCasinoViewer[] = {CASINO_T8(1012)};
/* The 30 sketch previews of the data viewer (sam.xtx): format 3 through block 2046. */
const TextureWindow kCasinoSamples[] = {
    {0, 16, kPixelFormatT4, 2046, 0, 0, 1024, 1024},
};
/* One page of a design sketch (NN_Y1.xtx to NN_W4.xtx, see casino_sketch_windows). */
const TextureWindow kCasinoSketch[] = {CASINO_T8(896)};
#undef CASINO_T8

#define CASINO_SET(name, windows) {"data\\tanaka\\" name, windows, sizeof(windows) / sizeof(windows[0])}

const TextureSetSpec kSpecs[] = {
    CASINO_SET("BG.xtx", kCasinoBackground),
    CASINO_SET("slot_1.xtx", kCasinoBackground),
    CASINO_SET("slot_2.xtx", kCasinoBackground),
    CASINO_SET("poker_1.xtx", kCasinoBackground),
    CASINO_SET("exchange1.xtx", kCasinoBackground),
    CASINO_SET("exchange2.xtx", kCasinoBackground),
    CASINO_SET("base.xtx", kCasinoBase),
    CASINO_SET("window.xtx", kCasinoWindow),
    CASINO_SET("w1.xtx", kCasinoPrizeBanner),
    CASINO_SET("help_all.xtx", kCasinoHelp),
    CASINO_SET("poker_2.xtx", kCasinoPoker),
    CASINO_SET("spade.xtx", kCasinoCards),
    CASINO_SET("clover.xtx", kCasinoCards),
    CASINO_SET("heart.xtx", kCasinoCards),
    CASINO_SET("dia.xtx", kCasinoCards),
    CASINO_SET("dataviewer.xtx", kCasinoViewer),
    CASINO_SET("sam.xtx", kCasinoSamples),
    {"data\\yajima\\title_obj.xtx", kTitleObjects, sizeof(kTitleObjects) / sizeof(kTitleObjects[0])},
    {"data\\endou\\cfwin.xtx", kFieldWindow, sizeof(kFieldWindow) / sizeof(kFieldWindow[0])},
    {"data\\yajima\\cf_rader00.xtx", kRadar, sizeof(kRadar) / sizeof(kRadar[0])},
    {"data\\endou\\menu01.xtx", kMenuSheet1, sizeof(kMenuSheet1) / sizeof(kMenuSheet1[0])},
    {"data\\endou\\menu02.xtx", kMenuSheet2, sizeof(kMenuSheet2) / sizeof(kMenuSheet2[0])},
    {"data\\endou\\umn\\umn00.xtx", kUmnSheet, sizeof(kUmnSheet) / sizeof(kUmnSheet[0])},
    {"data\\yamamoto\\stat\\stat.xtx", kBattleStatus, sizeof(kBattleStatus) / sizeof(kBattleStatus[0])},
    {"data\\yamamoto\\stat\\manu.xtx", kBattleMenu, sizeof(kBattleMenu) / sizeof(kBattleMenu[0])},
    {"data\\yamamoto\\stat\\cur.xtx", kBattleCursor, sizeof(kBattleCursor) / sizeof(kBattleCursor[0])},
};

uint32_t get_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}
uint32_t get_u16(const uint8_t *p) {
    return static_cast<uint32_t>(p[0] | p[1] << 8);
}

} // namespace

const TextureSetSpec *texture_set_specs(size_t &count) {
    count = sizeof(kSpecs) / sizeof(kSpecs[0]);
    return kSpecs;
}

const TextureSetSpec *find_texture_set_spec(const char *path) {
    for (const TextureSetSpec &spec : kSpecs)
        if (!std::strcmp(spec.path, path))
            return &spec;
    return nullptr;
}

const TextureSetSpec *casino_sketch_spec(const char *path) {
    /* data\tanaka\NN_Y1.xtx, NN_Y2.xtx (a tall sketch) and NN_W1.xtx to NN_W4.xtx (a wide one),
     * NN from 01 to 30 (VW_ViewModeInit). */
    static const char kPrefix[] = "data\\tanaka\\";
    static const TextureSetSpec kSketch = {"data\\tanaka\\NN_XX.xtx", kCasinoSketch,
                                           sizeof(kCasinoSketch) / sizeof(kCasinoSketch[0])};
    const size_t prefix = sizeof(kPrefix) - 1;
    if (!path || std::strncmp(path, kPrefix, prefix) != 0 || std::strlen(path) != prefix + 9)
        return nullptr;
    const char *n = path + prefix;
    const int number = (n[0] - '0') * 10 + (n[1] - '0');
    if (!std::isdigit(static_cast<unsigned char>(n[0])) || !std::isdigit(static_cast<unsigned char>(n[1])) ||
        number < 1 || number > 30 || n[2] != '_' || std::strcmp(n + 5, ".xtx") != 0)
        return nullptr;
    if ((n[3] == 'Y' && (n[4] == '1' || n[4] == '2')) || (n[3] == 'W' && n[4] >= '1' && n[4] <= '4'))
        return &kSketch;
    return nullptr;
}

bool monitor_sheet_windows(const TextureSetSource &source, const char *path, std::vector<TextureWindow> &windows) {
    /* The palette of each frame, in blocks from the first palette (clut_1 of unit6003.c). */
    static const uint8_t kFramePalettes[32] = {
        0x00, 0x04, 0x10, 0x14, 0x20, 0x24, 0x30, 0x34, 0x40, 0x44, 0x50, 0x54, 0x60, 0x64, 0x70, 0x74,
        0x08, 0x0c, 0x18, 0x1c, 0x28, 0x2c, 0x38, 0x3c, 0x48, 0x4c, 0x58, 0x5c, 0x68, 0x6c, 0x78, 0x7c,
    };
    const uint32_t kFirstPalette = 0x380, kBufferWidth = 8, kSheetWidth = 512, kSheetHeight = 448;
    const uint32_t kCellWidth = 128, kCellHeight = 112, kCellsAcross = 4, kGridFrames = 12;
    static const char kPrefix[] = "data\\texture\\fm";
    windows.clear();
    std::string name = path ? path : "";
    for (char &c : name)
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if (name.compare(0, sizeof(kPrefix) - 1, kPrefix) != 0 || name.size() < 4 ||
        name.compare(name.size() - 4, 4, ".xtx") != 0)
        return false;
    std::vector<uint32_t> frames;
    for (uint32_t frame = 0; frame < 32; frame++) {
        const TextureWindow palette = {kFirstPalette + kFramePalettes[frame], 1, kPixelFormatCt32, kTextureTwinNoPalette,
                                       0, 0, 16, 16};
        uint8_t rgba[16 * 16 * 4];
        if (!source.covers(palette) || !source.decode(palette, rgba))
            continue;
        bool colored = false;
        for (uint8_t byte : rgba)
            colored |= byte != 0;
        if (colored)
            frames.push_back(frame);
    }
    for (uint32_t frame : frames) {
        TextureWindow w = {0, kBufferWidth, kPixelFormatT8, kFirstPalette + kFramePalettes[frame], 0, 0, kSheetWidth,
                           kSheetHeight};
        if (frames.size() >= kGridFrames) {
            w.x = frame % kCellsAcross * kCellWidth;
            w.y = frame / kCellsAcross * kCellHeight;
            w.width = kCellWidth;
            w.height = kCellHeight;
        }
        if (source.covers_partial(w))
            windows.push_back(w);
    }
    return !windows.empty();
}

bool TextureSetSource::covers_partial(const TextureWindow &w) const {
    if (w.width == 0 || w.height == 0 || w.width > 0xFFFF || w.height > 0xFFFF || w.x > 0xFFFF || w.y > 0xFFFF ||
        w.buffer_width > 0xFFFF)
        return false;
    if (w.pixel_format != kPixelFormatCt32 && w.pixel_format != kPixelFormatT8 && w.pixel_format != kPixelFormatT4)
        return false;
    if (w.pixel_format != kPixelFormatCt32) {
        if (w.palette_block == kTextureTwinNoPalette)
            return false;
        const bool four_bit = w.pixel_format == kPixelFormatT4;
        const TextureWindow palette = {w.palette_block, 1, kPixelFormatCt32, kTextureTwinNoPalette,
                                       0,               0, four_bit ? 8u : 16u, four_bit ? 2u : 16u};
        if (!covers(palette))
            return false;
    }
    bool any_written = false;
    for (uint32_t row = 0;; row += 8) {
        const uint32_t y = w.y + std::min(row, w.height - 1);
        for (uint32_t column = 0;; column += 8) {
            const uint32_t x = w.x + std::min(column, w.width - 1);
            const TexelPlace place = w.pixel_format == kPixelFormatT8   ? place_t8(w.buffer_width, x, y)
                                     : w.pixel_format == kPixelFormatT4 ? place_t4(w.buffer_width, x, y)
                                                                        : place_ct32(w.buffer_width, x, y);
            const uint64_t block = static_cast<uint64_t>(w.base_block) + place.word / TextureMemory::kWordsPerBlock;
            if (block >= written_.size())
                return false;
            any_written |= written_[block] != 0;
            if (column >= w.width - 1)
                break;
        }
        if (row >= w.height - 1)
            break;
    }
    return any_written;
}

bool embedded_set_span(const uint8_t *model, size_t size, size_t &offset, size_t &length) {
    const size_t kModelHeader = 0xB0, kSetHeader = 0x30, kImageHeader = 0x40;
    if (size < kModelHeader || model[0] != 'l' || model[1] != 'e' || model[2] != 'x')
        return false;
    uint64_t start = get_u32(model + 0x6C);
    if (start == 0 || start > size || size - start < kSetHeader)
        return false;
    const uint8_t *set = model + start;
    uint64_t room = size - start;
    uint64_t count = get_u32(set), table = get_u32(set + 4);
    if (table < kSetHeader || table > room || count * 4 > room - table)
        return false;
    uint64_t end = table + count * 4;
    for (uint64_t i = 0; i < count; i++) {
        uint64_t image = get_u32(set + table + i * 4);
        if (image > room || room - image < kImageHeader)
            return false;
        uint64_t packet = get_u32(set + image + 0x14);
        if (packet > room - image - kImageHeader)
            return false;
        end = std::max(end, image + kImageHeader + packet);
    }
    offset = static_cast<size_t>(start);
    length = static_cast<size_t>(end);
    return true;
}

bool TextureSetSource::load_embedded(const uint8_t *set, size_t size, std::string &error) {
    const size_t kSetHeader = 0x30, kImageHeader = 0x40, kPacketHeader = 32;
    reset();
    if (size < kSetHeader) {
        error = "the embedded texture set is shorter than its header";
        return false;
    }
    uint64_t count = get_u32(set), table = get_u32(set + 4);
    if (table < kSetHeader || table > size || count * 4 > size - table) {
        error = "the image table of the embedded texture set is outside it";
        return false;
    }
    for (uint64_t i = 0; i < count; i++) {
        const std::string name = "image " + std::to_string(i) + " of the embedded texture set";
        uint64_t at = get_u32(set + table + i * 4);
        if (at > size || size - at < kImageHeader) {
            error = name + " is outside the set";
            return false;
        }
        const uint8_t *h = set + at;
        Upload u = {get_u32(h + 0x10), get_u32(h + 0x0C), get_u32(h), get_u32(h + 4), get_u32(h + 8)};
        uint64_t packet = get_u32(h + 0x14);
        bool indexed = u.pixel_format == kPixelFormatT8;
        if (!indexed && u.pixel_format != kPixelFormatCt32) {
            error = name + " has a pixel format the converter does not know";
            return false;
        }
        uint64_t pixel_bytes = static_cast<uint64_t>(u.width) * u.height * (indexed ? 1 : 4);
        if (u.width == 0 || u.height == 0 || u.width > 4096 || u.height > 4096 || u.buffer_width == 0 ||
            u.buffer_width > 64 || packet > size - at - kImageHeader || packet < kPacketHeader + pixel_bytes) {
            error = name + " has values out of range";
            return false;
        }
        const uint8_t *pixels = h + kImageHeader + kPacketHeader;
        if (indexed) {
            if (!memory_.write_rect_t8(u.block, u.buffer_width, u.width, u.height, pixels, written_.data(),
                                       &dirty_blocks_)) {
                error = name + " reaches outside the texture memory";
                return false;
            }
        } else {
            if (static_cast<uint64_t>(u.block) * TextureMemory::kWordsPerBlock >= memory_.word_count()) {
                error = name + " reaches outside the texture memory";
                return false;
            }
            const size_t count = static_cast<size_t>(u.width) * u.height;
            std::vector<uint32_t> ct32(count);
            for (size_t n = 0; n < count; n++)
                ct32[n] = get_u32(pixels + n * 4);
            if (!memory_.write_rect_ct32(u.block * TextureMemory::kWordsPerBlock, u.buffer_width, u.width, u.height,
                                         ct32.data(), written_.data(), &dirty_blocks_)) {
                error = name + " reaches outside the texture memory";
                return false;
            }
        }
        uploads_.push_back(u);
    }
    x1::content_key(set, size, key_);
    return true;
}

/* ---- Effect files ---- */

namespace {

/* Room for the lists whose files reserve more than the 512 KiB of the texture area. */
const size_t kEffectMemoryWords = 2 * TextureMemory::kTextureAreaWords;

struct EffectChunk {
    size_t offset = 0;
    uint32_t byte_size = 0, storage_size = 0, kind = 0, id = 0;
    int32_t width = 0, height = 0, bits = 0;
};

/* Walks the chunks the way the game does: the file header and kind 2 are stepped over by
 * their 64 bytes, the kinds the game knows by their size, and the walk stops on the end
 * chunk or on any other kind. Returns true when it stopped on an end chunk. extent is the
 * end of the last header that was read. */
bool walk_effect_chunks(const uint8_t *data, size_t size, std::vector<EffectChunk> *chunks, size_t &extent) {
    size_t at = 0;
    extent = 0;
    while (size >= kEffectChunkHeader && at <= size - kEffectChunkHeader) {
        const uint8_t *h = data + at;
        EffectChunk c;
        c.offset = at;
        c.byte_size = get_u32(h);
        c.storage_size = get_u32(h + 4);
        c.kind = get_u16(h + 8);
        c.id = get_u16(h + 10) & 0xFFu;
        c.width = static_cast<int16_t>(get_u16(h + 12));
        c.height = get_u16(h + 14);
        c.bits = static_cast<int16_t>(get_u16(h + 16));
        extent = at + kEffectChunkHeader;
        if (c.kind == kEffectChunkEnd)
            return true;
        if (c.kind == kEffectChunkFile || c.kind == 2) {
            at += kEffectChunkHeader;
            continue;
        }
        if (c.kind != kEffectChunkPalette && c.kind != kEffectChunkImage && c.kind != kEffectChunkScript &&
            c.kind != kEffectChunkModel && c.kind != kEffectChunkPackImage && c.kind != kEffectChunkTextures &&
            c.kind != kEffectChunkEmbedded)
            return false;
        if (c.byte_size < kEffectChunkHeader || c.byte_size > size - at)
            return false;
        if (chunks)
            chunks->push_back(c);
        at += c.byte_size;
    }
    return false;
}

std::string chunk_name(const uint8_t *header) {
    const char *name = reinterpret_cast<const char *>(header + 0x14);
    return std::string(name, strnlen(name, kEffectChunkHeader - 0x14));
}

/* The image references of one script table. */
void script_table_references(const uint8_t *table, size_t words, std::vector<EffectReference> &out,
                             bool with_models) {
    auto word = [&](size_t i) -> uint32_t { return i < words ? get_u16(table + i * 2) : 0xFFFFu; };
    auto add = [&](uint32_t image, uint32_t palette) {
        if (image == 0 || image >= 0x8000u || ((image & 0x2000u) && !with_models))
            return;
        out.push_back({static_cast<uint16_t>(image), static_cast<uint16_t>(palette)});
    };
    /* The program: only the commands without a jump are followed, which is every command of
     * the shipped scripts. */
    std::vector<uint32_t> schedulers, missiles;
    size_t pc = word(0) < words ? word(word(0)) : words;
    for (int steps = 0; steps < 256 && pc < words; steps++) {
        uint32_t op = word(pc);
        if (op == 60) { /* EFFECT */
            schedulers.push_back(word(pc + 1));
            pc += 2;
        } else if (op == 61) { /* EFFECT2 */
            uint32_t count = std::min<uint32_t>(word(pc + 1), 64);
            for (uint32_t i = 0; i < count; i++)
                schedulers.push_back(word(pc + 2 + i));
            pc += 2 + word(pc + 1);
        } else if (op == 62) { /* EFFECT3 */
            schedulers.push_back(word(pc + 2));
            schedulers.push_back(word(pc + 3));
            pc += 4;
        } else if (op == 71) { /* MISSILE */
            missiles.push_back(word(pc + 1));
            pc += 2;
        } else if (op == 72) { /* MISSILE3 */
            missiles.push_back(word(pc + 2));
            pc += 3;
        } else if (op == 41 || op == 50 || op == 51 || op == 52 || op == 11 || op == 21 || op == 22 || op == 31 ||
                   op == 32 || op == 34) {
            pc += 2;
        } else if (op == 20 || (op >= 23 && op <= 30)) {
            pc += 3;
        } else if (op == 33) {
            pc += 4;
        } else if (op == 12 || op == 13 || op == 14 || op == 15 || op == 42 || op == 53 || op == 54) {
            pc += 1;
        } else {
            break; /* EXIT, RETURN, ERROR, and the commands that jump or carry a string */
        }
    }
    for (uint32_t m : missiles) {
        if (m >= words)
            continue;
        add(word(m + 1), word(m + 2));
        for (uint32_t pair = 0; pair < 3; pair++)
            add(word(m + 4 + pair * 2), word(m + 5 + pair * 2));
    }
    for (uint32_t s : schedulers) {
        if (s >= words)
            continue;
        /* The alter timeline: rows of 18 words, two pairs at word 14. */
        uint32_t alter = word(s + 3);
        for (int rows = 0; rows < 256 && alter < words && word(alter) != 0x400 && word(alter) < 0x8000u; rows++) {
            add(word(alter + 14), word(alter + 15));
            add(word(alter + 16), word(alter + 17));
            alter += 18;
        }
        /* The effect slots: descriptors of three words up to a negative first word. The game
         * uses 32 of them. Each names a command list of six-word records up to a start
         * time of 0x400, of which the game runs 32. A command names a line header, whose
         * first word is the global track table, whose tenth entry is the list of image
         * animation records: four words each, up to an image reference of 0 or less. */
        size_t descriptor = s + 4;
        for (int slots = 0; slots < 32 && word(descriptor) < 0x8000u; slots++, descriptor += 3) {
            size_t command = word(descriptor + 1);
            for (int commands = 0; commands < 32 && command < words && word(command) != 0x400; commands++) {
                size_t line = word(command + 2);
                command += 6;
                if (line >= words)
                    continue;
                size_t global = word(line);
                if (global >= words)
                    continue;
                size_t record = word(global + 9);
                if (record == 0)
                    continue;
                for (int records = 0; records < 256 && record < words; records++, record += 4) {
                    uint32_t image = word(record + 1);
                    if (image == 0 || image >= 0x8000u)
                        break;
                    add(image, word(record + 2));
                }
            }
        }
    }
}

} // namespace

EffectList effect_reference_list(uint32_t reference) {
    /* The order of the tests is the order of the game's lookup. */
    if (reference & 0x100u)
        return kEffectListCommon;
    if (reference & 0x600u)
        return kEffectListOwn;
    if (reference & 0x800u)
        return kEffectListField;
    if (reference & 0x1000u)
        return kEffectListOwn;
    return kEffectListBattle;
}

bool is_effect_file(const uint8_t *data, size_t size) {
    size_t extent = 0;
    return size >= kEffectChunkHeader && get_u16(data + 8) == kEffectChunkFile &&
           walk_effect_chunks(data, size, nullptr, extent);
}

uint64_t effect_lookup_key(const uint8_t *data, size_t size) {
    size_t extent = 0;
    walk_effect_chunks(data, size, nullptr, extent);
    uint64_t hash = 0xCBF29CE484222325ull;
    for (size_t i = 0; i < extent; i++)
        hash = (hash ^ data[i]) * 0x100000001B3ull;
    return hash;
}

std::string effect_lookup_name(uint64_t lookup_key) {
    char text[40];
    std::snprintf(text, sizeof(text), "effect:%016llx", static_cast<unsigned long long>(lookup_key));
    return text;
}

void effect_model_chunks(const uint8_t *data, size_t size, std::vector<EffectModelChunk> &chunks) {
    std::vector<EffectChunk> all;
    size_t extent = 0;
    chunks.clear();
    if (!walk_effect_chunks(data, size, &all, extent))
        return;
    for (const EffectChunk &c : all) {
        if (c.kind != kEffectChunkModel && c.kind != kEffectChunkTextures)
            continue;
        const uint8_t *h = data + c.offset;
        EffectModelChunk m;
        m.kind = c.kind;
        m.offset = static_cast<uint32_t>(c.offset);
        m.data_bytes = c.byte_size - static_cast<uint32_t>(kEffectChunkHeader);
        m.name.assign(reinterpret_cast<const char *>(h + 0x14), strnlen(reinterpret_cast<const char *>(h + 0x14), 44));
        chunks.push_back(std::move(m));
    }
}

std::string effect_chunk_path(uint64_t lookup_key, uint32_t offset) {
    return effect_lookup_name(lookup_key) + "#" + std::to_string(offset);
}

void effect_script_references(const uint8_t *data, size_t size, std::vector<EffectReference> &references,
                              bool with_models) {
    std::vector<EffectChunk> chunks;
    size_t extent = 0;
    walk_effect_chunks(data, size, &chunks, extent);
    for (const EffectChunk &c : chunks) {
        /* An embedded file is a file header, the script chunk and an end chunk. */
        size_t start = c.kind == kEffectChunkScript ? kEffectChunkHeader : 3 * kEffectChunkHeader;
        if ((c.kind != kEffectChunkScript && c.kind != kEffectChunkEmbedded) || c.byte_size < start)
            continue;
        script_table_references(data + c.offset + start, (c.byte_size - start) / 2, references, with_models);
    }
}

void effect_registered_chunks(const uint8_t *data, size_t size, std::vector<EffectChunkEntry> &entries) {
    std::vector<EffectChunk> chunks;
    size_t extent = 0;
    entries.clear();
    walk_effect_chunks(data, size, &chunks, extent);
    for (const EffectChunk &c : chunks) {
        if (entries.size() >= kEffectListEntries)
            break;
        EffectChunkEntry e;
        e.kind = c.kind;
        e.id = c.id;
        e.offset = static_cast<uint32_t>(c.offset);
        entries.push_back(e);
    }
}

const EffectChunkEntry *effect_find_entry(const std::vector<EffectChunkEntry> &entries, uint32_t reference) {
    for (const EffectChunkEntry &e : entries)
        if (e.id == (reference & 0xFFu))
            return &e;
    return nullptr;
}

void effect_own_pairs(const uint8_t *data, size_t size, std::vector<EffectPair> &pairs) {
    std::vector<EffectReference> references;
    effect_script_references(data, size, references);
    for (const EffectReference &r : references) {
        EffectList image = effect_reference_list(r.image), palette = effect_reference_list(r.palette);
        if (image != palette || (image != kEffectListOwn && image != kEffectListBattle))
            continue;
        pairs.push_back({static_cast<uint8_t>(r.image), static_cast<uint8_t>(r.palette)});
    }
}

bool TextureSetSource::load_effect(const uint8_t *data, size_t size, std::string &error) {
    reset(kEffectMemoryWords);
    effect_entries_.clear();
    std::vector<EffectChunk> chunks;
    size_t extent = 0;
    if (size < kEffectChunkHeader || get_u16(data + 8) != kEffectChunkFile ||
        !walk_effect_chunks(data, size, &chunks, extent)) {
        error = "not an effect file: the chunk list does not start with a file header or does not end";
        return false;
    }
    /* The bookkeeping of the image mapper: every chunk takes an entry of the list, images
     * and palettes take texture memory at the running address, counted in words. */
    uint64_t address = 0;
    size_t entries = 0;
    for (const EffectChunk &c : chunks) {
        if (entries >= kEffectListEntries)
            break;
        entries++;
        const bool image = c.kind == kEffectChunkImage || c.kind == kEffectChunkPackImage;
        if (!image && c.kind != kEffectChunkPalette)
            continue;
        EffectEntry e;
        e.kind = image ? kEffectChunkImage : kEffectChunkPalette;
        e.id = c.id;
        e.chunk_offset = static_cast<uint32_t>(c.offset);
        e.width = static_cast<uint16_t>(c.width);
        e.height = static_cast<uint16_t>(c.height);
        e.bits = static_cast<uint16_t>(c.bits);
        e.name = chunk_name(data + c.offset);
        e.block = static_cast<uint32_t>((address & 0xFFFFFFFFu) >> 6) & 0xFFFFu;
        uint64_t reserve;
        uint32_t row_bytes;
        if (!image) {
            row_bytes = e.width * 4;
            reserve = e.bits == 8 ? 256 : 128;
        } else {
            reserve = c.storage_size;
            if (c.bits == 4) {
                row_bytes = static_cast<uint32_t>(c.width >> 1) & 0xFFFFu;
                if (e.height != 0 && e.height * 2 < e.width)
                    reserve *= e.width / (e.height * 2);
            } else if (e.width < e.height) {
                row_bytes =
                    e.width ? (static_cast<uint32_t>(c.width * static_cast<int32_t>(e.height)) / e.width) & 0xFFFFu : 0;
            } else {
                row_bytes = e.width;
            }
            reserve = (reserve & 0xFFFFFFFFu) >> 2;
        }
        e.buffer_width = row_bytes >> 6;
        address += reserve;

        /* The upload. */
        const uint8_t *pixels = data + c.offset + kEffectChunkHeader;
        const size_t room = c.byte_size - kEffectChunkHeader;
        const uint64_t base = static_cast<uint64_t>(e.block) * TextureMemory::kWordsPerBlock;
        if (!image) {
            const uint32_t width = e.bits == 8 ? 16 : 8, height = e.bits == 8 ? 16 : 2;
            if (room < static_cast<size_t>(width) * height * 4) {
                e.problem = "the chunk is shorter than its colors";
            } else {
                uint32_t colors[256];
                const size_t color_count = static_cast<size_t>(width) * height;
                for (size_t i = 0; i < color_count; i++)
                    colors[i] = get_u32(pixels + i * 4);
                if (!memory_.write_rect_ct32(static_cast<uint32_t>(base), 1, width, height, colors, written_.data(),
                                             &dirty_blocks_))
                    e.problem = "the upload reaches outside the texture memory";
                uploads_.push_back({e.block, 1, width, height, kPixelFormatCt32});
            }
        } else if ((e.bits != 4 && e.bits != 8) || e.width == 0 || e.height == 0 || e.width > 1024 || e.height > 1024) {
            e.problem = "a size or a depth the converter does not know";
        } else if (room < static_cast<uint64_t>(e.width) * e.height * e.bits / 8) {
            e.problem = "the chunk is shorter than its pixels";
        } else {
            const bool four_bit = e.bits == 4;
            const bool ok = four_bit
                                ? memory_.write_rect_t4(e.block, e.buffer_width, e.width, e.height, pixels,
                                                        written_.data(), &dirty_blocks_)
                                : memory_.write_rect_t8(e.block, e.buffer_width, e.width, e.height, pixels,
                                                        written_.data(), &dirty_blocks_);
            if (!ok)
                e.problem = "the upload reaches outside the texture memory";
            uploads_.push_back(
                {e.block, e.buffer_width, e.width, e.height, four_bit ? kPixelFormatT4 : kPixelFormatT8});
        }
        effect_entries_.push_back(std::move(e));
    }
    x1::content_key(data, size, key_);
    return true;
}

void effect_windows(const TextureSetSource &source, const std::vector<EffectPair> &pairs,
                    std::vector<TextureWindow> &windows, std::vector<uint32_t> &flags, EffectTwinReport &report) {
    const std::vector<EffectEntry> &entries = source.effect_entries();
    windows.clear();
    flags.clear();
    struct Found {
        TextureWindow window;
        uint32_t flags;
    };
    std::vector<Found> found;
    std::vector<uint32_t> rule(entries.size(), 0); /* per image: the flags of its windows */
    auto window_of = [](const EffectEntry &image, const EffectEntry &palette) {
        return TextureWindow{
            image.block, image.buffer_width, image.bits == 4 ? kPixelFormatT4 : kPixelFormatT8, palette.block, 0, 0,
            image.width, image.height};
    };
    auto add = [&](size_t image, size_t palette, uint32_t flag) {
        TextureWindow w = window_of(entries[image], entries[palette]);
        rule[image] |= flag;
        for (Found &f : found)
            if (texture_window_equal(f.window, w)) {
                f.flags |= flag;
                return;
            }
        found.push_back({w, flag});
    };
    auto usable = [&](size_t i, uint32_t kind) { return entries[i].kind == kind && entries[i].problem.empty(); };
    /* The game's lookup takes the first entry of the list with the id. The ids of a file's
     * chunks are distinct, so an id of another kind of chunk finds nothing here. */
    auto by_id = [&](uint32_t id) -> size_t {
        for (size_t i = 0; i < entries.size(); i++)
            if (entries[i].id == id)
                return i;
        return entries.size();
    };
    std::vector<uint32_t> distinct;
    for (const EffectPair &p : pairs)
        distinct.push_back(static_cast<uint32_t>(p.image) << 8 | p.palette);
    std::sort(distinct.begin(), distinct.end());
    distinct.erase(std::unique(distinct.begin(), distinct.end()), distinct.end());
    for (uint32_t pair : distinct) {
        const EffectPair p = {static_cast<uint8_t>(pair >> 8), static_cast<uint8_t>(pair)};
        size_t image = by_id(p.image), palette = by_id(p.palette);
        if (image == entries.size() || palette == entries.size() || !usable(image, kEffectChunkImage) ||
            !usable(palette, kEffectChunkPalette) || entries[image].bits != entries[palette].bits) {
            report.pairs_refused++;
            continue;
        }
        add(image, palette, kTextureImageEffectScript);
    }
    auto stem = [](const std::string &name, const char *extension) {
        size_t n = std::strlen(extension);
        return name.size() > n && name.compare(name.size() - n, n, extension) == 0 ? name.substr(0, name.size() - n)
                                                                                   : std::string();
    };
    for (size_t i = 0; i < entries.size(); i++) {
        std::string name = stem(entries[i].name, ".bmp");
        if (!usable(i, kEffectChunkImage) || name.empty())
            continue;
        /* The lookup by name takes the first palette of the name. */
        for (size_t k = 0; k < entries.size(); k++)
            if (usable(k, kEffectChunkPalette) && stem(entries[k].name, ".clt") == name) {
                if (entries[k].bits == entries[i].bits)
                    add(i, k, kTextureImageEffectName);
                break;
            }
    }
    for (size_t i = 0; i < entries.size(); i++) {
        if (entries[i].kind == kEffectChunkPalette) {
            report.palettes++;
            continue;
        }
        report.images++;
        if (!entries[i].problem.empty()) {
            report.failed.push_back(entries[i].name + ": " + entries[i].problem);
            continue;
        }
        if (rule[i] == 0) {
            for (size_t k = 0; k < entries.size(); k++)
                if (usable(k, kEffectChunkPalette) && entries[k].bits == entries[i].bits)
                    add(i, k, kTextureImageIndexedGuess);
            if (rule[i] == 0) {
                report.failed.push_back(entries[i].name + ": the file has no palette of " +
                                        std::to_string(entries[i].bits) + " bits");
                continue;
            }
        }
        if (rule[i] & kTextureImageEffectScript)
            report.images_from_scripts++;
        else if (rule[i] & kTextureImageEffectName)
            report.images_from_names++;
        else
            report.images_guessed++;
    }
    std::sort(found.begin(), found.end(),
              [](const Found &a, const Found &b) { return texture_window_less(a.window, b.window); });
    for (const Found &f : found) {
        windows.push_back(f.window);
        flags.push_back(f.flags);
    }
}

bool build_effect_twin(const uint8_t *data, size_t size, const std::vector<EffectPair> &pairs,
                       std::vector<uint8_t> &twin, EffectTwinReport &report, std::string &error) {
    twin.clear();
    thread_local TextureSetSource source;
    if (!source.load_effect(data, size, error))
        return false;
    std::vector<EffectPair> all = pairs;
    effect_own_pairs(data, size, all);
    std::vector<TextureWindow> windows;
    std::vector<uint32_t> flags;
    effect_windows(source, all, windows, flags, report);
    if (windows.empty())
        return true;
    return build_texture_twin(source, windows.data(), flags.data(), windows.size(), twin, error);
}

} // namespace x1
