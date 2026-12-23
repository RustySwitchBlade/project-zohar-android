/* The sound of the games' Sofdec movies: a reader of one audio stream of an MPEG-1 system stream. */
#include "zohar/zv.h"

#include <algorithm>
#include <cstring>

namespace {

constexpr int kChunk = 64 * 1024;
/* A packet is 65,541 bytes at the most, and a refill keeps the bytes that are not parsed yet. */
constexpr int kBuffer = kChunk + 65536 + 64;
constexpr uint8_t kPackStart = 0xBA, kProgramEnd = 0xB9;
/* How far into the file the first packet of the stream may lie. */
constexpr int64_t kSearchLimit = 4 * 1024 * 1024;

/* The 33-bit time stamp of a packet header: 3, 15 and 15 bits, each followed by a marker bit. */
int64_t time_stamp(const uint8_t *p) {
    return static_cast<int64_t>(p[0] >> 1 & 7) << 30 | static_cast<int64_t>(p[1]) << 22 |
           static_cast<int64_t>(p[2] >> 1) << 15 | static_cast<int64_t>(p[3]) << 7 | static_cast<int64_t>(p[4] >> 1);
}

} // namespace

struct ZvSfdAudio {
    ZfsFile *file = nullptr;
    int64_t size = 0;
    int64_t next_read = 0; /* the file offset after the bytes in buf */
    int stream_id = 0;
    int fill = 0, cursor = 0;
    bool ended = false;
    int error = 0;
    /* The packet being handed out. */
    const uint8_t *payload = nullptr;
    int payload_left = 0;
    int64_t first_pts = -1;
    uint8_t buf[kBuffer];

    /* Makes at least bytes bytes available from the cursor. False at the end of the file. */
    bool ensure(int bytes) {
        while (fill - cursor < bytes) {
            if (next_read >= size)
                return false;
            std::memmove(buf, buf + cursor, static_cast<size_t>(fill - cursor));
            fill -= cursor;
            cursor = 0;
            int n = static_cast<int>(std::min<int64_t>(kChunk, size - next_read));
            int result = zfs_read(file, next_read, buf + fill, n);
            if (result != Z_OK) {
                error = result;
                return false;
            }
            next_read += n;
            fill += n;
        }
        return true;
    }

    /* Drops bytes bytes from the cursor on. False at the end of the file. */
    bool skip(int64_t bytes) {
        while (bytes > fill - cursor) {
            bytes -= fill - cursor;
            cursor = fill;
            if (!ensure(1))
                return false;
        }
        cursor += static_cast<int>(bytes);
        return true;
    }

    /* The next packet of the stream. 1: one is at payload. 0: the end. Negative: a ZError. */
    int next_packet() {
        while (!ended) {
            if (!ensure(4))
                break;
            const uint8_t *p = buf + cursor;
            if (p[0] != 0 || p[1] != 0 || p[2] != 1) {
                cursor++; /* not at a start code: look for the next one */
                continue;
            }
            uint8_t code = p[3];
            if (code == kProgramEnd)
                break;
            if (code == kPackStart) {
                /* An MPEG-1 pack header is 12 bytes, an MPEG-2 one 14 plus its stuffing. */
                int length = 12;
                if (ensure(14)) {
                    if ((buf[cursor + 4] & 0xC0) == 0x40)
                        length = 14 + (buf[cursor + 13] & 7);
                } else if (error != 0) {
                    break;
                }
                if (length > fill - cursor && !ensure(length) && error != 0)
                    break;
                cursor += std::min(length, fill - cursor);
                continue;
            }
            if (code < kPackStart) {
                cursor += 3; /* keep byte 3 so 00 00 01 00 00 01 BA does not skip the pack start */
                continue;
            }
            if (!ensure(6))
                break;
            p = buf + cursor;
            int length = p[4] << 8 | p[5];
            if (code != stream_id) {
                if (!skip(6 + length))
                    break;
                continue;
            }
            if (!ensure(6 + length) && error != 0)
                break; /* report I/O errors immediately; clean EOF takes a truncated packet as far as it goes */
            p = buf + cursor;
            const uint8_t *end = p + std::min(6 + length, fill - cursor);
            const uint8_t *q = p + 6;
            int64_t pts = -1;
            while (q < end && *q == 0xFF)
                q++; /* stuffing */
            if (q < end && (*q & 0xC0) == 0x80) {
                /* The MPEG-2 header: two flag bytes and the length of the optional fields. */
                if (end - q >= 3) {
                    if ((q[1] & 0x80) && q[2] >= 5 && end - q >= 8)
                        pts = time_stamp(q + 3);
                    q += 3 + q[2];
                }
            } else {
                if (q < end && (*q & 0xC0) == 0x40)
                    q += 2; /* the buffer size field */
                if (q < end && (*q & 0xF0) == 0x20 && end - q >= 5) {
                    pts = time_stamp(q);
                    q += 5;
                } else if (q < end && (*q & 0xF0) == 0x30 && end - q >= 10) {
                    pts = time_stamp(q);
                    q += 10;
                } else if (q < end && *q == 0x0F) {
                    q++;
                }
            }
            cursor += static_cast<int>(end - p);
            if (q >= end)
                continue;
            payload = q;
            payload_left = static_cast<int>(end - q);
            if (first_pts < 0)
                first_pts = pts;
            return 1;
        }
        ended = true;
        return error != 0 ? error : 0;
    }
};

ZvSfdAudio *zv_sfd_audio_open(ZfsFile *file, int stream_id) {
    if (!file)
        return nullptr;
    uint8_t head[4] = {};
    int64_t size = zfs_size(file);
    if (size < 4 || zfs_read(file, 0, head, 4) != Z_OK || head[0] != 0 || head[1] != 0 || head[2] != 1 ||
        head[3] != kPackStart || stream_id < 0xC0 || stream_id > 0xDF) {
        zfs_close(file);
        return nullptr;
    }
    ZvSfdAudio *a = new ZvSfdAudio();
    a->file = file;
    a->size = size;
    a->stream_id = stream_id;
    /* The first packet of the stream comes a few packs into the file. */
    if (a->next_packet() != 1 || a->next_read > kSearchLimit + kChunk) {
        zv_sfd_audio_close(a);
        return nullptr;
    }
    return a;
}

int zv_sfd_audio_read(ZvSfdAudio *a, void *out, int bytes) {
    if (!a || !out || bytes < 0)
        return Z_ERROR_INVALID_ARGUMENT;
    uint8_t *dst = static_cast<uint8_t *>(out);
    int done = 0;
    while (done < bytes) {
        if (a->payload_left == 0) {
            int result = a->next_packet();
            if (result < 0)
                return done > 0 ? done : result;
            if (result == 0)
                break;
        }
        int n = std::min(bytes - done, a->payload_left);
        std::memcpy(dst + done, a->payload, static_cast<size_t>(n));
        a->payload += n;
        a->payload_left -= n;
        done += n;
    }
    return done;
}

int64_t zv_sfd_audio_first_pts(ZvSfdAudio *a) {
    return a ? a->first_pts : -1;
}

void zv_sfd_audio_close(ZvSfdAudio *a) {
    if (!a)
        return;
    if (a->file)
        zfs_close(a->file);
    delete a;
}
