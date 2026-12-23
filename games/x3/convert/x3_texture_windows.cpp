#include "x3_texture_windows.h"

#include <cctype>

namespace x3 {
namespace {

struct SetWindow {
    const char *path; /* lower case, "**" for the folder of the language */
    uint32_t base_block, buffer_width, pixel_format, palette_block, width, height;
};

const uint32_t kT8 = zgc::kPixelFormatT8;

/* clang-format off */
const SetWindow kWindows[] = {
    /* The menu of the title: ov01/title.c, x3_titleDrawMenu (TITLE_TEX_LABELS, TITLE_TEX_BAR_SELECTED and
     * TITLE_TEX_BAR). One 8-bit picture of the menu names, the disc names and the bars, read with three
     * palettes. */
    {"mnu\\**\\titleobj.xtx", 0, 16, kT8, 0x308, 144, 192},
    {"mnu\\**\\titleobj.xtx", 0, 16, kT8, 0x30C, 144, 192},
    {"mnu\\**\\titleobj.xtx", 0, 16, kT8, 0x318, 144, 192},
};
/* clang-format on */

/* Sheets read with many palettes: one 8-bit picture, 1024 texels to a row of texture memory, with the pictures in its
 * upper rows and the palettes in the rows below. The cells that the drawing code cuts from such a sheet name their
 * palette by its block, in tables of the program and of the interface files. A sheet gets one window for every palette
 * it holds. */
struct PaletteSheet {
    const char *path; /* lower case, '*' for any character */
    uint32_t width, height;
    std::vector<uint32_t> palettes;
};

const PaletteSheet kPaletteSheets[] = {
    /* The sheet of the interface (mnu\us\window0.xtx and the two others): the font of the menus, the window pieces,
     * the icons and the faces (main/windowFrame.c, main/xglFontDraw.c, main/njPlane.c, main/portraitCell.c). */
    {"mnu\\**\\window*.xtx", 1024, 256,
     {776, 780, 792, 796, 800, 804, 808, 812, 816, 820, 824, 828, 840, 844, 856, 860, 864, 868, 872,
      876, 880, 884, 888, 892, 896, 900, 904, 908, 912, 920, 924, 936, 940, 952, 956, 968, 972}},
    /* The sheet of the minigame, which takes the place of the interface's sheet while it runs: its font and the
     * pictures of its records (ov04/transform_pool.c, x3_gRecordImages). */
    {"mg1\\**\\picture.xtx", 512, 256,
     {768, 772, 776, 780, 784, 788, 792, 796, 800, 804, 808, 812, 816, 820, 824, 832, 836, 840, 844, 848, 852, 864, 868,
      880}},
    /* The controller diagram of the controller guide screen (main/controllerScreen.c, x3_controllerScreenDraw). */
    {"mnu\\ctrl.xtx", 256, 256, {776}},
    /* The small location thumbnails of the Segment File (main/segmentFile.c, main/njPlane.c,
     * x3_gNjPlaneSmallRectTable). */
    {"mnu\\segcap.xtx", 492, 256,
     {776, 780, 792, 796, 808, 812, 824, 828, 840, 844, 856, 860, 872, 876, 888}},
    /* The large detail previews of the Segment File (main/segmentFile.c, main/njPlane.c,
     * x3_gNjPlaneLargeRectTable). */
    {"mnu\\itemcap.xtx", 640, 512,
     {1800, 1804, 1816, 1820, 1832, 1836, 1864, 1868, 1880, 1884, 1896, 1900, 1928, 1932, 1944}},
};

/* True when path is the table's path, whatever its case, with any character at a '*'. */
bool same_path(const std::string &path, const char *line) {
    size_t i = 0;

    for (; i < path.size() && line[i] != 0; i++) {
        if (line[i] != '*' && std::tolower((unsigned char)path[i]) != line[i])
            return false;
    }
    return i == path.size() && line[i] == 0;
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
    for (const PaletteSheet &sheet : kPaletteSheets) {
        if (!same_path(path, sheet.path))
            continue;
        for (uint32_t palette : sheet.palettes) {
            zgc::TextureWindow window = {};
            window.base_block = 0;
            window.buffer_width = 16;
            window.pixel_format = kT8;
            window.palette_block = palette;
            window.width = sheet.width;
            window.height = sheet.height;
            windows.push_back(window);
        }
    }
}

} // namespace x3
