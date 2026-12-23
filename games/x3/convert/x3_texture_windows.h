/* The pictures that Episode III's drawing code takes from its picture sheets.
 *
 * A picture sheet (.xtx) holds uploads into texture memory. What the game then draws with is a
 * window of that memory: a base, a buffer width, a pixel format and, for an indexed picture, the
 * base of its palette. An upload and the windows read from it need not agree: a file can upload
 * one rectangle of 32-bit words that the drawing code reads as an 8-bit picture with palettes
 * beside it. The upload does not say so, the drawing code does.
 *
 * The table here lists such windows by file, taken from the values the game's code draws with
 * (the file and the function are named at each group). The twin of a sheet gets one image for
 * each window of its file, beside the default images of its uploads. The run time reports a
 * window that a draw asks for and no uploaded set holds (channel x3.draw): that is how a
 * missing line of this table shows. */
#ifndef X3_TEXTURE_WINDOWS_H
#define X3_TEXTURE_WINDOWS_H

#include "engine/zgc_texture_twin.h"

#include <string>
#include <vector>

namespace x3 {

/* Raised with every change of the table, so that the render packs built before it are built again. */
const int kTextureWindowsRevision = 5;

/* Appends the windows of the sheet at path (a game path, with its separators as the pack has
 * them) to the list. */
void texture_set_windows(const std::string &path, std::vector<zgc::TextureWindow> &windows);

} // namespace x3

#endif
