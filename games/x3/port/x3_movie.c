/* The picture stream movies of the game on the video and render services, see x3_movie.h. */
#include "x3_movie.h"
#include "x3_files.h"
#include "x3_frame.h"

#include "engine/zgs_loaded.h"
#include "zohar/zfs.h"
#include "zohar/zlog.h"
#include "zohar/zv.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* The game's file layer opens a file for a reader of its own (main/xgl_cd.c). */
struct ZfsFile *x3_xglCdOpenStream(const char *path);

/* The event scenes have 16 monitors at most; a few more for the debug menu's test. */
#define MOVIE_SLOTS (16 + 4)
#define MOVIE_PATH_MAX 256

typedef struct Movie {
    const void *work; /* the key, null for a free slot */
    ZvMovie *decoder;
    ZrContext *context; /* the context the image belongs to */
    ZrImage *image;
    int width, height;    /* size of the image */
    int open_width;       /* the size the open reported, the rows of a copy */
    int open_height;
    int has_picture;      /* the image holds a decoded picture */
    unsigned char *alpha; /* the picture with the thresholds applied, made once per size */
    char path[MOVIE_PATH_MAX];
    int form; /* a mod's form of the movie plays (ZV_MOVIE_FORM) */
    /* A movie opened from memory: the caller's bytes, read in place. */
    const void *memory;
    int64_t memory_size;
} Movie;

static Movie movies[MOVIE_SLOTS];

static int log_channel(void) {
    return zlog_channel("x3.movie");
}

static Movie *find(const void *work) {
    int index;

    if (work == 0)
        return 0;
    for (index = 0; index < MOVIE_SLOTS; index++) {
        if (movies[index].work == work)
            return &movies[index];
    }
    return 0;
}

static Movie *take_slot(void) {
    int index;

    for (index = 0; index < MOVIE_SLOTS; index++) {
        if (movies[index].work == 0) {
            memset(&movies[index], 0, sizeof(movies[index]));
            return &movies[index];
        }
    }
    return 0;
}

static ZrContext *render_context(void) {
    const ZGameRunArgs *session = x3_frame_session();

    return session != 0 ? session->render : 0;
}

/* Opens the decoder of the movie: from its bytes in memory or from its file, or from a mod's form of the file, which
 * plays in its place with a picture for each of the game's. */
static ZvMovie *open_decoder(Movie *movie) {
    ZvOpenParams params;
    char form[MOVIE_PATH_MAX + 32];

    memset(&params, 0, sizeof(params));
    params.kind = ZV_KIND_IPU;
    if (movie->memory != 0)
        return zv_open_memory(movie->memory, movie->memory_size, &params);
    movie->form = zv_movie_form(x3_files_system(), movie->path, form, sizeof(form));
    if (movie->form)
        params.kind = ZV_KIND_AUTO;
    {
        struct ZfsFile *file = x3_xglCdOpenStream(movie->form ? form : movie->path);

        /* The decoder takes the file, also when it refuses it. */
        return file != 0 ? zv_open((ZfsFile *)file, &params) : 0;
    }
}

/* Makes the image fit a picture of the given size. */
static int fit_image(Movie *movie, int width, int height) {
    ZrContext *context = render_context();

    if (movie->image != 0 && movie->context == context && movie->width == width && movie->height == height)
        return 0;
    if (movie->image != 0 && movie->context == context)
        zr_image_destroy(movie->image);
    free(movie->alpha);
    movie->alpha = 0;
    movie->image = 0;
    movie->has_picture = 0;
    movie->width = width;
    movie->height = height;
    if (width <= 0 || height <= 0 || context == 0)
        return -1;
    movie->context = context;
    movie->image = zr_image_create(context, width, height);
    if (movie->image != 0)
        zr_image_set_movie(movie->image, true);
    return movie->image != 0 ? 0 : -1;
}

/* Opens the decoder of a movie set up in a slot and fills info. */
static int start(Movie *movie, const void *work, X3MovieInfo *info) {
    int64_t pictures = -1;
    X3MovieInfo local;

    movie->decoder = open_decoder(movie);
    if (movie->decoder == 0) {
        zlog_write(log_channel(), ZLOG_WARN, "%s is not a movie this build decodes", movie->path);
        memset(movie, 0, sizeof(*movie));
        return -1;
    }
    memset(&local, 0, sizeof(local));
    zv_info(movie->decoder, &local.width, &local.height, 0, 0, &pictures);
    local.pictures = pictures < 0 || pictures > INT32_MAX ? -1 : (int)pictures;
    movie->work = work;
    movie->open_width = local.width;
    movie->open_height = local.height;
    if (info != 0)
        *info = local;
    return 0;
}

int x3_movie_open(const void *work, const char *path, X3MovieInfo *info) {
    Movie *movie;
    size_t length;

    if (work == 0 || path == 0)
        return -1;
    x3_movie_close(work);
    length = strlen(path);
    if (length >= MOVIE_PATH_MAX) {
        zlog_write(log_channel(), ZLOG_WARN, "movie name of %u bytes is too long", (unsigned int)length);
        return -1;
    }
    movie = take_slot();
    if (movie == 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "too many open movies, cannot open %s", path);
        return -1;
    }
    memcpy(movie->path, path, length + 1);
    return start(movie, work, info);
}

int x3_movie_open_memory(const void *work, const void *data, int64_t size, X3MovieInfo *info) {
    Movie *movie;

    if (work == 0 || data == 0 || size <= 0)
        return -1;
    x3_movie_close(work);
    movie = take_slot();
    if (movie == 0) {
        zlog_write(log_channel(), ZLOG_ERROR, "too many open movies, cannot open a movie in memory");
        return -1;
    }
    /* The bytes of a file the game read whole: a mod's form of that file plays in their place. Without a form in any
     * mod nothing is looked up. */
    {
        ZfsSystem *files = x3_files_system();
        char form[MOVIE_PATH_MAX + 32];

        if (files != 0 && zfs_has_extension(files, ".mkv", ZFS_OVERRIDE_PRIORITY) &&
            zgs_loaded_path(files, data, size < 64 ? (size_t)size : 64, movie->path, sizeof(movie->path)) == 0 &&
            zv_movie_form(files, movie->path, form, sizeof(form)))
            return start(movie, work, info);
    }
    movie->memory = data;
    movie->memory_size = size;
    snprintf(movie->path, sizeof(movie->path), "(a movie of %lld bytes in memory)", (long long)size);
    return start(movie, work, info);
}

/* The alpha rule of the original's decoder, which marked dark pixels as transparent. */
static const unsigned char *apply_thresholds(Movie *movie, const unsigned char *rgba, int threshold0, int threshold1) {
    size_t count = (size_t)movie->width * (size_t)movie->height;
    size_t index;
    unsigned char *out;

    if (movie->alpha == 0)
        movie->alpha = malloc(count * 4);
    if (movie->alpha == 0)
        return rgba;
    out = movie->alpha;
    memcpy(out, rgba, count * 4);
    for (index = 0; index < count; index++, out += 4) {
        if (out[0] < threshold0 && out[1] < threshold0 && out[2] < threshold0)
            out[0] = out[1] = out[2] = out[3] = 0;
        else if (out[0] < threshold1 && out[1] < threshold1 && out[2] < threshold1)
            out[3] = 0x40;
    }
    return movie->alpha;
}

int x3_movie_next(const void *work, int threshold0, int threshold1, void *copy, int *index) {
    Movie *movie = find(work);
    ZvPicture picture;
    const unsigned char *pixels;
    int result;

    if (movie == 0 || movie->decoder == 0)
        return Z_ERROR_INVALID_ARGUMENT;
    memset(&picture, 0, sizeof(picture));
    result = zv_next_picture(movie->decoder, &picture);
    if (result != 1)
        return result;
    if (fit_image(movie, picture.width, picture.height) != 0)
        return Z_ERROR_INVALID_ARGUMENT;
    pixels = picture.rgba;
    if (threshold0 > 0 || threshold1 > 0)
        pixels = apply_thresholds(movie, pixels, threshold0, threshold1);
    zr_image_update(movie->image, pixels);
    movie->has_picture = 1;
    if (copy != 0) {
        if (!movie->form && picture.width == movie->open_width && picture.height == movie->open_height) {
            memcpy(copy, pixels, (size_t)picture.width * (size_t)picture.height * 4);
        } else {
            static int reported;

            if (!reported) {
                reported = 1;
                zlog_write(log_channel(), ZLOG_WARN, "%s: a picture of %dx%d is not copied to a buffer for %dx%d",
                           movie->path, picture.width, picture.height, movie->open_width, movie->open_height);
            }
        }
    }
    if (index != 0)
        *index = (int)picture.index;
    return 1;
}

int x3_movie_rewind(const void *work) {
    Movie *movie = find(work);
    ZvMovie *decoder;

    if (movie == 0)
        return -1;
    /* A fresh decoder on the same file or bytes. The image and its picture stay. */
    decoder = open_decoder(movie);
    if (decoder == 0)
        return -1;
    if (movie->decoder != 0)
        zv_close(movie->decoder);
    movie->decoder = decoder;
    return 0;
}

void x3_movie_close(const void *work) {
    Movie *movie = find(work);

    if (movie == 0)
        return;
    if (movie->decoder != 0)
        zv_close(movie->decoder);
    /* An image of a context that was destroyed went with it. */
    if (movie->image != 0 && movie->context == render_context())
        zr_image_destroy(movie->image);
    free(movie->alpha);
    memset(movie, 0, sizeof(*movie));
}

ZrImage *x3_movie_image(const void *work, int *width, int *height) {
    Movie *movie = find(work);

    if (movie == 0 || movie->image == 0 || !movie->has_picture || movie->context != render_context())
        return 0;
    if (width != 0)
        *width = movie->width;
    if (height != 0)
        *height = movie->height;
    return movie->image;
}
