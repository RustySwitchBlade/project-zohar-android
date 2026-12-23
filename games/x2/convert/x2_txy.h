/* The texture file of Episode II ("txy"). Its reader is shared with Episode III and lives in
 * engine/zgc_txy.h: this header gives its names to the converter of Episode II. */
#ifndef ZOHAR_X2_TXY_H
#define ZOHAR_X2_TXY_H

#include "engine/zgc_txy.h"

namespace x2 {

using zgc::is_txy;
using zgc::txy_set_key;
using zgc::txy_set_key_from_file_key;
using zgc::txy_windows;
using zgc::TxyFile;
using zgc::TxyLevelRequest;
using zgc::TxySet;
using zgc::TxySetSource;
using zgc::TxyTexture;
using zgc::TxyUpload;

} // namespace x2

#endif
