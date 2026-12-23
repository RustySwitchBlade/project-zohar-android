/* Reader of the program stream packs of the games' movies. */
#include "zv_pss_reader.h"

#include "zohar/zlog.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace zv_pss {

namespace {

constexpr uint8_t kCodeProgramEnd = 0xB9, kCodePackStart = 0xBA, kCodeSystemHeader = 0xBB, kCodePadding = 0xBE;
constexpr uint32_t kAudioFormatAdpcm = 0x10;
constexpr int kAdpcmBlockBytes = 16;
constexpr int kGapChunkBytes = 16384;
constexpr double kMaxGapBytes = 2.0 * 1024.0 * 1024.0;

bool is_system_start_code(const uint8_t *p) {
    return p[0] == 0 && p[1] == 0 && p[2] == 1 && p[3] >= kCodeProgramEnd;
}

/* Detects the byte offset (0..15) of the first complete 16-byte PS2 ADPCM block inside data.
 * Valid blocks carry filter 0..4 (high nibble of byte 0), shift 0..12 (low nibble of byte 0),
 * and flags 0..7 (byte 1). Returns true when one phase wins decisively over all others. */
bool detect_adpcm_phase(const uint8_t *data, int size, int *out_phase, int *out_margin) {
    if (size < 4 * kAdpcmBlockBytes)
        return false;
    int best_o = -1, best_score = -1, second_score = -1, best_total = 0;
    for (int o = 0; o < kAdpcmBlockBytes; o++) {
        int valid = 0, total = 0;
        for (int i = o; i + 1 < size; i += kAdpcmBlockBytes) {
            uint8_t coding = data[i];
            uint8_t flags = data[i + 1];
            total++;
            if ((coding >> 4) <= 4 && (coding & 0x0F) <= 12 && flags <= 7)
                valid++;
        }
        if (valid > best_score) {
            second_score = best_score;
            best_score = valid;
            best_o = o;
            best_total = total;
        } else if (valid > second_score) {
            second_score = valid;
        }
    }
    int margin = best_score - second_score;
    if (best_total >= 4 && best_score >= best_total - 2 && margin >= 4) {
        *out_phase = best_o;
        *out_margin = margin;
        return true;
    }
    return false;
}

/* Synthesizes silent PS2 ADPCM bytes for stream range [pos, pos + len). Complete 16-byte blocks
 * and any block whose header starts inside the gap receive coding byte 0x0C (filter 0, shift 12)
 * and flag byte 0x00, attenuating any partial tail nibbles at the start of the resumed packet. */
void fill_adpcm_silence(uint8_t *dst, int64_t pos, int len) {
    std::memset(dst, 0, static_cast<size_t>(len));
    int64_t rem = pos & (kAdpcmBlockBytes - 1);
    int64_t first_block = rem == 0 ? pos : (pos + kAdpcmBlockBytes - rem);
    for (int64_t b = first_block; b < pos + len; b += kAdpcmBlockBytes)
        dst[b - pos] = 0x0C;
}

int log_channel() {
    static const int channel = zlog_channel("video");
    return channel;
}

uint32_t le32(const uint8_t *p) {
    return static_cast<uint32_t>(p[0]) | static_cast<uint32_t>(p[1]) << 8 | static_cast<uint32_t>(p[2]) << 16 |
           static_cast<uint32_t>(p[3]) << 24;
}

/* The 33-bit time stamp of a PES header: 3, 15 and 15 bits, each followed by a marker bit. */
int64_t time_stamp(const uint8_t *p) {
    return static_cast<int64_t>(p[0] >> 1 & 7) << 30 | static_cast<int64_t>(p[1]) << 22 |
           static_cast<int64_t>(p[2] >> 1) << 15 | static_cast<int64_t>(p[3]) << 7 | static_cast<int64_t>(p[4] >> 1);
}

} // namespace

PackReader::PackReader(ZfsFile *file) : file_(file), file_size_(zfs_size(file)), buf_(kBufferCapacity) {}

void PackReader::rewind() {
    next_offset_ = 0;
    buf_offset_ = 0;
    buf_bytes_ = 0;
    cursor_ = 0;
    ended_ = false;
    resyncing_ = false;
    unbounded_video_id_ = 0;
}

void PackReader::warn_skipped(int64_t offset) {
    if (!warned_skipped_) {
        warned_skipped_ = true;
        zlog_write(log_channel(), ZLOG_WARN, "PSS stream: skipping unexpected bytes at file offset %lld",
                   static_cast<long long>(offset));
    }
}

void PackReader::warn_truncated(int64_t offset, uint8_t code, int expected, int got) {
    if (!warned_truncated_) {
        warned_truncated_ = true;
        zlog_write(log_channel(), ZLOG_WARN,
                   "PSS stream: truncated packet 0x%02X at file offset %lld (expected %d bytes, got %d)", code,
                   static_cast<long long>(offset), expected, got);
    }
}

/* Ensures at least needed unread bytes are buffered at cursor_, compacting and reading from
 * the file as necessary. Returns 1 when at least needed bytes are available, 0 when EOF was
 * reached with fewer than needed bytes remaining, or a negative ZError on read failure. */
int PackReader::ensure(int needed) {
    if (buf_bytes_ - cursor_ >= needed)
        return 1;
    int remaining = buf_bytes_ - cursor_;
    if (remaining > 0 && cursor_ > 0)
        std::memmove(buf_.data(), buf_.data() + cursor_, static_cast<size_t>(remaining));
    buf_offset_ += cursor_;
    buf_bytes_ = remaining;
    cursor_ = 0;

    while (buf_bytes_ < needed) {
        int64_t file_left = file_size_ - next_offset_;
        if (file_left <= 0)
            return 0;
        int space = kBufferCapacity - buf_bytes_;
        if (space <= 0)
            break;
        int want = std::max(kPackSize, needed - buf_bytes_);
        int bytes = static_cast<int>(std::min<int64_t>(file_left, std::min(space, want)));
        int result = zfs_read(file_, next_offset_, buf_.data() + buf_bytes_, bytes);
        if (result != Z_OK)
            return result;
        next_offset_ += bytes;
        buf_bytes_ += bytes;
    }
    return buf_bytes_ >= needed ? 1 : 0;
}

/* Validates a system start code candidate while resynchronizing after unexpected or damaged bytes,
 * preventing false locks on stray 00 00 01 xx sequences inside payload or garbage (including a
 * stray 00 00 01 B9 program end code mid-file or a bogus length jumping over valid packets). */
bool PackReader::valid_resync_candidate() {
    const uint8_t *p = buf_.data() + cursor_;
    uint8_t code = p[3];
    if (code == kCodeProgramEnd)
        return buf_offset_ + cursor_ + 4 >= file_size_;
    if (code == kCodePackStart) {
        int have = ensure(14);
        if (have < 0)
            return true;
        p = buf_.data() + cursor_;
        int left = buf_bytes_ - cursor_;
        int length = 0;
        if (left >= 14 && (p[4] & 0xC4) == 0x44 && (p[6] & 0x04) == 0x04 && (p[8] & 0x04) == 0x04 &&
            (p[9] & 0x01) == 0x01 && (p[12] & 0x03) == 0x03) {
            length = 14 + (p[13] & 7);
        } else if (left >= 12 && (p[4] & 0xF1) == 0x21 && (p[6] & 0x01) == 0x01 && (p[8] & 0x01) == 0x01 &&
                   (p[9] & 0x80) == 0x80 && (p[11] & 0x01) == 0x01) {
            length = 12;
        } else {
            return false;
        }
        have = ensure(length + 4);
        if (have < 0)
            return true;
        p = buf_.data() + cursor_;
        left = buf_bytes_ - cursor_;
        if (buf_offset_ + cursor_ + length > file_size_)
            return false;
        if (buf_offset_ + cursor_ + length == file_size_)
            return left == length;
        return left >= length + 4 && is_system_start_code(p + length);
    }
    bool pes = (code == kStreamPrivate1) || (code >= kStreamVideoFirst && code <= kStreamVideoLast);
    if (!pes && code != kCodeSystemHeader && code != kCodePadding)
        return false;
    int have = ensure(6);
    if (have < 0)
        return true;
    p = buf_.data() + cursor_;
    int left = buf_bytes_ - cursor_;
    if (left < 6)
        return false;
    int length = p[4] << 8 | p[5];
    if (length == 0)
        return false;
    if (pes) {
        if (length < 3)
            return false;
        have = ensure(9);
        if (have < 0)
            return true;
        p = buf_.data() + cursor_;
        left = buf_bytes_ - cursor_;
        if (left < 9 || (p[6] & 0xC0) != 0x80 || 3 + p[8] > length)
            return false;
    }
    int end = 6 + length;
    have = ensure(end + 4);
    if (have < 0)
        return true;
    p = buf_.data() + cursor_;
    left = buf_bytes_ - cursor_;
    if (buf_offset_ + cursor_ + end > file_size_)
        return false;
    if (buf_offset_ + cursor_ + end == file_size_)
        return left == end;
    return left >= end + 4 && is_system_start_code(p + end);
}

int PackReader::next(Packet *out, unsigned wanted) {
    for (;;) {
        if (ended_)
            return 0;
        if (unbounded_video_id_ != 0) {
            /* Continuation of an unbounded video PES packet (length == 0) that exceeded one buffer. */
            int have = ensure(4);
            if (have < 0) {
                ended_ = true;
                unbounded_video_id_ = 0;
                return have;
            }
            int64_t offset = buf_offset_ + cursor_;
            int pos = 0;
            bool found_code = false;
            for (;;) {
                int left = buf_bytes_ - cursor_;
                const uint8_t *p = buf_.data() + cursor_;
                while (pos + 4 <= left) {
                    if (p[pos] == 0 && p[pos + 1] == 0 && p[pos + 2] == 1 && p[pos + 3] >= kCodeProgramEnd) {
                        found_code = true;
                        break;
                    }
                    pos++;
                }
                if (found_code || left >= kBufferCapacity || next_offset_ >= file_size_)
                    break;
                int want = std::min(kBufferCapacity, left + kPackSize);
                have = ensure(want);
                if (have < 0) {
                    ended_ = true;
                    unbounded_video_id_ = 0;
                    return have;
                }
            }
            int left = buf_bytes_ - cursor_;
            const uint8_t *p = buf_.data() + cursor_;
            uint8_t code = unbounded_video_id_;
            int chunk;
            if (found_code) {
                chunk = pos;
                unbounded_video_id_ = 0;
            } else if (next_offset_ >= file_size_) {
                chunk = left;
                unbounded_video_id_ = 0;
            } else {
                /* Buffer full without seeing a system start code; leave 3 bytes in case a start
                 * code straddles the end of the buffer. */
                chunk = left - 3;
            }
            cursor_ += chunk;
            if (chunk > 0 && (wanted & kWantVideo)) {
                out->stream_id = code;
                out->data = p;
                out->size = chunk;
                out->pts = out->dts = -1;
                out->file_offset = offset;
                return 1;
            }
            if (chunk == 0 && !found_code) {
                ended_ = true;
                return 0;
            }
            continue;
        }
        int have = ensure(4);
        if (have < 0) {
            ended_ = true;
            return have;
        }
        if (have == 0) {
            /* Fewer than 4 bytes remain before true EOF: cannot hold a start code. */
            int trailing = buf_bytes_ - cursor_;
            if (trailing > 0) {
                warn_skipped(buf_offset_ + cursor_);
                skipped_ += trailing;
                cursor_ = buf_bytes_;
            }
            ended_ = true;
            return 0;
        }
        const uint8_t *p = buf_.data() + cursor_;
        int left = buf_bytes_ - cursor_;
        if (!is_system_start_code(p)) {
            /* Not at a system start code: stuffing or damage. Look for the next valid one. */
            warn_skipped(buf_offset_ + cursor_);
            resyncing_ = true;
            cursor_++;
            skipped_++;
            continue;
        }
        if (resyncing_) {
            if (!valid_resync_candidate()) {
                cursor_++;
                skipped_++;
                continue;
            }
            resyncing_ = false;
            p = buf_.data() + cursor_;
            left = buf_bytes_ - cursor_;
        }
        uint8_t code = p[3];
        if (code == kCodeProgramEnd) {
            ended_ = true;
            return 0;
        }
        if (code == kCodePackStart) {
            /* An MPEG-2 pack header is 14 bytes plus its stuffing, an MPEG-1 one is 12 bytes. */
            have = ensure(14);
            if (have < 0) {
                ended_ = true;
                return have;
            }
            p = buf_.data() + cursor_;
            left = buf_bytes_ - cursor_;
            int length = 12;
            if (left >= 14 && (p[4] & 0xC0) == 0x40)
                length = 14 + (p[13] & 7);
            if (length > left) {
                have = ensure(length);
                if (have < 0) {
                    ended_ = true;
                    return have;
                }
                left = buf_bytes_ - cursor_;
            }
            cursor_ += std::min(length, left);
            continue;
        }
        /* Everything else carries a 16-bit length of what follows it: the system header, the
         * padding stream and the PES packets. */
        have = ensure(6);
        if (have < 0) {
            ended_ = true;
            return have;
        }
        p = buf_.data() + cursor_;
        left = buf_bytes_ - cursor_;
        if (left < 6) {
            warn_truncated(buf_offset_ + cursor_, code, 6, left);
            skipped_ += left;
            cursor_ = buf_bytes_;
            ended_ = true;
            return 0;
        }
        int length = p[4] << 8 | p[5];
        bool video = code >= kStreamVideoFirst && code <= kStreamVideoLast;
        if (video && length == 0) {
            /* A video packet may leave its length open (0): it runs until the next system start
             * code (00 00 01 B9..FF) or EOF. */
            have = ensure(9);
            if (have < 0) {
                ended_ = true;
                return have;
            }
            p = buf_.data() + cursor_;
            left = buf_bytes_ - cursor_;
            bool valid_pes = left >= 9 && (p[6] & 0xC0) == 0x80;
            int header = valid_pes ? 9 + p[8] : 6;
            if (valid_pes) {
                have = ensure(header);
                if (have < 0) {
                    ended_ = true;
                    return have;
                }
                p = buf_.data() + cursor_;
                left = buf_bytes_ - cursor_;
                if (left < header) {
                    warn_truncated(buf_offset_ + cursor_, code, header, left);
                    cursor_ = buf_bytes_;
                    ended_ = true;
                    return 0;
                }
            }
            int64_t offset = buf_offset_ + cursor_;
            int64_t pts = -1, dts = -1;
            if (valid_pes) {
                if ((p[7] & 0x80) && p[8] >= 5)
                    pts = time_stamp(p + 9);
                if ((p[7] & 0xC0) == 0xC0 && p[8] >= 10)
                    dts = time_stamp(p + 14);
            }
            int pos = header;
            bool found_code = false;
            for (;;) {
                left = buf_bytes_ - cursor_;
                p = buf_.data() + cursor_;
                while (pos + 4 <= left) {
                    if (p[pos] == 0 && p[pos + 1] == 0 && p[pos + 2] == 1 && p[pos + 3] >= kCodeProgramEnd) {
                        found_code = true;
                        break;
                    }
                    pos++;
                }
                if (found_code || left >= kBufferCapacity || next_offset_ >= file_size_)
                    break;
                int want = std::min(kBufferCapacity, left + kPackSize);
                have = ensure(want);
                if (have < 0) {
                    ended_ = true;
                    return have;
                }
            }
            left = buf_bytes_ - cursor_;
            p = buf_.data() + cursor_;
            int end;
            if (found_code) {
                end = pos;
            } else if (next_offset_ >= file_size_) {
                end = left;
            } else {
                end = left - 3;
                unbounded_video_id_ = code;
            }
            cursor_ += end;
            if (!valid_pes || !(wanted & kWantVideo))
                continue;
            out->stream_id = code;
            out->data = p + header;
            out->size = end - header;
            out->pts = pts;
            out->dts = dts;
            out->file_offset = offset;
            return 1;
        }
        int end = 6 + length;
        have = ensure(end);
        if (have < 0) {
            ended_ = true;
            return have;
        }
        p = buf_.data() + cursor_;
        left = buf_bytes_ - cursor_;
        if (end > left) {
            warn_truncated(buf_offset_ + cursor_, code, end, left);
            end = left;
        }
        int64_t offset = buf_offset_ + cursor_;
        cursor_ += end;
        bool take = (video && (wanted & kWantVideo)) || (code == kStreamPrivate1 && (wanted & kWantPrivate1));
        if (!take)
            continue;
        /* The MPEG-2 PES header: two flag bytes and the length of the optional fields. */
        if (end < 9 || (p[6] & 0xC0) != 0x80)
            continue;
        int header = 9 + p[8];
        if (header > end)
            continue;
        out->stream_id = code;
        out->data = p + header;
        out->size = end - header;
        out->pts = out->dts = -1;
        if ((p[7] & 0x80) && p[8] >= 5)
            out->pts = time_stamp(p + 9);
        if ((p[7] & 0xC0) == 0xC0 && p[8] >= 10)
            out->dts = time_stamp(p + 14);
        out->file_offset = offset;
        return 1;
    }
}

int parse_sound_header(const uint8_t *payload, int size, SoundHeader *out) {
    /* "SShd", the size of the rest of the header, the header, "SSbd", the size of the body. */
    if (size < 8 || std::memcmp(payload, "SShd", 4) != 0)
        return -1;
    uint32_t header_size = le32(payload + 4);
    if (header_size < 24 || header_size > static_cast<uint32_t>(size) - 8 ||
        static_cast<uint32_t>(size) - 8 - header_size < 8)
        return -1;
    const uint8_t *h = payload + 8;
    out->format = le32(h);
    out->sample_rate = le32(h + 4);
    out->channels = le32(h + 8);
    out->interleave = le32(h + 12);
    out->loop_start = static_cast<int32_t>(le32(h + 16));
    out->loop_end = static_cast<int32_t>(le32(h + 20));
    const uint8_t *body = h + header_size;
    if (std::memcmp(body, "SSbd", 4) != 0)
        return -1;
    out->body_size = le32(body + 4);
    return static_cast<int>(8 + header_size + 8);
}

void AudioReader::rewind() {
    packs_.rewind();
    started_ = false;
    position_ = 0;
    last_pts_ = -1;
    last_raw_bytes_ = 0;
    last_skipped_bytes_ = packs_.skipped_bytes();
    verify_phase_ = false;
    gap_remaining_ = 0;
    pending_data_ = nullptr;
    pending_size_ = 0;
    pending_pts_ = -1;
}

/* Computes how many silent ADPCM bytes must be inserted before body to preserve 16-byte ADPCM
 * block alignment, stereo interleave phase, and A/V sync after dropped or damaged audio packets. */
int64_t AudioReader::compute_gap_bytes(const uint8_t *body, int size, int64_t pts, int64_t skipped_delta) {
    if (header_.format != kAudioFormatAdpcm || header_.sample_rate == 0 || header_.channels == 0)
        return 0;

    int64_t dpts = -1;
    if (last_pts_ >= 0 && pts >= 0) {
        dpts = pts - last_pts_;
        if (dpts < -(1LL << 32))
            dpts += (1LL << 33); /* 33-bit PTS wraparound */
    }

    double est_missing = 0.0;
    bool pts_gap = false;
    bool pts_overrun = false;
    if (dpts > 0) {
        double bytes_per_tick =
            (static_cast<double>(header_.channels) * kAdpcmBlockBytes * static_cast<double>(header_.sample_rate)) /
            (90000.0 * 28.0);
        est_missing = static_cast<double>(dpts) * bytes_per_tick - static_cast<double>(last_raw_bytes_);
        /* Clean streams stay within < 1 byte of the PTS prediction. Require at least one full
         * ADPCM block (16 bytes) and cap to reject corrupted PTS bit-flips. */
        if (est_missing >= static_cast<double>(kAdpcmBlockBytes) && est_missing <= kMaxGapBytes)
            pts_gap = true;
        else if (skipped_delta > 0 && est_missing <= -static_cast<double>(kAdpcmBlockBytes) &&
                 est_missing >= -kMaxGapBytes)
            pts_overrun = true;
    }

    if (!pts_gap && !pts_overrun && skipped_delta == 0 && !verify_phase_)
        return 0;

    int phase = -1, margin = 0;
    bool confident = detect_adpcm_phase(body, size, &phase, &margin);

    if (pts_gap) {
        int64_t gap = 0;
        if (confident) {
            int rem = (kAdpcmBlockBytes - static_cast<int>((position_ + phase) & (kAdpcmBlockBytes - 1))) &
                      (kAdpcmBlockBytes - 1);
            int64_t k = static_cast<int64_t>(std::llround((est_missing - static_cast<double>(rem)) / kAdpcmBlockBytes));
            gap = k * kAdpcmBlockBytes + rem;
            if (gap < 0)
                gap = rem;
            verify_phase_ = false;
        } else {
            gap = static_cast<int64_t>(std::llround(est_missing));
            if (gap < 0)
                gap = 0;
            verify_phase_ = true;
        }
        return gap;
    }

    if (pts_overrun) {
        int64_t frame_bytes = (header_.interleave > 0 && (header_.interleave & (kAdpcmBlockBytes - 1)) == 0)
                                  ? static_cast<int64_t>(header_.channels) * static_cast<int64_t>(header_.interleave)
                                  : kAdpcmBlockBytes;
        double wrapped = std::fmod(est_missing, static_cast<double>(frame_bytes));
        if (wrapped < 0.0)
            wrapped += static_cast<double>(frame_bytes);
        int64_t gap = 0;
        if (confident) {
            int rem = (kAdpcmBlockBytes - static_cast<int>((position_ + phase) & (kAdpcmBlockBytes - 1))) &
                      (kAdpcmBlockBytes - 1);
            int64_t k = static_cast<int64_t>(std::llround((wrapped - static_cast<double>(rem)) / kAdpcmBlockBytes));
            gap = k * kAdpcmBlockBytes + rem;
            if (gap < 0)
                gap = rem;
            verify_phase_ = false;
        } else {
            gap = static_cast<int64_t>(std::llround(wrapped));
            if (gap < 0)
                gap = 0;
            verify_phase_ = true;
        }
        return gap;
    }

    if (confident) {
        int misalign = static_cast<int>((position_ + phase) & (kAdpcmBlockBytes - 1));
        verify_phase_ = false;
        return misalign != 0 ? (kAdpcmBlockBytes - misalign) : 0;
    }
    if (skipped_delta > 0)
        verify_phase_ = true;
    return 0;
}

int AudioReader::next(const uint8_t **data, int *bytes, int64_t *position, int64_t *pts) {
    for (;;) {
        if (gap_remaining_ > 0) {
            int chunk = static_cast<int>(std::min<int64_t>(gap_remaining_, kGapChunkBytes));
            if (static_cast<int>(gap_buf_.size()) < chunk)
                gap_buf_.resize(static_cast<size_t>(chunk));
            fill_adpcm_silence(gap_buf_.data(), position_, chunk);
            *data = gap_buf_.data();
            *bytes = chunk;
            *position = position_;
            *pts = -1;
            position_ += chunk;
            gap_remaining_ -= chunk;
            return 1;
        }
        if (pending_size_ > 0) {
            *data = pending_data_;
            *bytes = pending_size_;
            *position = position_;
            *pts = pending_pts_;
            position_ += pending_size_;
            pending_data_ = nullptr;
            pending_size_ = 0;
            pending_pts_ = -1;
            return 1;
        }
        Packet packet;
        int result = packs_.next(&packet, kWantPrivate1);
        if (result <= 0)
            return result;
        /* The first four bytes of the payload name the stream inside private stream 1. */
        if (packet.size < 4 || std::memcmp(packet.data, kAudioTag, 4) != 0)
            continue;
        const uint8_t *body = packet.data + 4;
        int raw_size = packet.size - 4;
        int size = raw_size;
        if (!started_) {
            SoundHeader header;
            int skip = parse_sound_header(body, size, &header);
            if (skip < 0)
                return Z_ERROR_FORMAT;
            header_ = header;
            has_header_ = true;
            started_ = true;
            first_pts_ = packet.pts;
            last_pts_ = packet.pts;
            /* Sony's PSS muxer advances packet 2's PTS by the full packet payload (raw_size,
             * including the 40-byte SShd/SSbd header), so keep raw_size for PTS gap prediction. */
            last_raw_bytes_ = raw_size;
            last_skipped_bytes_ = packs_.skipped_bytes();
            body += skip;
            size -= skip;
            if (size == 0)
                continue;
        } else {
            if (size == 0)
                continue;
            int64_t skipped_delta = packs_.skipped_bytes() - last_skipped_bytes_;
            int64_t gap_bytes = compute_gap_bytes(body, size, packet.pts, skipped_delta);
            last_pts_ = packet.pts;
            last_raw_bytes_ = raw_size;
            last_skipped_bytes_ = packs_.skipped_bytes();
            if (gap_bytes > 0) {
                if (!warned_gap_) {
                    warned_gap_ = true;
                    zlog_write(log_channel(), ZLOG_WARN,
                               "PSS audio: inserting %lld silent bytes at sound offset %lld to preserve ADPCM "
                               "alignment after stream gap",
                               static_cast<long long>(gap_bytes), static_cast<long long>(position_));
                }
                gap_remaining_ = gap_bytes;
                pending_data_ = body;
                pending_size_ = size;
                pending_pts_ = packet.pts;
                continue;
            }
        }
        *data = body;
        *bytes = size;
        *position = position_;
        *pts = packet.pts;
        position_ += size;
        return 1;
    }
}

} // namespace zv_pss
