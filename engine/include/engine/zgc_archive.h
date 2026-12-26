/* The games' disc archives: the directory walker and data access across pieces.
 *
 * An archive group is a directory piece (extension n0) followed by data pieces
 * (extensions n1 and up) that the game treats as one run of 2048-byte sectors.
 *
 * The directory is a list of records that walks a tree depth first. The games differ in how
 * a record holds its name. Episode I stores each name whole. The later form stores a name
 * as a change of the name before it at the same depth: a count byte of zero is followed by
 * a whole name that ends with a zero byte, any other count byte keeps the old name and
 * replaces some of its bytes (the low four bits give how many bytes the record carries, the
 * high four bits plus one how many characters before the end of the old name they go). */
#ifndef ZOHAR_ZGC_ARCHIVE_H
#define ZOHAR_ZGC_ARCHIVE_H

#include "zohar/zd.h"
#include "zohar/zfs.h"

#include <cstdint>
#include <string>
#include <vector>

namespace zgc {

enum class ArchiveNames { Whole, Changes };

struct ArchiveFile {
    std::string path;    /* full game path */
    uint32_t sector = 0; /* from the start of the directory piece */
    uint32_t stored_size = 0;
    uint32_t unpacked_size = 0; /* equals stored_size when not packed */
    bool packed = false;
};

class ArchiveGroup {
  public:
    /* Opens a group of a disc by its number, the first digit of its pieces' extension. root is
     * put before every path ("data\" where the tree's root has no record of its own, or
     * empty). Returns a ZError, Z_ERROR_NOT_FOUND when the disc has no piece of the group. */
    int open(ZdDisc *disc, int group, ArchiveNames names, const char *root);
    const std::vector<ArchiveFile> &files() const { return files_; }
    /* The files in the order they lie on the disc, for reading all of them. The directory jumps back and forth: a
     * packed image, which is unpacked while it is read, would start again at each jump back. */
    std::vector<const ArchiveFile *> files_by_position() const;
    uint32_t directory_sectors() const { return directory_sectors_; }
    uint64_t total_sectors() const { return total_sectors_; }
    /* Reads stored bytes of a file. */
    int read(const ArchiveFile &file, uint64_t offset, void *out, size_t size) const;
    /* The directory sectors as they are on the disc: the whole first piece. */
    int read_directory(std::vector<uint8_t> &out) const;
    /* Hash of the directory sectors, part of the disc identification. */
    int directory_hash(uint8_t out[16]) const;

  private:
    struct Piece {
        ZdExtent extent;
        uint64_t first_sector;
    };
    int read_bytes(uint64_t position, void *out, size_t size) const;
    int parse_directory(const std::vector<uint8_t> &directory);

    ZdDisc *disc_ = nullptr;
    std::vector<Piece> pieces_;
    std::vector<ArchiveFile> files_;
    uint32_t directory_sectors_ = 0;
    uint64_t total_sectors_ = 0;
    ArchiveNames names_ = ArchiveNames::Whole;
    std::string root_;
};

/* The end of a run that did not come to the end of a pack of the disc's files. What is complete stays for a run that
 * goes on, but nothing that was read of a damaged image: what came before can be wrong too, and another copy of the
 * disc would go on after it. */
void leave_disc_pack(ZpkWriter *writer, int result);
/* Before a pack gets its name, when the disc was read to its end: an image that has a checksum is checked (zd_check),
 * so that a pack with its final name is made of a whole image. */
int check_whole_disc(ZdDisc *disc, std::string &error);
/* Gives a pack its name. The writer is freed either way. */
int finish_disc_pack(ZpkWriter *writer, const std::string &pack_path, std::string &error);

} // namespace zgc

#endif
