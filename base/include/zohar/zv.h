/* Video: decodes the games' movies and replacement movies into pictures.
 *
 * A movie is read from a file of the virtual file system. Pictures come out as RGBA with
 * the alpha byte at 128, the original scale's 1.0. Calls on one movie are for one thread. */
#ifndef ZOHAR_ZV_H
#define ZOHAR_ZV_H

#include "zohar/zbase.h"
#include "zohar/zfs.h"

ZOHAR_EXTERN_C_BEGIN

typedef struct ZvMovie ZvMovie;

enum { ZV_KIND_AUTO = 0, ZV_KIND_PSS = 1, ZV_KIND_IPU = 2 };

typedef struct ZvPicture {
    int width, height;
    const uint8_t *rgba; /* valid until the next call on the movie */
    int64_t index;       /* 0 for the first picture */
    int64_t time;        /* zv_picture_at: when the picture starts, in microseconds from the first; else -1 */
} ZvPicture;

typedef struct ZvOpenParams {
    int kind; /* ZV_KIND_ */
    int loop; /* start over at the end instead of reporting it */
} ZvOpenParams;

/* True when the program was built with the movie decoding library. */
bool zv_available(void);

/* Optional post-processing of decoded movie frames before RGBA conversion (video.fmv_*).
 * Thread-safe: takes effect on the next picture converted. All options default to off so the
 * original decoding stays untouched unless the player turns them on. */
enum {
    ZV_DEBLOCK_OFF = 0,
    ZV_DEBLOCK_LIGHT = 1,  /* 8x8 luma and 4x4 chroma block-boundary deblocking */
    ZV_DEBLOCK_STRONG = 2, /* 8x8 + 16x16 luma, 4x4 + 8x8 chroma, and flat-gradient debanding */
    ZV_DEBLOCK_COUNT = 3
};

typedef struct ZvFilterOptions {
    int chroma_smoothing; /* 0: nearest chroma (original), 1: luma-guided bilateral chroma smoothing */
    int deblocking;       /* ZV_DEBLOCK_ */
} ZvFilterOptions;

void zv_set_filter_options(const ZvFilterOptions *options);
void zv_filter_options(ZvFilterOptions *out);
/* Takes the file: zv_close closes it. Returns null when the file is not a movie this build reads. */
ZvMovie *zv_open(ZfsFile *file, const ZvOpenParams *params);
/* The same for a movie whose bytes are in memory. The bytes are not copied: they must stay
 * valid and unchanged until zv_close. */
ZvMovie *zv_open_memory(const void *data, int64_t size, const ZvOpenParams *params);
/* pictures is the count the container states, or -1 when it does not say. */
int zv_info(ZvMovie *m, int *width, int *height, int *rate_num, int *rate_den, int64_t *pictures);
/* 1: a picture was decoded. -1: the movie ended. A negative ZError below -1 on damage. */
int zv_next_picture(ZvMovie *m, ZvPicture *out);
/* The picture due at time, in microseconds since the movie's first picture, by the pictures' own
 * time stamps (by the stated rate when they have none). 1: a new picture, the last one whose time
 * has come. 0: the picture given before is still the one to show. -1: time has passed the end of
 * the last picture. A time stamp counts within one unit of the file's stamps (a millisecond in
 * Matroska), so that a picture is due at the time it was made for. A negative ZError below -1 on damage. The first call gives the first picture
 * whatever the time. Pictures passed over are decoded but not converted, so a caller that asks
 * less often than the movie's rate pays only for the pictures it shows. Not for a looping movie. */
int zv_picture_at(ZvMovie *m, int64_t time, ZvPicture *out);
/* The display aspect of the pictures as a fraction (width over height, times the shape of a pixel
 * the file states, square when it states none). */
int zv_display_aspect(ZvMovie *m, int *num, int *den);
void zv_close(ZvMovie *m);

/* ---- The sound of the general decoder ----
 *
 * The sound track of a movie that zv_open reads (a replacement movie): its first sound stream,
 * decoded and converted to 48 kHz stereo with 16-bit samples, the voice bank's rate. It is read
 * on a handle of its own, so it may run ahead of the pictures. A track that starts after the
 * pictures starts with silence for the difference, and one that starts before them loses what
 * lies before the first picture. Calls on one handle are for one thread. */
typedef struct ZvSound ZvSound;

enum { ZV_SOUND_RATE = 48000 };

/* Takes the file: zv_sound_close closes it, and so does a failed open. Null when the file has no
 * sound stream this build decodes. */
ZvSound *zv_sound_open(ZfsFile *file);
/* The same for a movie whose bytes are in memory, which stay valid until zv_sound_close. */
ZvSound *zv_sound_open_memory(const void *data, int64_t size);
/* Copies up to frames stereo frames (left, right) and returns the count, which is smaller than
 * asked only at the end and 0 after it. A negative ZError on damage. */
int zv_sound_read(ZvSound *s, int16_t *stereo, int frames);
void zv_sound_close(ZvSound *s);

/* ---- The editable form of a movie ----
 *
 * A mod changes a movie of the game with the file "<path>.edit\movie.mkv" (ZV_MOVIE_FORM) beside
 * the movie's own path: Matroska or WebM with any video and sound this build decodes. The game
 * plays it in the movie's place. */
#define ZV_MOVIE_FORM "movie.mkv"

/* Whether the movie at path plays its form: a mount at least as high as the one that holds path
 * has "<path>.edit\movie.mkv", so that a mod's form wins over the game's file and over a whole
 * file of the same mod, and a whole file of a higher mod wins over it. Writes the form's path into
 * out when it does. */
bool zv_movie_form(ZfsSystem *fs, const char *path, char *out, size_t size);
/* Opens the file a game plays for the movie at path: its form when zv_movie_form says so, else
 * path itself. form receives which one was opened and may be null. Null when neither exists. */
ZfsFile *zv_open_movie_file(ZfsSystem *fs, const char *path, bool *form);

/* The rectangle, in the units of the area's corners, where a picture of the display aspect
 * aspect_num / aspect_den lies whole and as large as it fits, in the middle of an area whose own
 * display aspect is area_num / area_den. out receives x0, y0, x1, y1. */
void zv_fit_picture(int aspect_num, int aspect_den, int x0, int y0, int x1, int y1, int area_num, int area_den,
                    int out[4]);

/* ---- Exporting a movie ----
 *
 * Writes a movie as Matroska, the editable form: the pictures of a movie file copied as they are
 * (ZV_EXPORT_COPY: the video stream's packets with their time stamps from 0, without decoding) or
 * decoded and written again without loss (ZV_EXPORT_LOSSLESS: FFV1, for a stream that Matroska
 * cannot carry, such as IPU), or pictures the caller gives, and the sound as FLAC. */
enum { ZV_EXPORT_COPY = 0, ZV_EXPORT_LOSSLESS = 1 };

typedef struct ZvExportSound {
    const int16_t *samples; /* interleaved */
    int64_t frames;         /* samples per channel */
    int rate, channels;
} ZvExportSound;

typedef struct ZvExportJob {
    /* The movie file, read as zv_open reads it (kind is a ZV_KIND_), and how its pictures go. */
    const void *movie;
    int64_t size;
    int kind;
    int video;
    /* For ZV_EXPORT_LOSSLESS: the rate of the pictures, 0 for the one the file states. */
    int rate_num, rate_den;
    /* Pictures from the caller instead of a movie file (movie null): their size, their rate and a
     * function that fills the planes of picture index in 4:2:0 YUV with the studio range and
     * returns 1, or 0 after the last one. */
    int width, height;
    int (*picture)(void *user, int64_t index, uint8_t *y, uint8_t *u, uint8_t *v, int stride_y, int stride_uv);
    /* The display aspect the file states for the pictures, 0 / 0 for that of the source. */
    int aspect_num, aspect_den;
    const ZvExportSound *sound; /* null for none */
    /* Reads the written file back before it is given and fails unless it holds what went in: the
     * video packets of a copy byte for byte, the pictures written without loss as the movie's
     * decoder gives them, and the sound sample for sample. */
    bool check;
    /* Receives the file's bytes, in one call. */
    void (*out)(void *user, const void *data, size_t size);
    void *user;
    char error[256];
} ZvExportJob;

/* Z_OK, or a ZError with the reason in job->error. Z_ERROR_UNSUPPORTED in a build without the
 * movie decoding library. The same job gives the same bytes. */
int zv_export_matroska(ZvExportJob *job);

/* Whether a movie in memory is one the general decoder plays: its first picture decodes, and its
 * sound track, when it has one, gives sound. Z_OK, or a ZError with the reason in error. */
int zv_check_movie(const void *data, int64_t size, char *error, size_t error_size);

/* ---- The games' program stream movies (PSS) ----
 *
 * A PSS movie is an MPEG-2 program stream in packs of 16 KiB with one video stream and one
 * audio stream in private stream 1. The pictures are decoded on a worker thread that stays one
 * picture ahead of the caller. The audio is not decoded: its bytes are handed out as they are
 * in the file, in the sound driver's ADPCM layout, for the game's own stream voices.
 *
 * Pictures and audio are read independently of each other, so the caller may pull the audio
 * as far ahead of the pictures as it likes. A looping movie starts both over at their end, each
 * on its own, and the audio positions start again at 0. Calls on one movie are for one thread. */
typedef struct ZvPss ZvPss;

enum { ZV_PSS_PACK_SIZE = 16384, ZV_PSS_AUDIO_FORMAT_ADPCM = 0x10 };

/* The sound header of the audio stream's first packet. */
typedef struct ZvPssAudioInfo {
    uint32_t format;      /* ZV_PSS_AUDIO_FORMAT_ADPCM in the games' movies */
    uint32_t sample_rate; /* samples per second */
    uint32_t channels;
    uint32_t interleave;  /* bytes of one channel before the next channel's bytes */
    int32_t loop_start, loop_end; /* -1: none */
    uint32_t body_size;   /* the size the stream announces, which a file may fall short of */
} ZvPssAudioInfo;

/* One audio packet's part of the sound body. */
typedef struct ZvPssAudioBlock {
    const uint8_t *data; /* valid until the next audio call on the movie */
    int bytes;
    int64_t position;    /* offset of the first byte in the sound body */
    int64_t pts;         /* the packet's time stamp in 90 kHz ticks, or -1 */
    int64_t first_pts;   /* the time stamp of the movie's first audio packet, or -1 */
} ZvPssAudioBlock;

/* True when the file starts like a program stream. Reads the file's first bytes and leaves it
 * open, so a path that a mod overrides with another container can go to zv_open instead. */
bool zv_pss_probe(ZfsFile *file);
/* Takes the file: zv_pss_close closes it, and so does a failed open. Returns once the first
 * picture is decoded, or null when the file is not a movie of this kind. Of the parameters
 * only loop is used. */
ZvPss *zv_pss_open(ZfsFile *file, const ZvOpenParams *params);
/* pictures is always -1: a program stream does not state its picture count. */
int zv_pss_info(ZvPss *m, int *width, int *height, int *rate_num, int *rate_den, int64_t *pictures);
/* Z_ERROR_NOT_FOUND when the movie has no audio stream. */
int zv_pss_audio_info(ZvPss *m, ZvPssAudioInfo *out);
/* The next picture in display order, waiting for the worker when it is not ready yet.
 * 1: a picture. -1: the movie ended. A negative ZError below -1 on damage. */
int zv_pss_next_picture(ZvPss *m, ZvPicture *out);
/* The next audio packet's bytes in file order, or what zv_pss_read_audio left of it.
 * 1: a block. -1: the audio ended. A negative ZError below -1 on damage. */
int zv_pss_next_audio_block(ZvPss *m, ZvPssAudioBlock *out);
/* Copies up to bytes bytes of the sound body in file order and returns the count, which is
 * smaller than asked only at the end and 0 after it. position receives the offset of the first
 * copied byte in the sound body and may be null. A negative ZError on damage. */
int zv_pss_read_audio(ZvPss *m, void *out, int bytes, int64_t *position);
/* The number of sound body bytes the file really holds. The first call walks every pack of
 * the file, later calls return the remembered value. A negative ZError on damage. */
int64_t zv_pss_audio_total(ZvPss *m);
void zv_pss_close(ZvPss *m);

/* ---- The sound of the games' Sofdec movies (SFD) ----
 *
 * A Sofdec movie is an MPEG-1 system stream in packs of 2 KiB. Its video is decoded by zv_open
 * (ZV_KIND_AUTO takes it for a program stream and reads the pictures). The sound is not decoded
 * here: the reader hands out the bytes of one audio stream as the file holds them. The games'
 * movies carry two, ADX in stream 0xC0 and AC-3 in 0xC1, and the bytes of the first are an ADX
 * file. The reader runs on its own place in the file, so the pictures and the sound may be read
 * at different speeds. Calls on one reader are for one thread. */
typedef struct ZvSfdAudio ZvSfdAudio;

/* Takes the file: zv_sfd_audio_close closes it, and so does a failed open. stream_id is the
 * stream's code, 0xC0 to 0xDF. Returns null when the file is not an MPEG-1 system stream or has
 * no such stream. */
ZvSfdAudio *zv_sfd_audio_open(ZfsFile *file, int stream_id);
/* Copies up to bytes bytes of the stream in file order and returns the count, which is smaller
 * than asked only at the end and 0 after it. A negative ZError when the file cannot be read. */
int zv_sfd_audio_read(ZvSfdAudio *a, void *out, int bytes);
/* The time stamp of the stream's first packet in 90 kHz ticks, or -1 when it has none. */
int64_t zv_sfd_audio_first_pts(ZvSfdAudio *a);
void zv_sfd_audio_close(ZvSfdAudio *a);

ZOHAR_EXTERN_C_END

#endif
