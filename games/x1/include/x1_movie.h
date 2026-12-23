/* Movies of the game on the video and render services.
 *
 * The game's two movie players (src/main/xgl_1.c) keep one work record per movie. This
 * module holds what the port adds to such a record: the open decoder and the runtime image
 * with the current picture, and for a program stream movie the reader of its sound. They
 * live in a table keyed by the address of the work record, so the records themselves carry
 * no host objects.
 *
 * The original players wrote each decoded picture into the flip buffer of the video memory
 * and the code that showed the movie drew a sprite textured with that buffer. Here the
 * picture is a runtime image, and x1_movie_draw draws that sprite. */
#ifndef X1_MOVIE_H
#define X1_MOVIE_H

#include "zohar/zr.h"

/* The drawing offset of the original: a packet coordinate less this value is a coordinate of
 * the drawing space, with 4 fraction bits. */
#define X1_MOVIE_ORIGIN_X 0x7000
#define X1_MOVIE_ORIGIN_Y 0x7200

typedef struct X1MovieInfo {
    int width, height;
    int pictures;  /* the count the file states, or -1 when it does not say */
    int is_stream; /* the file is one of the game's picture streams ("ipum") */
} X1MovieInfo;

/* Opens the movie file at path for the work record and creates its image. A movie that the
 * record still had open is closed first. path follows the rules of the game's file layer:
 * every '/' counts as '\', and a name that begins with '\' is looked up without it. Returns
 * 0, or -1 when the file does not exist or is not a movie this build decodes. */
int x1_movie_open(const void *work, const char *path, X1MovieInfo *info);
/* The same for a picture stream whose bytes are in memory, which the decoder reads in
 * place: they must stay valid and unchanged until the movie is closed. */
int x1_movie_open_memory(const void *work, const void *data, int64_t size, X1MovieInfo *info);
/* Closes every movie whose work record or bytes lie in the memory block of size bytes at
 * block, before the block is freed. */
void x1_movie_release_memory(const void *block, size_t size);
/* Closes every movie opened from memory, before the memory of the resources goes. */
void x1_movie_release_all_memory(void);
/* Decodes the next picture into the record's image. threshold0 and threshold1 are the
 * transparency thresholds of the original's decoder: a pixel whose red, green and blue are
 * all below threshold0 becomes transparent black, one whose components are all below
 * threshold1 gets alpha 0x40, every other pixel keeps alpha 0x80. When copy is not null the
 * picture's RGBA pixels are also copied there. index receives the number of the picture, 0
 * for the first. Returns 1 for a picture, -1 at the end of the movie and a lower value when
 * the file is damaged or the record has no open movie. */
int x1_movie_next(const void *work, int threshold0, int threshold1, void *copy, int *index);
/* Starts the movie over. Returns 0 or -1. */
int x1_movie_rewind(const void *work);
/* True while the record plays a replacement movie (a mod's form, or a file of another kind at the
 * movie's path), whose pictures come by their own time: x1_movie_next gives the picture due at the
 * logic frame of the call, and x1_movie_show the one due a share of a logic frame later. */
int x1_movie_paced(const void *work);
/* For a loop that draws frames shorter than a logic frame: puts the picture due fraction (0 to 1)
 * of a logic frame after the last call of x1_movie_next into the image. Returns 1 when the image
 * holds a picture, or a value below 0 on damage. */
int x1_movie_show(const void *work, float fraction);
/* Closes the decoder and destroys the image. Does nothing for a record without a movie. */
void x1_movie_close(const void *work);

/* The image with the record's current picture, or null. It has the movie's size and stays
 * valid until the movie is closed. A caller that used the movie picture as a texture (the
 * original built a texture-set header for it with xglMovieMakeXtxHeader) binds this image. */
ZrImage *x1_movie_image(const void *work);
/* Movies open at the moment. */
int x1_movie_open_count(void);
/* True while a program stream movie (a movie with its own sound, the scenes' full-screen
 * movies) is open. */
int x1_movie_stream_open(void);

/* ---- The sound of a program stream movie ----
 *
 * A program stream movie carries its sound as one stream of compressed stereo sound in the
 * sound driver's own format: blocks of 1024 bytes, left and right in turn. The bytes are
 * handed out as they are in the file and the game's player queues them to the driver's
 * stream voices. The sound is read independently of the pictures. */
#define X1_MOVIE_SOUND_INTERLEAVE 1024

typedef struct X1MovieSound {
    int sample_rate; /* samples per second */
    int channels;    /* always 2 */
} X1MovieSound;

/* Returns 0 and fills out when the record's movie has sound that the stream voices play:
 * stereo, in the driver's format, with the interleave above. Otherwise -1. */
int x1_movie_sound_info(const void *work, X1MovieSound *out);
/* Copies the next bytes of the sound in file order. Returns the count, which is smaller
 * than asked only at the end of the sound and 0 after it, or a negative value when the file
 * is damaged or the record has no movie with sound. */
int x1_movie_sound_read(const void *work, void *out, int bytes);
/* The player reports the bytes it handed to the sound driver, for the counters below. */
void x1_movie_sound_queued(const void *work, int bytes);

/* Makes the frame clock follow the sound while the record's movie plays (follow 1), and
 * gives the clock back (follow 0, also done when the movie closes).
 *
 * The original showed one picture per frame of the display and played the sound at the
 * sample rate of the sound hardware: two clocks of one machine, which kept their ratio of
 * 1,601.6 samples per frame for the length of any movie. A PC's display, timer and sound
 * device do not keep such a ratio. So while a movie with sound plays, a logic frame lasts
 * until the voice bank has mixed that many output samples, and picture and sound cannot
 * drift apart. Between two blocks of the sound device the time is carried on with the
 * host's timer, which also keeps the frames coming when nothing pulls the voice bank.
 *
 * Does nothing in the deterministic clock mode: there the caller of the session pulls the
 * mixer by the logic frame, which gives the same ratio. */
void x1_movie_clock_follow_sound(const void *work, int follow);
/* True while the frame clock follows the sound of a movie. */
int x1_movie_clock_follows_sound(void);

/* Counters of the program stream movie that was opened last, for tests and the overlay. */
typedef struct X1MovieStreamStats {
    int open;             /* the movie is still open */
    int pictures;         /* pictures decoded */
    int sample_rate;      /* of the sound, 0 without sound */
    int64_t sound_read;   /* bytes of sound taken from the file */
    int64_t sound_queued; /* bytes of sound handed to the sound driver */
    int sound_ended;      /* the file has no more sound */
} X1MovieStreamStats;
void x1_movie_stream_stats(X1MovieStreamStats *out);

/* The sprite that shows a movie picture. The fields are those of the original's packets.
 *
 *   Logo screen (ipuplay): corners (0x6FF8, 0x71F7) and (0x8FF8, 0x8DF7) less the origin,
 *   texels 0x2000 by 0x1C00, color 0x80808080, depth 0xFFFFFF, no blend, no tests, nearest.
 *   Field movie (GameMovieMain): the same corners and texels, depth 0xF00000,
 *   blend ZR_BLEND_FIXED with fixed_alpha = GameMovieAlpha, alpha_greater, depth_greater, linear.
 *   Battle movie (MMvExec): corners from the frame rectangle, texels = the movie's size << 4.
 *   Program stream movie: drawn by the player itself, see xglMpeg2Play. */
typedef struct X1MovieSprite {
    int x0, y0, x1, y1;    /* corners in the drawing space, 4 fraction bits */
    int texel_u, texel_v;  /* extent of the buffer shown between the corners, 4 fraction bits */
    uint32_t z;            /* 24 bits, larger is nearer */
    uint32_t rgba;         /* vertex color, 0x80 per channel leaves the picture as it is */
    uint8_t blend;         /* ZR_BLEND_ */
    uint8_t fixed_alpha;   /* FIX of the fixed blends */
    uint8_t alpha_greater; /* draw only pixels whose alpha is above 0 */
    uint8_t depth_greater; /* depth test "greater" instead of "always" */
    uint8_t linear;        /* linear filter */
    uint8_t whole;         /* the movie replaces the whole picture: a wider picture is black beside it */
} X1MovieSprite;

/* Draws the record's current picture into the frame being built. The original sprite showed
 * a region of the 512 pixel wide flip buffer, where the picture lay at the top left. A
 * picture smaller than that region covers its share of the sprite and the rest of the
 * sprite, which showed older contents of the buffer, is not drawn. No depth is written.
 * Does nothing while the record has no picture. */
void x1_movie_draw(const void *work, const X1MovieSprite *sprite);

/* Opacity percentage (0..100, 0 = off) for the dark background band behind cutscene .cap captions
 * (mod.toml: caption_background). */
int x1_movie_caption_background(void);
/* Draws a centered dark band covering console X [left_x, right_x] and Y [top_y, bottom_y] at
 * opacity_pct (1..100) with soft fade_x / fade_y gradients on all four sides. */
void x1_movie_draw_caption_band(int left_x, int right_x, int top_y, int bottom_y, int fade_x, int fade_y,
                                int opacity_pct);

#endif
