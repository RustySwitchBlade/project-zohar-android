/* A disc image inside a packed file (7z or zip), read without unpacking the file first.
 *
 * An image that the file holds as it is (stored) is read in place. A compressed one can only be
 * unpacked from its beginning, so a thread does that in order, into a ring buffer, and the reads
 * are served from there. This suits the converters, which walk through a disc from its start to
 * its end. A read of something the ring no longer holds starts the unpacking again: slow, but
 * right.
 *
 * What is read to recognise a disc (volume descriptors, directories, the small files of the root)
 * lies far apart on a disc of two layers. It is kept while it passes, for this disc object and
 * for the next one that opens the same file. */
#include "zd_internal.h"

#include "zohar/zlog.h"
#include "zohar/zp.h"

#define MINIZ_NO_ZLIB_COMPATIBLE_NAMES /* they would replace this project's Z_OK */
#include <LzmaDec.h>
#include <miniz.h>

#ifndef _WIN32
#include <unistd.h>
#endif

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

/* What LZMA2 needs of the LZMA decoder, which its header leaves out. */
extern "C" void LzmaDec_InitDicAndState(CLzmaDec *p, BoolInt initDic, BoolInt initState);

namespace zd {

namespace {

PackedSizes g_sizes;

constexpr uint64_t kMostHeader = 1u << 20;       /* a longer table of contents is not read */
constexpr uint64_t kMostDictionary = 512u << 20; /* what a phone can give an unpacker */
constexpr uint64_t kSmallestImage = 64u << 20;   /* of an image that is not named .iso */
constexpr uint32_t kDeflateWindow = TINFL_LZ_DICT_SIZE;

uint32_t le32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) | (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}

/* The CRC-32 of 7z and zip, eight bytes at a time. */
uint32_t crc32_add(uint32_t crc, const uint8_t *p, size_t n) {
    struct Tables {
        uint32_t t[8][256];
        Tables() {
            for (uint32_t i = 0; i < 256; i++) {
                uint32_t c = i;
                for (int k = 0; k < 8; k++)
                    c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
                t[0][i] = c;
            }
            for (uint32_t i = 0; i < 256; i++)
                for (int k = 1; k < 8; k++)
                    t[k][i] = t[0][t[k - 1][i] & 0xFF] ^ (t[k - 1][i] >> 8);
        }
    };
    static const Tables tables;
    const auto &t = tables.t;
    crc = ~crc;
    for (; n >= 8; p += 8, n -= 8) {
        const uint32_t a = le32(p) ^ crc, b = le32(p + 4);
        crc = t[7][a & 0xFF] ^ t[6][(a >> 8) & 0xFF] ^ t[5][(a >> 16) & 0xFF] ^ t[4][a >> 24] ^ t[3][b & 0xFF] ^
              t[2][(b >> 8) & 0xFF] ^ t[1][(b >> 16) & 0xFF] ^ t[0][b >> 24];
    }
    for (; n > 0; p++, n--)
        crc = t[0][(crc ^ *p) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

/* ---- Where the image is in the packed file ---- */

enum class Method { Stored, Lzma, Lzma2, Deflate, Deflate64 };

/* A packed stream, and the image in what it unpacks to. */
struct PackedImageEntry {
    std::string name;
    Method method = Method::Stored;
    uint8_t props[5] = {};
    uint64_t packed_at = 0, packed_size = 0; /* the stream in the file */
    uint64_t skip = 0;                       /* what it unpacks to before the image: other files */
    uint64_t size = 0;                       /* of the image */
    bool has_crc = false;
    uint32_t crc = 0;
    uint32_t mark = 0; /* the checksum of the table of contents, which tells the file from another at its path */
    bool cut = false;  /* the size may be cut to 32 bits: a zip that was written without knowing it */
};

/* Takes numbers out of a header in memory. Past its end it gives zeros and stays failed. */
class Bytes {
  public:
    Bytes(const uint8_t *data, size_t size) : at_(data), left_(size) {}
    bool failed() const { return failed_; }
    size_t left() const { return left_; }
    const uint8_t *take(uint64_t n) {
        if (failed_ || n > left_) {
            failed_ = true;
            left_ = 0;
            return nullptr;
        }
        const uint8_t *p = at_;
        at_ += n;
        left_ -= static_cast<size_t>(n);
        return p;
    }
    uint64_t little(int bytes) {
        const uint8_t *p = take(static_cast<uint64_t>(bytes));
        uint64_t value = 0;
        for (int i = 0; p && i < bytes; i++)
            value |= static_cast<uint64_t>(p[i]) << (8 * i);
        return value;
    }
    uint8_t u8() { return static_cast<uint8_t>(little(1)); }
    uint16_t u16() { return static_cast<uint16_t>(little(2)); }
    uint32_t u32() { return static_cast<uint32_t>(little(4)); }
    uint64_t u64() { return little(8); }
    /* A number of a 7z header: the leading ones of the first byte tell how many bytes follow. */
    uint64_t number() {
        const uint8_t first = u8();
        uint64_t value = 0;
        for (int i = 0; i < 8; i++) {
            const uint8_t mask = static_cast<uint8_t>(0x80 >> i);
            if (!(first & mask))
                return value | static_cast<uint64_t>(first & (mask - 1)) << (8 * i);
            value |= static_cast<uint64_t>(u8()) << (8 * i);
        }
        return value;
    }

  private:
    const uint8_t *at_;
    size_t left_;
    bool failed_ = false;
};

struct NamedFile {
    std::string name;
    uint64_t size;
};

/* The disc image among the files: the only .iso, or when there is none the only large file. -1 for none, or when
 * there are several (the discs of one game, which have to be chosen one by one). */
int pick_image(const std::vector<NamedFile> &files) {
    int iso = -1, large = -1, isos = 0, larges = 0;
    for (size_t i = 0; i < files.size(); i++) {
        const std::string &name = files[i].name;
        const size_t slash = name.find_last_of("/\\");
        const size_t base = slash == std::string::npos ? 0 : slash + 1;
        if (files[i].size == 0 || name.compare(base, 2, "._") == 0) /* folders, and what macOS puts beside a file */
            continue;
        std::string end = name.size() - base > 4 ? name.substr(name.size() - 4) : "";
        for (char &c : end)
            c = static_cast<char>(c >= 'A' && c <= 'Z' ? c + 32 : c);
        if (end == ".iso") {
            iso = static_cast<int>(i);
            isos++;
        }
        if (files[i].size >= kSmallestImage) {
            large = static_cast<int>(i);
            larges++;
        }
    }
    return isos == 1 ? iso : isos == 0 && larges == 1 ? large : -1;
}

/* ---- Unpackers ---- */

/* The packed bytes of a stream, in order. */
class Input {
  public:
    Input(File &file, uint64_t at, uint64_t size) : file_(file), begin_(at), size_(size) {}
    void rewind() {
        next_ = 0;
        at_ = have_ = 0;
        failed_ = false;
    }
    /* Reads on when what was read is used up. False at the end of the stream, or when the file cannot be read. */
    bool fill() {
        if (at_ < have_)
            return true;
        const size_t n = static_cast<size_t>(std::min<uint64_t>(kBuffer, size_ - next_));
        if (n == 0 || failed_)
            return false;
        if (buffer_.empty())
            buffer_.resize(kBuffer);
        if (!file_.read_at(begin_ + next_, buffer_.data(), n)) {
            failed_ = true;
            return false;
        }
        next_ += n;
        at_ = 0;
        have_ = n;
        return true;
    }
    const uint8_t *data() const { return buffer_.data() + at_; }
    size_t size() const { return have_ - at_; }
    void take(size_t n) { at_ += n; }
    bool more_follows() const { return next_ < size_; }
    int byte() { return fill() ? buffer_[at_++] : -1; }
    /* What it means that the unpacker cannot go on. */
    int error() const { return failed_ ? Z_ERROR_IO : Z_ERROR_CORRUPT; }

  private:
    static constexpr size_t kBuffer = 1u << 20;
    File &file_;
    uint64_t begin_, size_, next_ = 0;
    std::vector<uint8_t> buffer_;
    size_t at_ = 0, have_ = 0;
    bool failed_ = false;
};

/* Unpacks a stream in order into a ring. */
class Unpacker {
  public:
    virtual ~Unpacker() = default;
    /* Starts at the beginning of the stream. False without the memory for it. */
    virtual bool start(uint8_t *ring, size_t ring_size) = 0;
    /* Unpacks exactly size bytes to the ring at the place given, which follows the last call's and does not wrap. */
    virtual int unpack(size_t at, size_t size) = 0;
};

void *lzma_alloc(ISzAllocPtr, size_t size) {
    return std::malloc(size);
}
void lzma_free(ISzAllocPtr, void *address) {
    std::free(address);
}
const ISzAlloc kLzmaAlloc = {lzma_alloc, lzma_free};

/* LZMA, with the ring as the decoder's dictionary: the ring is larger than the dictionary the stream asks for, so
 * the decoder finds everything it refers to. */
class LzmaUnpacker final : public Unpacker {
  public:
    LzmaUnpacker(File &file, const PackedImageEntry &e) : input_(file, e.packed_at, e.packed_size) {
        std::memcpy(props_, e.props, sizeof(props_));
        LzmaDec_Construct(&state_);
    }
    ~LzmaUnpacker() override { LzmaDec_FreeProbs(&state_, &kLzmaAlloc); }
    bool start(uint8_t *ring, size_t ring_size) override {
        if (!state_.probs && LzmaDec_AllocateProbs(&state_, props_, sizeof(props_), &kLzmaAlloc) != SZ_OK)
            return false;
        state_.dic = ring;
        state_.dicBufSize = ring_size;
        state_.dicPos = 0;
        LzmaDec_Init(&state_);
        input_.rewind();
        return true;
    }
    int unpack(size_t at, size_t size) override {
        state_.dicPos = at;
        const size_t end = at + size;
        while (state_.dicPos < end) {
            /* Without input the decoder can still have the rest of a match to write. */
            input_.fill();
            const size_t before = state_.dicPos;
            SizeT used = input_.size();
            ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
            if (LzmaDec_DecodeToDic(&state_, end, input_.data(), &used, LZMA_FINISH_ANY, &status) != SZ_OK)
                return Z_ERROR_CORRUPT;
            input_.take(used);
            if (used == 0 && state_.dicPos == before)
                return input_.error();
        }
        return Z_OK;
    }

  private:
    Input input_;
    uint8_t props_[LZMA_PROPS_SIZE];
    CLzmaDec state_;
};

/* LZMA2: chunks of LZMA, or of plain bytes where LZMA did not help, each with a small header that says what of the
 * decoder's state starts anew. */
class Lzma2Unpacker final : public Unpacker {
  public:
    Lzma2Unpacker(File &file, const PackedImageEntry &e, uint32_t dictionary)
        : input_(file, e.packed_at, e.packed_size), dictionary_(dictionary) {
        LzmaDec_Construct(&state_);
    }
    ~Lzma2Unpacker() override { LzmaDec_FreeProbs(&state_, &kLzmaAlloc); }
    bool start(uint8_t *ring, size_t ring_size) override {
        /* Room for the most that the chunks may ask for: lc + lp = 4. */
        const uint8_t props[LZMA_PROPS_SIZE] = {
            4, static_cast<uint8_t>(dictionary_), static_cast<uint8_t>(dictionary_ >> 8),
            static_cast<uint8_t>(dictionary_ >> 16), static_cast<uint8_t>(dictionary_ >> 24)};
        if (!state_.probs && LzmaDec_AllocateProbs(&state_, props, sizeof(props), &kLzmaAlloc) != SZ_OK)
            return false;
        state_.dic = ring;
        state_.dicBufSize = ring_size;
        state_.dicPos = 0;
        LzmaDec_Init(&state_);
        input_.rewind();
        left_ = packed_left_ = 0;
        need_dictionary_ = need_state_ = need_props_ = true;
        return true;
    }
    int unpack(size_t at, size_t size) override {
        state_.dicPos = at;
        const size_t end = at + size;
        while (state_.dicPos < end) {
            if (left_ == 0) {
                const int result = next_chunk();
                if (result != Z_OK)
                    return result;
            }
            const size_t room = std::min<size_t>(left_, end - state_.dicPos);
            const int result = plain_ ? copy(room) : decode(room);
            if (result != Z_OK)
                return result;
        }
        return Z_OK;
    }

  private:
    int next_chunk() {
        const int control = input_.byte();
        if (control <= 0) /* zero ends the stream, which has not given all its bytes */
            return control < 0 ? input_.error() : Z_ERROR_CORRUPT;
        int head[5] = {};
        plain_ = control < 0x80;
        const int reset = plain_ ? 0 : (control >> 5) & 3; /* 1: the state, 2: and new properties, 3: and all */
        const int bytes = plain_ ? 2 : reset >= 2 ? 5 : 4;
        for (int i = 0; i < bytes; i++)
            if ((head[i] = input_.byte()) < 0)
                return input_.error();
        const bool new_dictionary = plain_ ? control == 1 : reset == 3;
        if (plain_ && control > 2)
            return Z_ERROR_CORRUPT;
        left_ = static_cast<uint32_t>(((plain_ ? 0 : control & 0x1F) << 16) + (head[0] << 8) + head[1] + 1);
        if (!plain_)
            packed_left_ = static_cast<uint32_t>((head[2] << 8) + head[3] + 1);
        if (reset >= 2) {
            int props = head[4];
            if (props >= 9 * 5 * 5)
                return Z_ERROR_CORRUPT;
            const int lc = props % 9;
            props /= 9;
            const int lp = props % 5;
            if (lc + lp > 4)
                return Z_ERROR_CORRUPT;
            state_.prop.lc = static_cast<Byte>(lc);
            state_.prop.lp = static_cast<Byte>(lp);
            state_.prop.pb = static_cast<Byte>(props / 5);
            need_props_ = false;
        }
        if ((need_dictionary_ && !new_dictionary) || (!plain_ && (need_props_ || (need_state_ && reset == 0))))
            return Z_ERROR_CORRUPT;
        LzmaDec_InitDicAndState(&state_, new_dictionary, reset != 0);
        need_dictionary_ = false;
        if (plain_ && new_dictionary)
            need_state_ = need_props_ = true; /* the next chunk of LZMA has to bring them */
        else if (reset != 0)
            need_state_ = false;
        return Z_OK;
    }
    int copy(size_t room) {
        if (!input_.fill())
            return input_.error();
        const size_t n = std::min(room, input_.size());
        std::memcpy(state_.dic + state_.dicPos, input_.data(), n);
        input_.take(n);
        /* What the decoder does for the bytes it writes itself. */
        if (state_.checkDicSize == 0 && state_.prop.dicSize - state_.processedPos <= n)
            state_.checkDicSize = state_.prop.dicSize;
        state_.processedPos += static_cast<UInt32>(n);
        state_.dicPos += n;
        left_ -= static_cast<uint32_t>(n);
        return Z_OK;
    }
    int decode(size_t room) {
        ELzmaStatus status = LZMA_STATUS_NOT_SPECIFIED;
        const bool last = room == left_;
        int result = step(state_.dicPos + room, last, status);
        /* The end of a chunk is the end of its packed bytes too. */
        while (result == Z_OK && left_ == 0 && status != LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK)
            result = packed_left_ == 0 ? Z_ERROR_CORRUPT : step(state_.dicPos, true, status);
        return result == Z_OK && left_ == 0 && packed_left_ != 0 ? Z_ERROR_CORRUPT : result;
    }
    int step(size_t limit, bool finish, ELzmaStatus &status) {
        input_.fill();
        const size_t before = state_.dicPos;
        SizeT used = std::min<size_t>(input_.size(), packed_left_);
        if (LzmaDec_DecodeToDic(&state_, limit, input_.data(), &used, finish ? LZMA_FINISH_END : LZMA_FINISH_ANY,
                                &status) != SZ_OK)
            return Z_ERROR_CORRUPT;
        input_.take(used);
        packed_left_ -= static_cast<uint32_t>(used);
        left_ -= static_cast<uint32_t>(state_.dicPos - before);
        if (used == 0 && state_.dicPos == before &&
            (limit > before || status != LZMA_STATUS_MAYBE_FINISHED_WITHOUT_MARK))
            return packed_left_ == 0 ? Z_ERROR_CORRUPT : input_.error();
        return Z_OK;
    }

    Input input_;
    uint32_t dictionary_;
    CLzmaDec state_;
    uint32_t left_ = 0, packed_left_ = 0; /* of the chunk: what it still unpacks to, and its packed bytes */
    bool plain_ = false, need_dictionary_ = true, need_state_ = true, need_props_ = true;
};

/* Deflate, the usual method of zip. miniz wants a window of its own. */
class DeflateUnpacker final : public Unpacker {
  public:
    DeflateUnpacker(File &file, const PackedImageEntry &e) : input_(file, e.packed_at, e.packed_size) {}
    bool start(uint8_t *ring, size_t) override {
        ring_ = ring;
        window_.resize(kDeflateWindow);
        tinfl_init(&state_);
        input_.rewind();
        window_at_ = ready_at_ = ready_ = 0;
        done_ = false;
        return true;
    }
    int unpack(size_t at, size_t size) override {
        uint8_t *out = ring_ + at;
        while (size > 0) {
            if (ready_ == 0) {
                if (done_)
                    return Z_ERROR_CORRUPT;
                input_.fill();
                size_t used = input_.size(), got = kDeflateWindow - window_at_;
                const tinfl_status status =
                    tinfl_decompress(&state_, input_.data(), &used, window_.data(), window_.data() + window_at_, &got,
                                     input_.more_follows() ? TINFL_FLAG_HAS_MORE_INPUT : 0);
                input_.take(used);
                if (status < TINFL_STATUS_DONE || (used == 0 && got == 0 && status != TINFL_STATUS_DONE))
                    return input_.error();
                done_ = status == TINFL_STATUS_DONE;
                ready_at_ = window_at_;
                ready_ = got;
                window_at_ = (window_at_ + got) & (kDeflateWindow - 1);
                continue;
            }
            const size_t n = std::min(ready_, size);
            std::memcpy(out, window_.data() + ready_at_, n);
            out += n;
            size -= n;
            ready_at_ += n;
            ready_ -= n;
        }
        return Z_OK;
    }

  private:
    Input input_;
    uint8_t *ring_ = nullptr;
    std::vector<uint8_t> window_;
    size_t window_at_ = 0, ready_at_ = 0, ready_ = 0; /* where it writes next, and what of it was not handed on */
    bool done_ = false;
    tinfl_decompressor state_;
};

/* Deflate64, which Windows uses for a file of more than 2 GB in a zip: deflate with matches of up to 64 KiB, from up
 * to 64 KiB back. miniz does not know it. It works in the ring itself. */
class Deflate64Unpacker final : public Unpacker {
  public:
    Deflate64Unpacker(File &file, const PackedImageEntry &e) : input_(file, e.packed_at, e.packed_size) {}
    bool start(uint8_t *ring, size_t ring_size) override {
        ring_ = ring;
        ring_size_ = ring_size;
        input_.rewind();
        buffer_ = 0;
        bits_ = 0;
        written_ = 0;
        left_ = distance_ = 0;
        block_ = kNone;
        last_ = false;
        return true;
    }
    int unpack(size_t at, size_t size) override {
        const size_t end = at + size;
        while (at < end) {
            if (left_ == 0 && block_ != kCodes) {
                if (block_ == kStored)
                    block_ = kNone;
                if (last_ || !next_block())
                    return input_.error();
                continue; /* a stored block can be empty */
            }
            size_t n = std::min<size_t>(left_, end - at);
            if (block_ == kStored) {
                /* What the bit buffer still holds comes first. */
                if (bits_ > 0) {
                    ring_[at] = static_cast<uint8_t>(take(8));
                    n = 1;
                } else if (!input_.fill()) {
                    return input_.error();
                } else {
                    n = std::min(n, input_.size());
                    std::memcpy(ring_ + at, input_.data(), n);
                    input_.take(n);
                }
            } else if (left_ > 0) {
                size_t from = at >= distance_ ? at - distance_ : at + ring_size_ - distance_;
                for (size_t i = 0; i < n; i++) {
                    ring_[at + i] = ring_[from];
                    from = from + 1 == ring_size_ ? 0 : from + 1;
                }
            } else {
                const int symbol = decode(letters_);
                if (symbol < 0 || symbol > 285)
                    return input_.error();
                if (symbol == 256) {
                    block_ = kNone;
                    continue;
                }
                if (symbol > 256) {
                    if (!match(symbol - 257))
                        return input_.error();
                    continue;
                }
                ring_[at] = static_cast<uint8_t>(symbol);
                at++;
                written_++;
                continue;
            }
            at += n;
            written_ += n;
            left_ -= static_cast<uint32_t>(n);
        }
        return Z_OK;
    }

  private:
    static constexpr int kFastBits = 10;
    struct Codes {
        uint16_t count[16], symbols[288];
        uint16_t fast[1 << kFastBits]; /* a symbol and in the low four bits its length, 0 for a longer code */
    };
    enum Block { kNone, kStored, kCodes };

    void fill_bits() {
        while (bits_ <= 56) {
            const int byte = input_.byte();
            if (byte < 0)
                return;
            buffer_ |= static_cast<uint64_t>(byte) << bits_;
            bits_ += 8;
        }
    }
    /* The next bits, -1 past the end of the stream. */
    int64_t take(int count) {
        if (bits_ < count)
            fill_bits();
        if (bits_ < count)
            return -1;
        const int64_t value = static_cast<int64_t>(buffer_ & ((1ull << count) - 1));
        buffer_ >>= count;
        bits_ -= count;
        return value;
    }
    static bool build(Codes &codes, const uint8_t *lengths, int count) {
        std::memset(&codes, 0, sizeof(codes));
        for (int i = 0; i < count; i++)
            codes.count[lengths[i]]++;
        codes.count[0] = 0;
        int left = 1, first[16] = {}, code[16] = {};
        for (int n = 1; n < 16; n++) {
            left = left * 2 - codes.count[n];
            if (left < 0)
                return false; /* more codes than there can be */
            if (n < 15) {
                first[n + 1] = first[n] + codes.count[n];
                code[n + 1] = (code[n] + codes.count[n]) * 2;
            }
        }
        for (int i = 0; i < count; i++) {
            const int n = lengths[i];
            if (n == 0)
                continue;
            codes.symbols[first[n]++] = static_cast<uint16_t>(i);
            /* The bits of a code come with the highest first, those of the buffer with the lowest. */
            uint32_t turned = 0;
            for (int k = 0, c = code[n]++; k < n; k++, c >>= 1)
                turned = turned << 1 | (c & 1);
            for (uint32_t at = turned; n <= kFastBits && at < (1u << kFastBits); at += 1u << n)
                codes.fast[at] = static_cast<uint16_t>(i << 4 | n);
        }
        return true;
    }
    int decode(const Codes &codes) {
        if (bits_ < 15)
            fill_bits();
        const uint16_t fast = codes.fast[buffer_ & ((1u << kFastBits) - 1)];
        if (fast != 0 && (fast & 15) <= bits_) {
            buffer_ >>= fast & 15;
            bits_ -= fast & 15;
            return fast >> 4;
        }
        int code = 0, first = 0, index = 0;
        for (int n = 1; n < 16 && n <= bits_; n++) {
            code |= static_cast<int>(buffer_ >> (n - 1) & 1);
            const int count = codes.count[n];
            if (code - count < first) {
                buffer_ >>= n;
                bits_ -= n;
                return codes.symbols[index + (code - first)];
            }
            index += count;
            first = (first + count) << 1;
            code <<= 1;
        }
        return -1;
    }
    bool next_block() {
        const int64_t head = take(3);
        if (head < 0)
            return false;
        last_ = (head & 1) != 0;
        uint8_t lengths[320] = {};
        switch (head >> 1) {
        case 0: {
            take(bits_ % 8);
            const int64_t size = take(16), check = take(16);
            if (check < 0 || (size ^ check) != 0xFFFF)
                return false;
            left_ = static_cast<uint32_t>(size);
            block_ = kStored;
            return true;
        }
        case 1:
            for (int i = 0; i < 288; i++)
                lengths[i] = i < 144 ? 8 : i < 256 ? 9 : i < 280 ? 7 : 8;
            block_ = kCodes;
            build(letters_, lengths, 288);
            std::memset(lengths, 5, 32);
            return build(distances_, lengths, 32);
        case 2: {
            static const uint8_t kOrder[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int64_t counts = take(14);
            if (counts < 0)
                return false;
            const int letters = static_cast<int>(counts & 31) + 257, distances = static_cast<int>(counts >> 5 & 31) + 1;
            for (int i = 0; i < static_cast<int>(counts >> 10) + 4; i++) {
                const int64_t length = take(3);
                if (length < 0)
                    return false;
                lengths[kOrder[i]] = static_cast<uint8_t>(length);
            }
            if (letters > 286 || !build(letters_, lengths, 19))
                return false;
            std::memset(lengths, 0, sizeof(lengths));
            for (int i = 0; i < letters + distances;) {
                const int symbol = decode(letters_);
                if (symbol < 0)
                    return false;
                if (symbol < 16) {
                    lengths[i++] = static_cast<uint8_t>(symbol);
                    continue;
                }
                const int64_t repeat = take(symbol == 16 ? 2 : symbol == 17 ? 3 : 7);
                const int64_t more = repeat + (symbol == 18 ? 11 : 3);
                if (repeat < 0 || (symbol == 16 && i == 0) || i + more > letters + distances)
                    return false;
                const uint8_t length = symbol == 16 ? lengths[i - 1] : 0;
                std::memset(lengths + i, length, static_cast<size_t>(more));
                i += static_cast<int>(more);
            }
            block_ = kCodes;
            return lengths[256] != 0 && build(letters_, lengths, letters) &&
                   build(distances_, lengths + letters, distances);
        }
        default: return false;
        }
    }
    bool match(int length_code) {
        static const uint16_t kLength[29] = {3,  4,  5,  6,  7,  8,  9,  10, 11,  13,  15,  17,  19,  23, 27,
                                             31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 3};
        static const uint8_t kLengthBits[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                                2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 16};
        const int64_t more = take(kLengthBits[length_code]);
        const int code = decode(distances_);
        if (more < 0 || code < 0 || code > 31)
            return false;
        const int extra = code < 4 ? 0 : code / 2 - 1;
        const int64_t further = take(extra);
        if (further < 0)
            return false;
        distance_ = (code < 4 ? static_cast<uint32_t>(code) + 1 : ((2u | (code & 1u)) << extra) + 1) +
                    static_cast<uint32_t>(further);
        left_ = kLength[length_code] + static_cast<uint32_t>(more);
        return distance_ <= written_ && distance_ <= ring_size_;
    }

    Input input_;
    uint8_t *ring_ = nullptr;
    size_t ring_size_ = 0;
    uint64_t buffer_ = 0;
    int bits_ = 0;
    uint64_t written_ = 0;
    uint32_t left_ = 0, distance_ = 0; /* of the match or the stored block */
    Block block_ = kNone;
    bool last_ = false;
    Codes letters_, distances_;
};

/* The dictionary size that a stream asks for, 0 when it has none or its properties make no sense. */
uint32_t dictionary_of(const PackedImageEntry &e) {
    if (e.method == Method::Lzma)
        return e.props[0] < 9 * 5 * 5 ? std::max<uint32_t>(le32(e.props + 1), 1u << 12) : 0;
    if (e.method == Method::Lzma2)
        return e.props[0] < 40 ? (2u | (e.props[0] & 1u)) << (e.props[0] / 2 + 11) : 0;
    return e.method == Method::Deflate64 ? 1u << 16 : 0;
}

std::unique_ptr<Unpacker> make_unpacker(File &file, const PackedImageEntry &e) {
    switch (e.method) {
    case Method::Lzma: return std::make_unique<LzmaUnpacker>(file, e);
    case Method::Lzma2: return std::make_unique<Lzma2Unpacker>(file, e, dictionary_of(e));
    case Method::Deflate: return std::make_unique<DeflateUnpacker>(file, e);
    case Method::Deflate64: return std::make_unique<Deflate64Unpacker>(file, e);
    case Method::Stored: break;
    }
    return nullptr;
}

/* ---- 7z ---- */

enum : uint64_t {
    kEnd = 0,
    kHeader = 1,
    kArchiveProperties = 2,
    kAdditionalStreams = 3,
    kMainStreams = 4,
    kFilesInfo = 5,
    kPackInfo = 6,
    kUnpackInfo = 7,
    kSubStreams = 8,
    kSize = 9,
    kCrc = 10,
    kFolder = 11,
    kUnpackSize = 12,
    kNumUnpackStreams = 13,
    kEmptyStream = 14,
    kNames = 17,
    kEncodedHeader = 23,
};

/* A folder of a 7z is one packed stream (more with some filters) and holds one file or several in a row. */
struct Folder {
    bool simple = false; /* one method and one stream: what is read here */
    uint64_t method = 0;
    std::vector<uint8_t> props;
    uint64_t outs = 1, first_stream = 0, streams = 1;
    uint64_t size = 0;
    uint64_t files = 1;
    bool has_crc = false;
    uint32_t crc = 0;
};

struct Part { /* a file's place in a folder */
    size_t folder;
    uint64_t skip, size;
    bool has_crc;
    uint32_t crc;
};

struct Streams {
    uint64_t packed_at = 0;
    std::vector<uint64_t> packed_sizes;
    std::vector<Folder> folders;
    std::vector<Part> parts;
};

std::vector<bool> read_bits(Bytes &b, size_t count) {
    std::vector<bool> bits(count);
    const uint8_t *p = b.take((count + 7) / 8);
    for (size_t i = 0; p && i < count; i++)
        bits[i] = (p[i / 8] & (0x80 >> (i % 8))) != 0;
    return bits;
}

/* The checksums of count things: which of them have one, then those. */
bool read_crcs(Bytes &b, size_t count, std::vector<bool> &has, std::vector<uint32_t> &crc) {
    has = b.u8() ? std::vector<bool>(count, true) : read_bits(b, count);
    crc.assign(count, 0);
    for (size_t i = 0; i < count && !b.failed(); i++)
        if (has[i])
            crc[i] = b.u32();
    return !b.failed();
}

bool read_folder(Bytes &b, Folder &f) {
    const uint64_t coders = b.number();
    if (coders == 0 || coders > 32)
        return false;
    uint64_t ins = 0, outs = 0;
    for (uint64_t c = 0; c < coders; c++) {
        const uint8_t flags = b.u8();
        const uint8_t *id = b.take(flags & 15);
        f.method = 0;
        for (int i = 0; id && i < (flags & 15); i++)
            f.method = f.method << 8 | id[i];
        uint64_t in = 1, out = 1;
        if (flags & 0x10) {
            in = b.number();
            out = b.number();
        }
        if (flags & 0x20) {
            const uint64_t size = b.number();
            const uint8_t *props = b.take(size);
            if (props)
                f.props.assign(props, props + size);
        }
        if (b.failed() || (flags & 0xC0) || (flags & 15) > 8 || in == 0 || in > 32 || out == 0 || out > 32)
            return false;
        ins += in;
        outs += out;
    }
    for (uint64_t i = 0; i < 2 * (outs - 1); i++)
        b.number(); /* which output goes into which input */
    if (ins < outs)
        return false;
    f.outs = outs;
    f.streams = ins - (outs - 1);
    if (f.streams > 1)
        for (uint64_t i = 0; i < f.streams; i++)
            b.number();
    f.simple = coders == 1 && ins == 1 && outs == 1;
    return !b.failed();
}

/* The packed streams, the folders and the files in them. Every count is held against the bytes that are left, since
 * each thing counted takes one at least: a wrong count cannot ask for more memory than the header's size allows. */
bool read_streams(Bytes &b, Streams &s) {
    uint64_t type = b.number();
    if (type == kPackInfo) {
        s.packed_at = b.number();
        const uint64_t count = b.number();
        if (count > b.left())
            return false;
        for (type = b.number(); type != kEnd && !b.failed(); type = b.number()) {
            if (type == kSize) {
                s.packed_sizes.clear();
                for (uint64_t i = 0; i < count; i++)
                    s.packed_sizes.push_back(b.number());
            } else if (type == kCrc) {
                std::vector<bool> has;
                std::vector<uint32_t> crc;
                if (!read_crcs(b, static_cast<size_t>(count), has, crc))
                    return false;
            } else {
                b.take(b.number());
            }
        }
        type = b.number();
    }
    if (type == kUnpackInfo) {
        if (b.number() != kFolder)
            return false;
        const uint64_t count = b.number();
        if (count > b.left() || b.u8() != 0) /* a list kept elsewhere is not read */
            return false;
        s.folders.resize(static_cast<size_t>(count));
        uint64_t stream = 0;
        for (Folder &f : s.folders) {
            if (!read_folder(b, f))
                return false;
            f.first_stream = stream;
            stream += f.streams;
        }
        if (b.number() != kUnpackSize)
            return false;
        for (Folder &f : s.folders)
            for (uint64_t i = 0; i < f.outs; i++)
                f.size = b.number();
        for (type = b.number(); type != kEnd && !b.failed(); type = b.number()) {
            if (type == kCrc) {
                std::vector<bool> has;
                std::vector<uint32_t> crc;
                if (!read_crcs(b, s.folders.size(), has, crc))
                    return false;
                for (size_t i = 0; i < s.folders.size(); i++) {
                    s.folders[i].has_crc = has[i];
                    s.folders[i].crc = crc[i];
                }
            } else {
                b.take(b.number());
            }
        }
        type = b.number();
    }
    const bool listed = type == kSubStreams; /* the files of the folders. Without the list a folder is a file */
    bool sizes = false;
    if (listed) {
        for (type = b.number(); type != kEnd && type != kSize && type != kCrc && !b.failed(); type = b.number()) {
            if (type == kNumUnpackStreams) {
                for (Folder &f : s.folders)
                    if ((f.files = b.number()) > b.left() + 1)
                        return false;
            } else {
                b.take(b.number());
            }
        }
        sizes = type == kSize;
    } else if (type != kEnd) {
        return false;
    }
    size_t unknown = 0; /* files whose checksum is not their folder's */
    for (size_t i = 0; i < s.folders.size() && !b.failed(); i++) {
        const Folder &f = s.folders[i];
        uint64_t skip = 0;
        for (uint64_t k = 0; k < f.files; k++) {
            const bool last = k + 1 == f.files;
            if (!last && !sizes)
                return false;
            const uint64_t size = last ? f.size - std::min(skip, f.size) : b.number();
            if (b.failed() || skip > f.size || size > f.size - skip)
                return false;
            const bool own = f.files == 1 && f.has_crc;
            s.parts.push_back({i, skip, size, own, own ? f.crc : 0});
            unknown += !own;
            skip += size;
        }
    }
    if (!listed)
        return !b.failed();
    if (type == kSize)
        type = b.number();
    for (; type != kEnd && !b.failed(); type = b.number()) {
        if (type == kCrc) {
            std::vector<bool> has;
            std::vector<uint32_t> crc;
            if (!read_crcs(b, unknown, has, crc))
                return false;
            size_t n = 0;
            for (Part &p : s.parts)
                if (!p.has_crc) {
                    p.has_crc = has[n];
                    p.crc = crc[n++];
                }
        } else {
            b.take(b.number());
        }
    }
    return b.number() == kEnd && !b.failed();
}

/* The packed stream of a folder, when it is one of the methods read here. The image is all it unpacks to. */
bool folder_entry(const File &file, const Streams &s, size_t index, PackedImageEntry &e) {
    if (index >= s.folders.size() || !s.folders[index].simple)
        return false;
    const Folder &f = s.folders[index];
    uint64_t at = 32 + s.packed_at;
    if (s.packed_at > file.size() || f.first_stream >= s.packed_sizes.size())
        return false;
    for (uint64_t i = 0; i < f.first_stream; i++) {
        if (s.packed_sizes[i] > file.size())
            return false;
        at += s.packed_sizes[i];
        if (at > file.size())
            return false;
    }
    e.packed_at = at;
    e.packed_size = s.packed_sizes[f.first_stream];
    if (at > file.size() || e.packed_size > file.size() - at)
        return false;
    switch (f.method) {
    case 0x00: e.method = Method::Stored; break;
    case 0x030101: e.method = Method::Lzma; break;
    case 0x21: e.method = Method::Lzma2; break;
    case 0x040108: e.method = Method::Deflate; break;
    case 0x040109: e.method = Method::Deflate64; break;
    default: return false;
    }
    const size_t props = e.method == Method::Lzma ? 5 : e.method == Method::Lzma2 ? 1 : 0;
    if (f.props.size() < props)
        return false;
    std::copy_n(f.props.begin(), props, e.props);
    e.skip = 0;
    e.size = f.size;
    e.has_crc = f.has_crc;
    e.crc = f.crc;
    return props == 0 || dictionary_of(e) != 0;
}

int read_7z(File &file, const uint8_t *start, PackedImageEntry &e) {
    if (crc32_add(0, start + 12, 20) != le32(start + 8))
        return Z_ERROR_CORRUPT;
    Bytes b(start + 12, 20);
    const uint64_t offset = b.u64(), size = b.u64();
    uint32_t crc = b.u32();
    /* A file that was not copied whole ends before its table of contents, as does the first part of a split one. */
    if (offset > file.size() - 32 || size > file.size() - 32 - offset || size == 0)
        return Z_ERROR_CORRUPT;
    if (size > kMostHeader)
        return Z_ERROR_UNSUPPORTED;
    std::vector<uint8_t> header(static_cast<size_t>(size));
    if (!file.read_at(32 + offset, header.data(), header.size()))
        return Z_ERROR_IO;
    for (int depth = 0;; depth++) {
        if (crc32_add(0, header.data(), header.size()) != crc)
            return Z_ERROR_CORRUPT;
        Bytes h(header.data(), header.size());
        const uint64_t type = h.number();
        Streams s;
        if (type == kEncodedHeader) { /* the table of contents is packed itself */
            PackedImageEntry packed;
            if (depth == 4 || !read_streams(h, s) || !folder_entry(file, s, 0, packed) || !packed.has_crc ||
                packed.size == 0 || packed.size > kMostHeader)
                return Z_ERROR_UNSUPPORTED;
            header.resize(static_cast<size_t>(packed.size));
            if (packed.method == Method::Stored) {
                if (packed.packed_size < packed.size || !file.read_at(packed.packed_at, header.data(), header.size()))
                    return Z_ERROR_CORRUPT;
            } else {
                std::unique_ptr<Unpacker> unpacker = make_unpacker(file, packed);
                if (!unpacker->start(header.data(), header.size()))
                    return Z_ERROR_OUT_OF_MEMORY;
                const int result = unpacker->unpack(0, header.size());
                if (result != Z_OK)
                    return result;
            }
            crc = packed.crc;
            continue;
        }
        if (type != kHeader)
            return Z_ERROR_UNSUPPORTED;
        uint64_t next = h.number();
        if (next == kArchiveProperties) {
            while (h.number() != kEnd && !h.failed())
                h.take(h.number());
            next = h.number();
        }
        if (next != kMainStreams || !read_streams(h, s) || h.number() != kFilesInfo)
            return Z_ERROR_UNSUPPORTED;
        const uint64_t count = h.number();
        if (count > h.left())
            return Z_ERROR_UNSUPPORTED;
        std::vector<NamedFile> files(static_cast<size_t>(count));
        std::vector<bool> empty(files.size());
        for (uint64_t what = h.number(); what != kEnd && !h.failed(); what = h.number()) {
            const uint64_t bytes = h.number();
            const uint8_t *data = h.take(bytes);
            Bytes p(data, data ? static_cast<size_t>(bytes) : 0);
            if (what == kEmptyStream) {
                empty = read_bits(p, files.size());
            } else if (what == kNames) {
                if (p.u8() != 0)
                    return Z_ERROR_UNSUPPORTED;
                for (NamedFile &f : files)
                    for (uint16_t c = p.u16(); c != 0 && !p.failed(); c = p.u16())
                        f.name += static_cast<char>(c < 0x80 ? c : '?');
            }
            if (p.failed())
                return Z_ERROR_UNSUPPORTED;
        }
        std::vector<int> part_of(files.size(), -1);
        size_t part = 0;
        for (size_t i = 0; i < files.size(); i++) {
            if (empty[i])
                continue;
            if (part == s.parts.size())
                return Z_ERROR_UNSUPPORTED;
            files[i].size = s.parts[part].size;
            part_of[i] = static_cast<int>(part++);
        }
        const int image = pick_image(files);
        if (h.failed() || image < 0 || part_of[static_cast<size_t>(image)] < 0)
            return Z_ERROR_UNSUPPORTED;
        const Part &p = s.parts[static_cast<size_t>(part_of[static_cast<size_t>(image)])];
        if (!folder_entry(file, s, p.folder, e))
            return Z_ERROR_UNSUPPORTED;
        e.name = files[static_cast<size_t>(image)].name;
        e.skip = p.skip;
        e.size = p.size;
        e.has_crc = p.has_crc;
        e.crc = p.crc;
        e.mark = crc;
        return Z_OK;
    }
}

/* ---- zip ---- */

int read_zip(File &file, PackedImageEntry &e) {
    /* The last record says where the table of contents is. A comment can follow it. */
    std::vector<uint8_t> tail(static_cast<size_t>(std::min<uint64_t>(file.size(), 22 + 0xFFFF)));
    const uint64_t tail_at = file.size() - tail.size();
    if (tail.size() < 22 || !file.read_at(tail_at, tail.data(), tail.size()))
        return Z_ERROR_IO;
    size_t at = tail.size() - 22 + 1;
    do {
        if (at-- == 0)
            return Z_ERROR_CORRUPT; /* not copied whole */
    } while (le32(&tail[at]) != 0x06054B50 || at + 22 + (tail[at + 20] | tail[at + 21] << 8) > tail.size());
    Bytes end(&tail[at + 4], 18);
    const uint16_t disk = end.u16(), first_disk = end.u16();
    end.u16();
    uint64_t count = end.u16(), size = end.u32(), offset = end.u32();
    const uint64_t end_at = tail_at + at;
    if (count == 0xFFFF || size == 0xFFFFFFFF || offset == 0xFFFFFFFF) {
        /* A file of more than 4 GiB: the true numbers are in a second record, which a third one leads to. */
        uint8_t record[56];
        if (end_at < 20 || !file.read_at(end_at - 20, record, 20) || le32(record) != 0x07064B50)
            return Z_ERROR_CORRUPT;
        const uint64_t record_at = le32(record + 8) | static_cast<uint64_t>(le32(record + 12)) << 32;
        if (!file.read_at(record_at, record, sizeof(record)) || le32(record) != 0x06064B50)
            return Z_ERROR_CORRUPT;
        Bytes big(record + 32, 24);
        count = big.u64();
        size = big.u64();
        offset = big.u64();
    } else if (disk != 0 || first_disk != 0) {
        return Z_ERROR_UNSUPPORTED; /* in several parts */
    }
    if (size > kMostHeader)
        return Z_ERROR_UNSUPPORTED;
    if (offset > file.size() || size > file.size() - offset)
        return Z_ERROR_CORRUPT;
    /* macOS writes no 64-bit records: its sizes and positions past 4 GiB are cut to 32 bits. */
    if (offset + size < end_at && ((end_at - size - offset) & 0xFFFFFFFF) == 0)
        return Z_ERROR_UNSUPPORTED;
    std::vector<uint8_t> contents(static_cast<size_t>(size));
    if (!file.read_at(offset, contents.data(), contents.size()))
        return Z_ERROR_IO;
    struct Entry {
        uint16_t flags, method;
        uint32_t crc;
        uint64_t packed_size, header_at;
        bool wide; /* it has a record of 64-bit numbers */
    };
    std::vector<NamedFile> files;
    std::vector<Entry> entries;
    Bytes b(contents.data(), contents.size());
    for (uint64_t i = 0; i < count && b.left() >= 46; i++) {
        if (b.u32() != 0x02014B50)
            return Z_ERROR_CORRUPT;
        b.u32(); /* versions */
        Entry entry = {};
        entry.flags = b.u16();
        entry.method = b.u16();
        b.u32(); /* date and time */
        entry.crc = b.u32();
        entry.packed_size = b.u32();
        NamedFile f;
        f.size = b.u32();
        const uint16_t name_length = b.u16(), extra_length = b.u16(), comment_length = b.u16();
        b.take(8); /* its part, and attributes */
        entry.header_at = b.u32();
        const uint8_t *name = b.take(name_length);
        const uint8_t *extra = b.take(extra_length);
        b.take(comment_length);
        if (b.failed())
            return Z_ERROR_CORRUPT;
        f.name.assign(reinterpret_cast<const char *>(name), name_length);
        Bytes x(extra, extra_length);
        entry.wide = false;
        while (x.left() >= 4) {
            const uint16_t id = x.u16(), length = x.u16();
            const uint8_t *data = x.take(length);
            if (id != 1 || !data)
                continue;
            entry.wide = true;
            /* Only the numbers that did not fit are here, in this order. */
            Bytes big(data, length);
            if (f.size == 0xFFFFFFFF)
                f.size = big.u64();
            if (entry.packed_size == 0xFFFFFFFF)
                entry.packed_size = big.u64();
            if (entry.header_at == 0xFFFFFFFF)
                entry.header_at = big.u64();
            if (big.failed())
                return Z_ERROR_CORRUPT;
        }
        files.push_back(std::move(f));
        entries.push_back(entry);
    }
    const int image = pick_image(files);
    if (image < 0)
        return Z_ERROR_UNSUPPORTED;
    const Entry &entry = entries[static_cast<size_t>(image)];
    /* With a password, or another method. */
    if ((entry.flags & 1) || (entry.method != 0 && entry.method != 8 && entry.method != 9))
        return Z_ERROR_UNSUPPORTED;
    uint8_t local[30];
    if (entry.header_at > file.size() || !file.read_at(entry.header_at, local, sizeof(local)) ||
        le32(local) != 0x04034B50)
        return Z_ERROR_CORRUPT;
    e.name = files[static_cast<size_t>(image)].name;
    e.method = entry.method == 0 ? Method::Stored : entry.method == 8 ? Method::Deflate : Method::Deflate64;
    e.packed_at = entry.header_at + 30 + (local[26] | local[27] << 8) + (local[28] | local[29] << 8);
    e.packed_size = entry.packed_size;
    e.size = files[static_cast<size_t>(image)].size;
    e.has_crc = true;
    e.crc = entry.crc;
    e.cut = (entry.flags & 8) && !entry.wide && e.method != Method::Stored;
    e.mark = crc32_add(0, contents.data(), contents.size());
    if (e.packed_at > file.size() || e.packed_size > file.size() - e.packed_at)
        return Z_ERROR_CORRUPT;
    return Z_OK;
}

/* ---- What is kept of an image while it passes ---- */

class Kept {
  public:
    explicit Kept(uint64_t image_size) : image_size_(image_size) { add(0, g_sizes.start, Kind::Start, 0, 0); }

    /* Copies a part of the image that is kept whole. */
    bool read(uint64_t at, uint64_t size, void *out) {
        std::lock_guard<std::mutex> lock(mutex_);
        const Range *r = holding(at, size);
        if (r)
            std::memcpy(out, r->data.data() + (at - r->at), static_cast<size_t>(size));
        return r != nullptr;
    }
    /* A piece of the image passes. The pieces come in order, from the start of the image again after start_again. */
    void pass(uint64_t at, const uint8_t *data, size_t size) {
        std::lock_guard<std::mutex> lock(mutex_);
        /* A directory that is complete can name something further on in this same piece. */
        for (size_t i = 0; open_ > 0 && i < ranges_.size(); i++) {
            Range &r = *ranges_[i];
            const uint64_t want = r.at + r.filled;
            if (r.filled == r.data.size() || want < at || want >= at + size)
                continue;
            const size_t n = static_cast<size_t>(std::min<uint64_t>(r.data.size() - r.filled, at + size - want));
            std::memcpy(r.data.data() + r.filled, data + (want - at), n);
            r.filled += n;
            if (r.filled == r.data.size()) {
                open_--;
                look_into(r.kind, r.data.data(), r.data.size(), r.base, r.depth);
            }
        }
    }
    void start_again() {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const std::unique_ptr<Range> &r : ranges_)
            if (r->filled < r->data.size())
                r->filled = 0;
    }

  private:
    enum class Kind { Start, Volume, Directory, File };
    struct Range {
        uint64_t at;
        std::vector<uint8_t> data;
        size_t filled;
        Kind kind;
        uint64_t base; /* the first sector of the layer that positions count from */
        int depth;     /* of a directory: 0 for the root */
    };
    static constexpr uint64_t kMost = 64u << 20; /* kept in all */

    const Range *holding(uint64_t at, uint64_t size) const {
        for (const std::unique_ptr<Range> &r : ranges_)
            if (r->filled == r->data.size() && at >= r->at && size <= r->data.size() &&
                at - r->at <= r->data.size() - size)
                return r.get();
        return nullptr;
    }
    void add(uint64_t at, uint64_t size, Kind kind, uint64_t base, int depth) {
        size = (std::min(size, image_size_) + ZD_SECTOR_SIZE - 1) / ZD_SECTOR_SIZE * ZD_SECTOR_SIZE;
        if (size == 0 || size > g_sizes.keep || at > image_size_ || size > image_size_ - at)
            return;
        if (kind == Kind::Directory && !directories_.insert(at).second) /* a damaged one can name itself */
            return;
        if (const Range *r = holding(at, size)) {
            look_into(kind, r->data.data() + (at - r->at), static_cast<size_t>(size), base, depth);
            return;
        }
        if (bytes_ + size > kMost || ranges_.size() >= 4096)
            return;
        for (const std::unique_ptr<Range> &r : ranges_)
            if (r->at == at && r->data.size() >= size)
                return;
        bytes_ += size;
        open_++;
        ranges_.push_back(
            std::make_unique<Range>(Range{at, std::vector<uint8_t>(static_cast<size_t>(size)), 0, kind, base, depth}));
    }
    void look_into(Kind kind, const uint8_t *data, size_t size, uint64_t base, int depth) {
        if (kind == Kind::Start && size >= 17 * ZD_SECTOR_SIZE) {
            const uint8_t *volume = data + 16 * ZD_SECTOR_SIZE;
            look_into(Kind::Volume, volume, ZD_SECTOR_SIZE, 0, 0);
            /* The second layer's volume, as in zd.cpp. */
            const uint64_t sectors = le32(volume + 80);
            if (std::memcmp(volume, "\1CD001", 6) == 0 && sectors > 16)
                add(sectors * ZD_SECTOR_SIZE, ZD_SECTOR_SIZE, Kind::Volume, sectors - 16, 0);
        } else if (kind == Kind::Volume && std::memcmp(data, "\1CD001", 6) == 0) {
            add((le32(data + 158) + data[157] + base) * ZD_SECTOR_SIZE, le32(data + 166), Kind::Directory, base, 0);
        } else if (kind == Kind::Directory) {
            for (size_t at = 0; at + 34 <= size;) {
                const uint8_t *record = data + at;
                const size_t length = record[0];
                if (length == 0) {
                    at = (at / ZD_SECTOR_SIZE + 1) * ZD_SECTOR_SIZE;
                    continue;
                }
                if (length < 34 || at + length > size || 33u + record[32] > length)
                    return;
                at += length;
                if (record[32] == 1 && record[33] <= 1) /* the directory itself and its parent */
                    continue;
                const bool directory = (record[25] & 2) != 0;
                if (directory ? depth < 8 : depth == 0)
                    add((le32(record + 2) + record[1] + base) * ZD_SECTOR_SIZE, le32(record + 10),
                        directory ? Kind::Directory : Kind::File, base, depth + 1);
            }
        }
    }

    const uint64_t image_size_;
    std::mutex mutex_;
    std::vector<std::unique_ptr<Range>> ranges_;
    std::set<uint64_t> directories_; /* where those are that were looked into, or will be */
    uint64_t bytes_ = 0;
    size_t open_ = 0; /* ranges that are not complete */
};

/* The packed file opened last and what was kept of it: checking a disc and converting it open the file twice. */
struct LastOpened {
    std::mutex mutex;
    std::string path;
    uint64_t size = 0;
    int64_t modified = 0, placed = 0;
    uint32_t mark = 0;
    std::shared_ptr<Kept> kept;
};
LastOpened &last_opened() {
    static LastOpened last;
    return last;
}
/* Nothing of a damaged file may be taken for the good one that comes in its place. */
void forget(const std::shared_ptr<Kept> &kept) {
    LastOpened &last = last_opened();
    std::lock_guard<std::mutex> lock(last.mutex);
    if (last.kept == kept)
        last.kept.reset();
}

/* The most a ring may take: Android gives out more memory than there is, and ends the program that uses it. */
uint64_t most_memory() {
#if defined(_WIN32)
    return UINT64_MAX;
#else
    const long pages = sysconf(_SC_PHYS_PAGES), page = sysconf(_SC_PAGESIZE);
    return pages > 0 && page > 0 ? static_cast<uint64_t>(pages) * static_cast<uint64_t>(page) / 8 : UINT64_MAX;
#endif
}

/* zd_image_mark: two copies of one file have the same table of contents, but did not come here at the same time. */
uint64_t mark_of(const File &file, const PackedImageEntry &e) {
    uint64_t mark = 0;
    for (const uint64_t part : {file.size(), static_cast<uint64_t>(file.modified()),
                                static_cast<uint64_t>(file.placed()), static_cast<uint64_t>(e.mark)}) {
        mark = (mark ^ part) * 0x9E3779B97F4A7C15ull;
        mark ^= mark >> 32;
    }
    return mark | 1;
}

/* ---- The sources ---- */

class StoredImage final : public SectorSource {
  public:
    StoredImage(std::unique_ptr<File> file, const PackedImageEntry &e, ZdWatch watch, void *watch_user)
        : file_(std::move(file)), at_(e.packed_at + e.skip), size_(e.size), has_crc_(e.has_crc), crc_(e.crc),
          mark_(mark_of(*file_, e)), watch_(watch), watch_user_(watch_user) {}
    int kind() const override { return ZD_KIND_PACKED; }
    uint64_t sector_count() const override { return size_ / ZD_SECTOR_SIZE; }
    uint64_t mark() const override { return mark_; }
    /* Unlike an image that is unpacked, this one was not read from its start to its end before. */
    int check() override {
        if (!has_crc_ || checked_)
            return checked_ && !right_ ? Z_ERROR_CORRUPT : Z_OK;
        std::vector<uint8_t> piece(static_cast<size_t>(std::min<uint64_t>(size_, g_sizes.piece)));
        uint32_t crc = 0;
        for (uint64_t at = 0; at < size_;) {
            if (watch_ && !watch_(watch_user_, at, size_))
                return Z_ERROR_BUSY;
            const size_t n = static_cast<size_t>(std::min<uint64_t>(piece.size(), size_ - at));
            if (!file_->read_at(at_ + at, piece.data(), n))
                return Z_ERROR_IO;
            crc = crc32_add(crc, piece.data(), n);
            at += n;
        }
        checked_ = true;
        right_ = crc == crc_;
        return right_ ? Z_OK : Z_ERROR_CORRUPT;
    }
    int read(uint64_t lba, uint32_t count, void *out) override {
        if (lba > sector_count() || count > sector_count() - lba)
            return Z_ERROR_RANGE;
        return file_->read_at(at_ + lba * ZD_SECTOR_SIZE, out, static_cast<size_t>(count) * ZD_SECTOR_SIZE)
                   ? Z_OK
                   : Z_ERROR_IO;
    }

  private:
    std::unique_ptr<File> file_;
    uint64_t at_, size_;
    bool has_crc_, checked_ = false, right_ = false;
    uint32_t crc_;
    uint64_t mark_;
    ZdWatch watch_;
    void *watch_user_;
};

/* The thread and the readers share the ring by these rules, all under the mutex. The thread has unpacked the stream
 * up to unpacked_ and works towards claimed_, at most one piece further. It starts a piece only when what the piece
 * overwrites lies before keep_from_. So the stream from claimed_ - ring size to unpacked_ is in the ring and stays
 * there while the reader that set keep_from_ copies it. Reads come one at a time (the disc object's lock). */
class UnpackedImage final : public SectorSource {
  public:
    UnpackedImage(std::unique_ptr<File> file, PackedImageEntry entry, std::shared_ptr<Kept> kept, bool quick,
                  ZdWatch watch, void *watch_user)
        : file_(std::move(file)), entry_(std::move(entry)), kept_(std::move(kept)), watch_(watch),
          watch_user_(watch_user), total_(entry_.skip + entry_.size), mark_(mark_of(*file_, entry_)) {
        /* No reference goes further back than the stream is long. */
        const uint64_t dictionary = std::min<uint64_t>(dictionary_of(entry_), total_);
        ring_size_ = static_cast<size_t>(dictionary + g_sizes.ahead);
        limit_ = quick ? std::min<uint64_t>(total_, entry_.skip + g_sizes.quick) : total_;
    }
    ~UnpackedImage() override { rest(); }
    bool in_order() const override { return true; }
    uint64_t mark() const override { return mark_; }
    void rest() override {
        if (!thread_.joinable())
            return;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            quit_ = true;
        }
        to_unpacker_.notify_all();
        thread_.join();
        ring_.reset();
        unpacker_.reset();
        unpacked_ = claimed_ = keep_from_ = 0;
        error_ = Z_OK;
        quit_ = false;
    }
    int kind() const override { return ZD_KIND_PACKED; }
    uint64_t sector_count() const override { return entry_.size / ZD_SECTOR_SIZE; }

    int read(uint64_t lba, uint32_t count, void *out) override {
        if (lba > sector_count() || count > sector_count() - lba)
            return Z_ERROR_RANGE;
        uint64_t at = lba * ZD_SECTOR_SIZE;
        uint64_t left = static_cast<uint64_t>(count) * ZD_SECTOR_SIZE;
        uint8_t *dst = static_cast<uint8_t *>(out);
        if (left == 0 || kept_->read(at, left, dst))
            return Z_OK;
        while (left > 0) {
            const size_t n = static_cast<size_t>(std::min<uint64_t>(left, g_sizes.piece));
            const int result = read_stream(entry_.skip + at, n, dst);
            if (result != Z_OK)
                return result;
            at += n;
            dst += n;
            left -= n;
        }
        return Z_OK;
    }

    int check() override {
        if (!entry_.has_crc)
            return Z_OK;
        const int result = read_stream(total_, 0, nullptr);
        if (result != Z_OK)
            return result;
        forget(kept_); /* right or wrong, it was read to its end */
        std::lock_guard<std::mutex> lock(mutex_);
        return crc_ == entry_.crc ? Z_OK : Z_ERROR_CORRUPT;
    }

  private:
    int read_stream(uint64_t at, size_t size, uint8_t *out) {
        if (at + size > limit_)
            return Z_ERROR_RANGE;
        std::unique_lock<std::mutex> lock(mutex_);
        if (!thread_.joinable()) {
            ring_.reset(new (std::nothrow) uint8_t[ring_size_]);
            unpacker_ = make_unpacker(*file_, entry_);
            if (!ring_ || !unpacker_)
                return Z_ERROR_OUT_OF_MEMORY;
            again_ = true;
            try {
                thread_ = std::thread([this] { run(); });
            } catch (const std::system_error &) {
                return Z_ERROR_OUT_OF_MEMORY;
            }
        }
        const uint64_t oldest = claimed_ > ring_size_ ? claimed_ - ring_size_ : 0;
        if (at < oldest) {
            zlog_write(zlog_channel("disc"), ZLOG_INFO, "'%s' is unpacked from its start again (%llu MB back)",
                       entry_.name.c_str(), static_cast<unsigned long long>((unpacked_ - at) >> 20));
            again_ = true;
        }
        keep_from_ = at > g_sizes.back ? at - g_sizes.back : 0;
        to_unpacker_.notify_all();
        const auto ready = [&] { return !again_ && (unpacked_ >= at + size || error_ != Z_OK); };
        const auto began = std::chrono::steady_clock::now();
        do {
            if (watch_) {
                const bool long_wait = std::chrono::steady_clock::now() - began > std::chrono::seconds(1);
                const uint64_t done = again_ ? 0 : std::min(unpacked_, at + size);
                lock.unlock();
                const bool go_on = watch_(watch_user_, long_wait ? done : 0, long_wait ? at + size : 0);
                lock.lock();
                if (!go_on) {
                    keep_from_ = 0; /* the thread rests when the ring is full */
                    return Z_ERROR_BUSY;
                }
            }
        } while (!to_reader_.wait_for(lock, std::chrono::milliseconds(100), ready));
        if (unpacked_ < at + size)
            return error_;
        lock.unlock();
        for (size_t done = 0; done < size;) {
            const size_t from = static_cast<size_t>((at + done) % ring_size_);
            const size_t n = std::min(size - done, ring_size_ - from);
            std::memcpy(out + done, ring_.get() + from, n);
            done += n;
        }
        return Z_OK;
    }

    /* The size of the next piece, 0 while there is nothing to unpack or no room for it. */
    size_t next_piece() const {
        if (error_ != Z_OK || unpacked_ == total_)
            return 0;
        const size_t at = static_cast<size_t>(unpacked_ % ring_size_);
        const size_t n =
            static_cast<size_t>(std::min<uint64_t>(std::min(g_sizes.piece, ring_size_ - at), total_ - unpacked_));
        return unpacked_ + n <= keep_from_ + ring_size_ ? n : 0;
    }

    void run() {
        zp_thread_set_name("unpack");
        std::unique_lock<std::mutex> lock(mutex_);
        for (;;) {
            to_unpacker_.wait(lock, [this] { return quit_ || again_ || next_piece() > 0; });
            if (quit_)
                return;
            if (again_) {
                error_ = unpacker_->start(ring_.get(), ring_size_) ? Z_OK : Z_ERROR_OUT_OF_MEMORY;
                again_ = false;
                unpacked_ = claimed_ = 0;
                crc_ = 0;
                kept_->start_again();
                to_reader_.notify_all();
                continue;
            }
            const size_t n = next_piece();
            const size_t at = static_cast<size_t>(unpacked_ % ring_size_);
            const uint64_t from = unpacked_;
            claimed_ = from + n;
            lock.unlock();
            int result = Z_OK;
            uint32_t crc = crc_; /* only this thread changes it */
            try {
                result = unpacker_->unpack(at, n);
                if (result == Z_OK && from + n > entry_.skip) {
                    const size_t other = from < entry_.skip ? static_cast<size_t>(entry_.skip - from) : 0;
                    crc = crc32_add(crc, ring_.get() + at + other, n - other);
                    kept_->pass(from + other - entry_.skip, ring_.get() + at + other, n - other);
                }
            } catch (const std::bad_alloc &) {
                result = Z_ERROR_OUT_OF_MEMORY;
            }
            if (result != Z_OK)
                forget(kept_);
            lock.lock();
            if (result == Z_OK) {
                unpacked_ = claimed_;
                crc_ = crc;
            } else {
                error_ = result;
                zlog_write(zlog_channel("disc"), ZLOG_ERROR, "'%s' cannot be unpacked past %llu MB (error %d)",
                           entry_.name.c_str(), static_cast<unsigned long long>(from >> 20), result);
            }
            to_reader_.notify_all();
        }
    }

    std::unique_ptr<File> file_; /* the thread's alone once it runs */
    const PackedImageEntry entry_;
    const std::shared_ptr<Kept> kept_;
    const ZdWatch watch_;
    void *const watch_user_;
    const uint64_t total_; /* of the stream, to the image's end */
    const uint64_t mark_;  /* zd_image_mark */
    uint64_t limit_ = 0;   /* and to where it may be read */
    size_t ring_size_ = 0;
    std::unique_ptr<uint8_t[]> ring_;
    std::unique_ptr<Unpacker> unpacker_;
    std::thread thread_;

    std::mutex mutex_;
    std::condition_variable to_unpacker_, to_reader_;
    uint64_t unpacked_ = 0, claimed_ = 0, keep_from_ = 0;
    bool again_ = false, quit_ = false;
    int error_ = Z_OK;
    uint32_t crc_ = 0;
};

} // namespace

void packed_sizes(const PackedSizes &sizes) {
    g_sizes = sizes;
}

std::unique_ptr<SectorSource> open_packed(const char *path, bool quick, ZdWatch watch, void *watch_user, int *error) {
    auto file = std::make_unique<File>();
    if (!file->open(path)) {
        *error = Z_ERROR_NOT_FOUND;
        return nullptr;
    }
    uint8_t start[32];
    PackedImageEntry entry;
    *error = Z_ERROR_FORMAT;
    if (!file->read_at(0, start, sizeof(start)))
        return nullptr;
    if (std::memcmp(start, "7z\xBC\xAF\x27\x1C", 6) == 0)
        *error = read_7z(*file, start, entry);
    else if (std::memcmp(start, "PK\3\4", 4) == 0)
        *error = read_zip(*file, entry);
    const std::string name = zp_is_document(path) ? zp_document_name(path) : path;
    if (*error == Z_ERROR_CORRUPT && name.size() > 4 && name.compare(name.size() - 4, 4, ".001") == 0)
        *error = Z_ERROR_UNSUPPORTED; /* the first part of a file that was split is not a damaged one */
    const char *trouble = nullptr;
    if (*error == Z_OK) {
        const uint64_t dictionary = std::min<uint64_t>(dictionary_of(entry), entry.skip + entry.size);
        if (entry.method == Method::Stored && entry.packed_size < entry.skip + entry.size)
            *error = Z_ERROR_CORRUPT;
        else if (entry.size < 17 * ZD_SECTOR_SIZE)
            *error = Z_ERROR_UNSUPPORTED;
        else if (dictionary > kMostDictionary || dictionary + g_sizes.ahead > most_memory())
            *error = Z_ERROR_UNSUPPORTED, trouble = "it needs too much memory";
    }
    if (*error != Z_OK) {
        if (*error != Z_ERROR_FORMAT)
            zlog_write(zlog_channel("disc"), ZLOG_WARN, "packed file '%s': %s", path,
                       trouble                         ? trouble
                       : *error == Z_ERROR_UNSUPPORTED ? "no single disc image in it that can be read here"
                                                       : "it is damaged or not complete");
        return nullptr;
    }
    static const char *const kMethods[] = {"stored", "LZMA", "LZMA2", "deflate", "deflate64"};
    zlog_write(zlog_channel("disc"), ZLOG_INFO, "packed file '%s': reading '%s' in it (%s, %llu MB of %llu MB)", path,
               entry.name.c_str(), kMethods[static_cast<int>(entry.method)],
               static_cast<unsigned long long>(entry.packed_size >> 20),
               static_cast<unsigned long long>(entry.size >> 20));
    if (entry.method == Method::Stored)
        return std::make_unique<StoredImage>(std::move(file), entry, watch, watch_user);
    std::shared_ptr<Kept> kept;
    {
        LastOpened &last = last_opened();
        std::lock_guard<std::mutex> lock(last.mutex);
        if (!last.kept || last.path != path || last.size != file->size() || last.modified != file->modified() ||
            last.placed != file->placed() || last.mark != entry.mark) {
            last.path = path;
            last.size = file->size();
            last.modified = file->modified();
            last.placed = file->placed();
            last.mark = entry.mark;
            last.kept = std::make_shared<Kept>(entry.size);
        }
        kept = last.kept;
    }
    const bool cut = entry.cut;
    auto source =
        std::make_unique<UnpackedImage>(std::move(file), std::move(entry), std::move(kept), quick, watch, watch_user);
    /* The zips of macOS name a size without what lies above 4 GiB. The disc says itself that it is larger. */
    uint8_t volume[ZD_SECTOR_SIZE];
    if (cut && source->read(16, 1, volume) == Z_OK && std::memcmp(volume, "\1CD001", 6) == 0 &&
        le32(volume + 80) > source->sector_count() + 16) {
        zlog_write(zlog_channel("disc"), ZLOG_WARN, "packed file '%s': it names a wrong size for the image", path);
        *error = Z_ERROR_UNSUPPORTED;
        return nullptr;
    }
    return source;
}

} // namespace zd
