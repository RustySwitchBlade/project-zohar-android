/* Compressed image sources: CSO and ZSO (indexed blocks, deflate or LZ4) and CHD. */
#include "zd_internal.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#include <libchdr/cdrom.h>
#include <libchdr/chd.h>
#include <lz4.h>
#include <miniz.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace zd {

namespace {

uint32_t read_u32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_u64(const uint8_t *p) {
    return read_u32(p) | (static_cast<uint64_t>(read_u32(p + 4)) << 32);
}

/* CSO version 1 and ZSO share one container: a 24-byte header, then a table of
 * block positions. The top bit of a position marks a block stored as it is. */
class IndexedBlocks final : public SectorSource {
  public:
    File file;
    bool lz4 = false;
    uint64_t total_bytes = 0;
    uint32_t block_size = 0;
    uint32_t align_shift = 0;
    std::vector<uint32_t> index;
    std::vector<uint8_t> packed, block;
    uint64_t cached_block = UINT64_MAX;

    int kind() const override { return lz4 ? ZD_KIND_ZSO : ZD_KIND_CSO; }
    uint64_t sector_count() const override { return total_bytes / ZD_SECTOR_SIZE; }

    int load_block(uint64_t number) {
        if (number == cached_block)
            return Z_OK;
        if (number + 1 >= index.size())
            return Z_ERROR_RANGE;
        cached_block = UINT64_MAX;
        uint32_t entry = index[number];
        bool plain = (entry & 0x80000000u) != 0;
        uint64_t start = static_cast<uint64_t>(entry & 0x7FFFFFFFu) << align_shift;
        uint64_t end = static_cast<uint64_t>(index[number + 1] & 0x7FFFFFFFu) << align_shift;
        if (end < start || end - start > packed.size())
            return Z_ERROR_CORRUPT;
        size_t packed_size = static_cast<size_t>(end - start);
        if (plain) {
            /* A stored block holds exactly one block, whatever the padding after it. */
            if (!file.read_at(start, block.data(), block_size))
                return Z_ERROR_IO;
        } else {
            if (!file.read_at(start, packed.data(), packed_size))
                return Z_ERROR_IO;
            if (lz4) {
                /* The packed size may include alignment padding, so a partial decode is accepted. */
                int n = LZ4_decompress_safe_partial(
                    reinterpret_cast<const char *>(packed.data()), reinterpret_cast<char *>(block.data()),
                    static_cast<int>(packed_size), static_cast<int>(block_size), static_cast<int>(block_size));
                if (n != static_cast<int>(block_size))
                    return Z_ERROR_CORRUPT;
            } else {
                size_t n = tinfl_decompress_mem_to_mem(block.data(), block_size, packed.data(), packed_size, 0);
                if (n != block_size)
                    return Z_ERROR_CORRUPT;
            }
        }
        cached_block = number;
        return Z_OK;
    }

    int read(uint64_t lba, uint32_t count, void *out) override {
        uint8_t *dst = static_cast<uint8_t *>(out);
        uint64_t offset = lba * ZD_SECTOR_SIZE;
        uint64_t left = static_cast<uint64_t>(count) * ZD_SECTOR_SIZE;
        if (offset + left > total_bytes)
            return Z_ERROR_RANGE;
        while (left > 0) {
            int result = load_block(offset / block_size);
            if (result != Z_OK)
                return result;
            size_t in_block = static_cast<size_t>(offset % block_size);
            size_t n = static_cast<size_t>(std::min<uint64_t>(left, block_size - in_block));
            std::memcpy(dst, block.data() + in_block, n);
            dst += n;
            offset += n;
            left -= n;
        }
        return Z_OK;
    }
};

class ChdImage final : public SectorSource {
  public:
    chd_file *chd = nullptr;
    std::FILE *file = nullptr; /* read by chd, which does not close it */
    uint32_t hunk_bytes = 0;
    uint32_t unit_bytes = ZD_SECTOR_SIZE;
    uint32_t data_offset = 0;
    uint64_t logical_bytes = 0;
    uint64_t first_unit = 0;
    uint64_t total_sectors = 0;
    std::vector<uint8_t> hunk;
    uint64_t cached_hunk = UINT64_MAX;

    ~ChdImage() override {
        if (chd)
            chd_close(chd);
        if (file)
            std::fclose(file);
    }
    int kind() const override { return ZD_KIND_CHD; }
    uint64_t sector_count() const override { return total_sectors; }

    int read_bytes(uint64_t offset, uint8_t *dst, size_t left) {
        if (offset > logical_bytes || left > logical_bytes - offset)
            return Z_ERROR_RANGE;
        while (left > 0) {
            uint64_t number = offset / hunk_bytes;
            if (number != cached_hunk) {
                cached_hunk = UINT64_MAX;
                /* A drive that is gone is told from damage: what was converted so far is good then. */
                const chd_error result = chd_read(chd, static_cast<uint32_t>(number), hunk.data());
                if (result != CHDERR_NONE)
                    return result == CHDERR_READ_ERROR ? Z_ERROR_IO : Z_ERROR_CORRUPT;
                cached_hunk = number;
            }
            size_t in_hunk = static_cast<size_t>(offset % hunk_bytes);
            size_t n = static_cast<size_t>(std::min<uint64_t>(left, hunk_bytes - in_hunk));
            std::memcpy(dst, hunk.data() + in_hunk, n);
            dst += n;
            offset += n;
            left -= n;
        }
        return Z_OK;
    }

    int read(uint64_t lba, uint32_t count, void *out) override {
        if (lba > total_sectors || count > total_sectors - lba)
            return Z_ERROR_RANGE;
        uint8_t *dst = static_cast<uint8_t *>(out);
        if (unit_bytes == ZD_SECTOR_SIZE && data_offset == 0)
            return read_bytes((first_unit + lba) * ZD_SECTOR_SIZE, dst, static_cast<size_t>(count) * ZD_SECTOR_SIZE);
        for (uint32_t i = 0; i < count; i++) {
            uint64_t unit = first_unit + lba + i;
            int r = read_bytes(unit * unit_bytes + data_offset, dst + static_cast<size_t>(i) * ZD_SECTOR_SIZE,
                               ZD_SECTOR_SIZE);
            if (r != Z_OK)
                return r;
        }
        return Z_OK;
    }
};

bool cd_track_data_offset(const char *type, uint32_t *offset) {
    if (std::strcmp(type, "MODE1") == 0 || std::strcmp(type, "MODE2_FORM1") == 0) {
        *offset = 0;
        return true;
    }
    if (std::strcmp(type, "MODE1_RAW") == 0) {
        *offset = 16;
        return true;
    }
    if (std::strcmp(type, "MODE2_RAW") == 0) {
        *offset = 24;
        return true;
    }
    if (std::strcmp(type, "MODE2") == 0 || std::strcmp(type, "MODE2_FORM_MIX") == 0) {
        *offset = 8;
        return true;
    }
    return false;
}

bool parse_cd_track1(chd_file *chd, uint32_t *data_offset, uint64_t *first_unit, uint64_t *frames_out,
                     std::string *type_out) {
    char meta[512];
    uint32_t meta_len = 0;
    int track = 0;
    unsigned frames = 0, pad = 0, pregap = 0, postgap = 0;
    char type[64] = {}, subtype[64] = {}, pgtype[64] = {}, pgsub[64] = {};

    auto check = [&](bool has_pregap) -> bool {
        if (track != 1 || frames == 0)
            return false;
        if (type_out)
            *type_out = type;
        if (!cd_track_data_offset(type, data_offset))
            return false;
        /* In chdman metadata, a leading 'V' on PGTYPE means the pregap frames are stored verbatim
         * at the start of the track in the CHD, so track data begins after them. */
        if (has_pregap && pgtype[0] == 'V' && pregap > 0 && pregap < frames) {
            *first_unit = pregap;
            *frames_out = frames - pregap;
        } else {
            *first_unit = 0;
            *frames_out = frames;
        }
        return true;
    };

    if (chd_get_metadata(chd, CDROM_TRACK_METADATA2_TAG, 0, meta, sizeof(meta) - 1, &meta_len, nullptr, nullptr) ==
        CHDERR_NONE) {
        meta[std::min<size_t>(meta_len, sizeof(meta) - 1)] = '\0';
        if (std::sscanf(meta, "TRACK:%d TYPE:%63s SUBTYPE:%63s FRAMES:%u PREGAP:%u PGTYPE:%63s PGSUB:%63s POSTGAP:%u",
                        &track, type, subtype, &frames, &pregap, pgtype, pgsub, &postgap) >= 4)
            return check(true);
    }
    if (chd_get_metadata(chd, GDROM_TRACK_METADATA_TAG, 0, meta, sizeof(meta) - 1, &meta_len, nullptr, nullptr) ==
        CHDERR_NONE) {
        meta[std::min<size_t>(meta_len, sizeof(meta) - 1)] = '\0';
        if (std::sscanf(meta,
                        "TRACK:%d TYPE:%63s SUBTYPE:%63s FRAMES:%u PAD:%u PREGAP:%u PGTYPE:%63s PGSUB:%63s POSTGAP:%u",
                        &track, type, subtype, &frames, &pad, &pregap, pgtype, pgsub, &postgap) >= 4)
            return check(true);
    }
    if (chd_get_metadata(chd, CDROM_TRACK_METADATA_TAG, 0, meta, sizeof(meta) - 1, &meta_len, nullptr, nullptr) ==
        CHDERR_NONE) {
        meta[std::min<size_t>(meta_len, sizeof(meta) - 1)] = '\0';
        if (std::sscanf(meta, "TRACK:%d TYPE:%63s SUBTYPE:%63s FRAMES:%u", &track, type, subtype, &frames) == 4)
            return check(false);
    }
    return false;
}

} // namespace

std::unique_ptr<SectorSource> open_cso(const char *path, int *error) {
    auto image = std::make_unique<IndexedBlocks>();
    if (!image->file.open(path)) {
        *error = Z_ERROR_NOT_FOUND;
        return nullptr;
    }
    uint8_t header[24];
    *error = Z_ERROR_FORMAT;
    if (!image->file.read_at(0, header, sizeof(header)))
        return nullptr;
    if (!std::memcmp(header, "ZISO", 4))
        image->lz4 = true;
    else if (std::memcmp(header, "CISO", 4) != 0)
        return nullptr;
    image->total_bytes = read_u64(header + 8);
    image->block_size = read_u32(header + 16);
    uint8_t version = header[20];
    image->align_shift = header[21];
    *error = Z_ERROR_UNSUPPORTED;
    /* Version 2 of CSO mixes LZ4 and deflate blocks and is not handled. */
    if (version > 1 || image->block_size < ZD_SECTOR_SIZE || image->block_size > (1u << 20) ||
        image->block_size % ZD_SECTOR_SIZE != 0 || image->align_shift > 16 || image->total_bytes == 0)
        return nullptr;
    uint64_t blocks = (image->total_bytes + image->block_size - 1) / image->block_size;
    if (blocks > (1u << 26))
        return nullptr;
    std::vector<uint8_t> raw((blocks + 1) * 4);
    *error = Z_ERROR_CORRUPT;
    if (!image->file.read_at(24, raw.data(), raw.size()))
        return nullptr;
    image->index.resize(blocks + 1);
    for (uint64_t i = 0; i <= blocks; i++)
        image->index[i] = read_u32(&raw[i * 4]);
    image->block.resize(image->block_size);
    image->packed.resize(static_cast<size_t>(image->block_size) * 2 + 64);
    *error = Z_OK;
    return image;
}

std::unique_ptr<SectorSource> open_chd(const char *path, int *error) {
    {
        File probe;
        if (!probe.open(path)) {
            *error = Z_ERROR_NOT_FOUND;
            return nullptr;
        }
        uint8_t magic[8];
        if (!probe.read_at(0, magic, 8) || std::memcmp(magic, "MComprHD", 8) != 0) {
            *error = Z_ERROR_FORMAT;
            return nullptr;
        }
    }
    auto image = std::make_unique<ChdImage>();
    chd_error chd_err = CHDERR_FILE_NOT_FOUND;
    if (zp_is_document(path)) {
        image->file = open_image_file(path);
        if (image->file)
            chd_err = chd_open_file(image->file, CHD_OPEN_READ, nullptr, &image->chd);
    } else {
        chd_err = chd_open(path, CHD_OPEN_READ, nullptr, &image->chd);
    }
    if (chd_err != CHDERR_NONE) {
        zlog_write(zlog_channel("disc"), ZLOG_WARN, "chd open failed for '%s': %s", path, chd_error_string(chd_err));
        image->chd = nullptr;
        *error = (chd_err == CHDERR_UNSUPPORTED_VERSION || chd_err == CHDERR_UNSUPPORTED_FORMAT ||
                  chd_err == CHDERR_NOT_SUPPORTED || chd_err == CHDERR_REQUIRES_PARENT)
                     ? Z_ERROR_UNSUPPORTED
                     : Z_ERROR_CORRUPT;
        return nullptr;
    }
    const chd_header *header = chd_get_header(image->chd);
    image->hunk_bytes = header->hunkbytes;
    image->logical_bytes = header->logicalbytes;
    if (image->hunk_bytes == 0 || image->logical_bytes < ZD_SECTOR_SIZE) {
        *error = Z_ERROR_UNSUPPORTED;
        return nullptr;
    }
    image->hunk.resize(image->hunk_bytes);

    if (header->unitbytes == CD_FRAME_SIZE) {
        /* A CD-format CHD (2448-byte frames), which chdman createcd also produces when compressing
         * PS2 DVD ISOs (TYPE:MODE1, 2048 bytes at offset 0) as well as raw CD dumps (MODE1_RAW at
         * offset 16, MODE2_RAW at offset 24, MODE2/MODE2_FORM_MIX at offset 8). */
        image->unit_bytes = CD_FRAME_SIZE;
        const uint64_t max_units = image->logical_bytes / CD_FRAME_SIZE;
        std::string track_type;
        if (parse_cd_track1(image->chd, &image->data_offset, &image->first_unit, &image->total_sectors, &track_type)) {
            if (image->first_unit >= max_units) {
                *error = Z_ERROR_CORRUPT;
                return nullptr;
            }
            image->total_sectors = std::min(image->total_sectors, max_units - image->first_unit);
        } else if (!track_type.empty()) {
            zlog_write(zlog_channel("disc"), ZLOG_WARN, "chd '%s' has unsupported track 1 type '%s'", path,
                       track_type.c_str());
            *error = Z_ERROR_UNSUPPORTED;
            return nullptr;
        } else {
            /* Legacy CD CHD without CHT2/CHTR/CHGD text metadata: probe sector 16 for the ISO 9660
             * primary volume descriptor at the standard user-data offsets. */
            bool found = false;
            for (uint32_t candidate : {0u, 16u, 24u, 8u}) {
                uint8_t sig[6];
                if (max_units > 16 &&
                    image->read_bytes(16ull * CD_FRAME_SIZE + candidate, sig, sizeof(sig)) == Z_OK && sig[0] == 1 &&
                    std::memcmp(sig + 1, "CD001", 5) == 0) {
                    image->data_offset = candidate;
                    image->first_unit = 0;
                    image->total_sectors = max_units;
                    found = true;
                    break;
                }
            }
            if (!found) {
                zlog_write(zlog_channel("disc"), ZLOG_WARN, "chd '%s' (2448-byte units) has no readable data track",
                           path);
                *error = Z_ERROR_UNSUPPORTED;
                return nullptr;
            }
        }
    } else if (header->unitbytes == ZD_SECTOR_SIZE ||
               (header->unitbytes > 0 &&
                (ZD_SECTOR_SIZE % header->unitbytes == 0 || header->unitbytes % ZD_SECTOR_SIZE == 0))) {
        /* DVD CHD (2048-byte units from chdman createdvd) or flat sector-aligned CHD (e.g. 512-byte
         * HD units or older v3/v4 images where libchdr sets unitbytes = hunkbytes). */
        image->unit_bytes = ZD_SECTOR_SIZE;
        image->data_offset = 0;
        image->first_unit = 0;
        image->total_sectors = image->logical_bytes / ZD_SECTOR_SIZE;
    } else {
        zlog_write(zlog_channel("disc"), ZLOG_WARN, "chd '%s' has unsupported unit size %u", path, header->unitbytes);
        *error = Z_ERROR_UNSUPPORTED;
        return nullptr;
    }
    *error = Z_OK;
    return image;
}

} // namespace zd
