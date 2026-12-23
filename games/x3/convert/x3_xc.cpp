#include "x3_xc.h"

#include <cstring>

namespace x3 {

namespace {

uint32_t u16_at(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
}
uint32_t u32_at(const uint8_t *p) {
    return u16_at(p) | (u16_at(p + 2) << 16);
}

/* The output of a stream and the checks of a copy. */
class Output {
  public:
    Output(std::vector<uint8_t> &out, size_t limit) : out_(out), limit_(limit) {
        out_.resize(limit);
        dst_ = out_.data();
    }
    inline bool literal(uint8_t byte) {
        if (pos_ >= limit_)
            return false;
        dst_[pos_++] = byte;
        return true;
    }
    inline bool copy(size_t distance, size_t length) {
        if (distance == 0 || distance > pos_ || length > limit_ - pos_)
            return false;
        uint8_t *dst = dst_ + pos_;
        const uint8_t *src = dst - distance;
        if (distance >= length) {
            std::memcpy(dst, src, length);
        } else if (distance == 1) {
            std::memset(dst, src[0], length);
        } else if (distance >= 8) {
            size_t rem = length;
            while (rem >= 8) {
                std::memcpy(dst, src, 8);
                dst += 8;
                src += 8;
                rem -= 8;
            }
            if (rem)
                std::memcpy(dst, src, rem);
        } else {
            for (size_t i = 0; i < length; i++)
                dst[i] = src[i];
        }
        pos_ += length;
        return true;
    }
    size_t size() const { return pos_; }
    void truncate_to_pos() { out_.resize(pos_); }

  private:
    std::vector<uint8_t> &out_;
    uint8_t *dst_ = nullptr;
    size_t pos_ = 0;
    size_t limit_;
};

} // namespace

bool is_xc(const uint8_t *data, size_t size) {
    return size >= kXcShortHeaderSize && data[0] == 'X' && data[1] == 'c';
}

bool xc_header(const uint8_t *data, size_t size, XcHeader &header, std::string &why) {
    header = XcHeader{};
    if (!is_xc(data, size)) {
        why = "no Xc header";
        return false;
    }
    header.version = static_cast<uint16_t>(u16_at(data + 2));
    header.unpacked_size = u32_at(data + 4);
    header.stored_size = u32_at(data + 8);
    header.section_count = static_cast<int16_t>(u16_at(data + 12));
    const uint32_t tag = u16_at(data + 14);
    header.named = tag == ('X' | ('p' << 8));
    if (!header.named && tag != 0) {
        why = "an unknown tag after the section count";
        return false;
    }
    if (header.version != kXcStored && header.version != kXcLz12 && header.version != kXcLz12B &&
        header.version != kXcLz16 && header.version != kXcLzTwoForms) {
        why = "an unknown version " + std::to_string(header.version);
        return false;
    }
    header.header_size = header.named ? kXcNamedHeaderSize : kXcShortHeaderSize;
    if (header.header_size > size || header.stored_size > size - header.header_size) {
        why = "the stated length runs past the end of the data";
        return false;
    }
    if (header.version == kXcStored && header.stored_size != header.unpacked_size) {
        why = "a stored payload whose sizes differ";
        return false;
    }
    if (header.named) {
        /* The names, one after the other, the rest of the area zero. */
        size_t at = kXcShortHeaderSize;
        const size_t end = kXcNamedHeaderSize;
        for (int16_t n = 0; n < header.section_count; n++) {
            size_t length = 0;
            while (at + length < end && data[at + length] != 0)
                length++;
            if (at + length >= end || length == 0) {
                why = "the name area holds fewer names than the section count";
                return false;
            }
            header.names.emplace_back(reinterpret_cast<const char *>(data + at), length);
            at += length + 1;
        }
        for (; at < end; at++) {
            if (data[at] != 0) {
                why = "the name area holds more than the section count";
                return false;
            }
        }
    }
    return true;
}

size_t xc_length(const uint8_t *data, size_t size) {
    XcHeader header;
    std::string why;
    if (!xc_header(data, size, header, why))
        return 0;
    return header.header_size + header.stored_size;
}

bool xc_decode_stream(uint16_t version, const uint8_t *stream, size_t size, size_t unpacked_size,
                      std::vector<uint8_t> &out, size_t &consumed, std::string &why) {
    const bool twelve = version == kXcLz12 || version == kXcLz12B;
    const bool two_forms = version == kXcLzTwoForms;
    if (!twelve && !two_forms && version != kXcLz16) {
        out.clear();
        consumed = 0;
        why = "not an LZ version";
        return false;
    }
    Output output(out, unpacked_size);
    size_t at = 0;
    auto fail = [&](const char *text) {
        output.truncate_to_pos();
        why = std::string(text) + " at stream byte " + std::to_string(at) + ", output byte " +
              std::to_string(output.size());
        return false;
    };
    bool done = false;
    consumed = 0;
    while (!done) {
        if (at >= size)
            return fail("the stream ends without its end code");
        uint32_t flags = stream[at++];
        for (int bit = 7; bit >= 0 && !done; bit--) {
            if (flags & (1u << bit)) {
                if (at >= size)
                    return fail("a literal past the end of the stream");
                if (!output.literal(stream[at++]))
                    return fail("more output than the header states");
                continue;
            }
            /* A copy: in the form of two forms the next bit gives the form. */
            bool short_form = twelve, last_bit = false;
            if (two_forms) {
                /* A copy on bit 0 has no bit left for its form. The game's decoder reads a zero
                 * there, the long form, and then loses its place in the flag bytes: only the end
                 * code may stand there (it does in 30 field maps). */
                last_bit = bit == 0;
                if (!last_bit) {
                    bit--;
                    short_form = (flags & (1u << bit)) != 0;
                }
            }
            if (short_form) {
                if (size - at < 2)
                    return fail("a copy past the end of the stream");
                const uint32_t first = stream[at], second = stream[at + 1];
                at += 2;
                const size_t length = (first >> 4) + 3;
                size_t distance = ((first & 0xF) << 8) | second;
                if (twelve) {
                    if (distance == 0) {
                        done = true;
                        continue;
                    }
                } else {
                    distance += 1;
                }
                if (!output.copy(distance, length))
                    return fail("a copy outside the output");
                continue;
            }
            if (at >= size)
                return fail("a copy past the end of the stream");
            const size_t count = stream[at++];
            if (count == 0) {
                done = true;
                continue;
            }
            if (last_bit)
                return fail("a copy announced by bit 0 of a flag byte, with no bit left for its form");
            if (size - at < 2)
                return fail("a copy past the end of the stream");
            const size_t distance = u16_at(stream + at) + 1;
            at += 2;
            if (!output.copy(distance, count + 1))
                return fail("a copy outside the output");
        }
    }
    consumed = at;
    if (output.size() != unpacked_size) {
        output.truncate_to_pos();
        why = "the stream ends after " + std::to_string(output.size()) + " bytes, the header states " +
              std::to_string(unpacked_size);
        return false;
    }
    return true;
}

bool xc_unpack(const uint8_t *data, size_t size, std::vector<uint8_t> &out, std::string &why, XcHeader *header_out) {
    XcHeader header;
    if (!xc_header(data, size, header, why))
        return false;
    if (header_out)
        *header_out = header;
    const uint8_t *payload = data + header.header_size;
    if (header.version == kXcStored) {
        out.assign(payload, payload + header.stored_size);
        return true;
    }
    size_t consumed = 0;
    if (!xc_decode_stream(header.version, payload, header.stored_size, header.unpacked_size, out, consumed, why))
        return false;
    if (consumed != header.stored_size) {
        why = "the stream ends at byte " + std::to_string(consumed) + " of " + std::to_string(header.stored_size);
        return false;
    }
    return true;
}

bool xc_sections(const XcHeader &header, const uint8_t *payload, size_t size, std::vector<XcSection> &sections,
                 std::string &why) {
    sections.clear();
    if (!header.named)
        return true;
    const size_t count = header.names.size();
    if (count * 8 > size) {
        why = "the section table runs past the payload";
        return false;
    }
    for (size_t n = 0; n < count; n++) {
        XcSection s;
        s.name = header.names[n];
        s.offset = u32_at(payload + n * 8);
        s.size = u32_at(payload + n * 8 + 4);
        if (s.offset > size || s.size > size - s.offset) {
            why = "the section " + s.name + " runs past the payload";
            return false;
        }
        sections.push_back(s);
    }
    return true;
}

} // namespace x3
