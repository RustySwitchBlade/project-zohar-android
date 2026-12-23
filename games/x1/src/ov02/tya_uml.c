/*
 * OV02 original TU 12: 0x00a0c488..0x00a0de20 (19 functions)
 * The UML page display of the U.M.N. (mail bodies and keyword pages) and the keyword
 * browser of the database.
 */
#include "common.h"
#include "x1_boot.h"
#include "x1_release.h"
#include "main/step_loop.h"
#include "shared.h"
#include "main/e_battle_win_open.h"
#include "main/menu_top_command_check.h"
#include "main/open_close_main.h"
#include "main/xgl_cd.h"
#include "main/xgl_dma.h"
#include "main/xgl_font.h"
#include "main/xgl_render.h"
#include "main/xgl_sound.h"
#include "main/xgl_2.h"
#include "main/xgl_jpeg.h"
#include "ov02/ov02.h"
#include "ov02/tya_uml.h"
#include "ov02/umn_event_text_symbol_check.h"
#include "x1_files.h"
#include "x1_frame.h"
#include "x1_picture.h"
#include "x1_window.h"
#include "zohar/zlog.h"
#include "zohar/zmem.h"
#include "zohar/zr.h"
#include "zohar/zrt.h"
#include "x1_text.h"

#include <stdlib.h>

/* The work area of the page loader: the page text and the decoded pictures from its start,
 * the file being read at its end. */
#define TYA_UML_FILE_AREA_SIZE 0x100000
#define TYA_UML_SECTOR_SIZE 2048
/* Bytes reserved below the text file for the filtered identifier table tbl. */
#define TYA_UML_FILTERED_TABLE_SIZE 0x800
/* Bytes of the text header copied in front of the text stream. */
#define TYA_UML_HEADER_SIZE 96
/* Offset of the picture table in a page file. */
#define TYA_UML_PICTURE_TABLE 32
#define TYA_UML_ROW_HEIGHT 24
/* Entries of the index bar disp_index prints. */
#define TYA_UML_INDEX_COUNT 26
/* The Japanese release's index bar: the 10 rows of the kana, one group of db_fileno.txt each.
 * The cursor's values run to the count, which stands for no row as 26 does for the letters. */
#define TYA_UML_INDEX_COUNT_JAPAN 11
#define TYA_UML_INDEX_SHOWN_JAPAN 10

/* Entries of the identifier tables: id - TYA_UML_ID_BASE is the entry id. */
#define TYA_UML_ID_BASE 9000
#define TYA_UML_TABLE_SEPARATOR (-1)
#define TYA_UML_TABLE_END (-2)
#define TYA_UML_TABLE_LOCKED (-3)

/* tyaUmlDatabaseMain steps. */
#define TYA_UML_DB_INIT 0
#define TYA_UML_DB_LOAD_HEADER 1
#define TYA_UML_DB_LIST 2
#define TYA_UML_DB_VIEW_TEXT 3
#define TYA_UML_DB_CLOSE 4
#define TYA_UML_DB_CLOSE_2 5
#define TYA_UML_DB_CLOSE_3 6

/* Rows scrolled by one step of the text view. */
#define TYA_UML_SCROLL_STEP 8

/* Plugin bits that show the hidden text of a page: "@(" needs the first, "@<" both. */
#define TYA_UML_PLUGIN_DISARM 0x10
#define TYA_UML_PLUGIN_DISARM_SUPPORT 0x30

/*
 * The texture memory the original uploaded each picture into before drawing it: 512 by 512
 * texels (TEX0 TW = TH = 9). A picture that does not fit was never shown whole, and the
 * port does not take one.
 */
#define TYA_UML_PICTURE_MAX 512
/* The decoder stores whole coded units: up to 15 rows more than the picture has. */
#define TYA_UML_PICTURE_SLACK_ROWS 16
/* The original texels were 16-bit (PSMCT16): five bits per channel, and the alpha bit 0,
 * which TEXA turned into 0x80. */
#define TYA_UML_TEXEL_CHANNEL_MASK 0xF8
#define TYA_UML_TEXEL_ALPHA 0x80

/* Ordering buckets after TyaUmlDispParam.color: the background, the pictures and the text. */
#define TYA_UML_OT_BACKGROUND 1
#define TYA_UML_OT_TEXT 15
/* The depth values the original drew with use 24 bits. */
#define TYA_UML_DEPTH_MASK 0xFFFFFF

/* Pages whose text names its owner in a draw callback: see owner_handle. */
#define TYA_UML_OWNER_COUNT 8
/* Recent decoded UML pages kept in memory while in U.M.N. so reopening or switching pages
 * skips CD reads, text parsing and JPEG decoding. Freed on U.M.N./screen exit or init. */
#define TYA_UML_CACHE_SLOTS 16
#define TYA_UML_BASE_TBL_MAX 0x140
#define TYA_UML_DB_INDEX_SLOTS 1024
#define TYA_UML_DB_INDEX_MASK (TYA_UML_DB_INDEX_SLOTS - 1)

/* One 8-byte entry of the picture table that starts 32 bytes into the file. */
typedef struct TyaUmlTableEntry {
    u32 dataOffset;
    u16 originX;
    u16 originY;
} TyaUmlTableEntry;
/*
 * The 96-byte header of a page, copied as it is to the start of the work area. Its bytes 4
 * to 7 are read as the colour of the page background (red, green, blue, alpha): the filler
 * "@@@@" in every real page, zeros for the keyword list, whose header is cleared.
 */
typedef struct TyaUmlHeader {
    u8 magic[4];
    u8 color[4];
    u8 unmodeled_08[0x18];
    TyaUmlTableEntry pictures[TYA_UML_IMAGE_COUNT];
} TyaUmlHeader;
_Static_assert(sizeof(TyaUmlHeader) == TYA_UML_HEADER_SIZE, "the header of a UML page");
/*
 * One record of the text archive find_text walks: `size` counts the bytes
 * after the size word itself (the next record starts at size + 4), and a zero
 * size ends the archive. The 96 bytes after the id are a copy of the page header,
 * whose word at 0x0C holds the game flag that unlocks a keyword page.
 */
typedef struct TyaUmlTextRecord {
    int size; /* 0x00 */
    int id;   /* 0x04 */
    u8 unmodeled_08[0x0C];
    u16 flag; /* 0x14: event flag that unlocks the text */
    u8 unmodeled_16[0x52];
    u8 text[]; /* 0x68 */
} TyaUmlTextRecord;

static char name_0[18];
extern const unsigned char x1_tyaUmlEffectCodeTable[4];
/* Defined in src/main/xgl_flags.c. */
extern int x1_xglFlagsGet(int bit_offset, int bit_count);
extern const char x1_tyaUmlDbHeaderPath[24];
/* Font control streams: the index-bar header, the highlighted and the normal
 * entry colour, the two-byte entry labels (through idx_7) and the suffix
 * template msg_8, whose bytes 2 and 3 take the high and low suffix byte. */
extern const char x1_tyaUmlIndexBarHeaderText[16];
static const char *idx_7;
static char msg_8[5];
static const char *idx_kana;
static const char tyaUmlIndexBarHeaderJapan[16];

static void tyaUmlDispType3(TyaUmlDispParam *parameter);
static void tyaUmlDispType3Sub0(FontDrawCursor *x1_cursor, void *argument);

/* The work area of the page loader (the original static buffer). */
static u8 *umlWorkArea;
static s16 base_tbl[0x140];

static s16 *tbl;

/*
 * The draw callbacks a page text names (control code 23) get a 32-bit argument, the owner
 * of the text. The original wrote the address of the TyaUmlDispParam. The port writes the
 * number of a slot of this table, which holds the parameters that loaded a page. A slot is
 * taken again, oldest first, when all are in use.
 */
static TyaUmlDispParam *umlOwners[TYA_UML_OWNER_COUNT];
static int umlOwnerNext;

typedef struct TyaUmlCachedImage {
    u8 *pixels;
    s16 x;
    s16 y;
    u16 width;
    s16 height;
} TyaUmlCachedImage;

typedef struct TyaUmlCacheEntry {
    int valid;
    int resource_id;
    unsigned short plugins;
    unsigned int owner;
    unsigned int last_used;
    u8 *stream;
    size_t stream_size;
    int buffer_used;
    TyaUmlCachedImage images[TYA_UML_IMAGE_COUNT];
} TyaUmlCacheEntry;

static TyaUmlCacheEntry umlCache[TYA_UML_CACHE_SLOTS];
static unsigned int umlCacheTick;
static int umlUploadedResourceId = -1;
static unsigned short umlLoadedPlugins;
static ZrContext *umlUploadedContext;
static ZrImage *umlUploadedImages[TYA_UML_IMAGE_COUNT];

/* Cached keyword list built by dbheader_load across list <-> text view transitions inside
 * U.M.N. Invalidated whenever any record's unlock flag changes, the release/terminal mode
 * changes, or x1_tyaUmlDispCacheClear runs on U.M.N. init/exit. */
typedef struct TyaUmlDbListCache {
    int valid;
    ZfsSystem *files;
    int japanese;
    int terminal_db;
    u8 *stream;
    size_t stream_size;
    s16 tbl[TYA_UML_BASE_TBL_MAX];
    int found_count;
    int last_entry;
    u16 entry_flags[TYA_UML_BASE_TBL_MAX];
    u8 entry_unlocked[TYA_UML_BASE_TBL_MAX];
    int entry_flag_count;
} TyaUmlDbListCache;

static TyaUmlDbListCache dbListCache;

static void uml_db_list_cache_clear(void) {
    free(dbListCache.stream);
    memset(&dbListCache, 0, sizeof(dbListCache));
}

static int uml_db_list_cache_valid(void) {
    int i;
    int terminal_db = x1_boot_terminal_database();

    if (!dbListCache.valid || dbListCache.stream == 0 || dbListCache.files != x1_files_system() ||
        dbListCache.japanese != x1_release_is_japanese() || dbListCache.terminal_db != terminal_db)
        return 0;
    for (i = 0; i < dbListCache.entry_flag_count; i++) {
        u8 unlocked = (x1_xglFlagsGet(dbListCache.entry_flags[i], 1) != 0 || terminal_db) ? 1 : 0;

        if (unlocked != dbListCache.entry_unlocked[i])
            return 0;
    }
    return 1;
}

static void uml_upload_invalidate(void) {
    umlUploadedResourceId = -1;
    umlLoadedPlugins = 0;
    umlUploadedContext = 0;
    memset(umlUploadedImages, 0, sizeof(umlUploadedImages));
}

static void uml_cache_entry_free(TyaUmlCacheEntry *entry) {
    int i;

    free(entry->stream);
    for (i = 0; i < TYA_UML_IMAGE_COUNT; i++)
        free(entry->images[i].pixels);
    memset(entry, 0, sizeof(*entry));
}

/* Releases all cached decoded UML pages, the cached database keyword list and their runtime GPU images. */
void x1_tyaUmlDispCacheClear(void) {
    int i;

    for (i = 0; i < TYA_UML_CACHE_SLOTS; i++)
        uml_cache_entry_free(&umlCache[i]);
    uml_db_list_cache_clear();
    umlCacheTick = 0;
    uml_upload_invalidate();
    for (i = 0; i < TYA_UML_IMAGE_COUNT; i++) {
        x1_picture_release(&x1_image[i]);
        x1_image[i].picture = 0;
    }
}

static TyaUmlCacheEntry *uml_cache_find(int resource_id, unsigned short plugins, unsigned int owner) {
    int i;

    for (i = 0; i < TYA_UML_CACHE_SLOTS; i++) {
        if (umlCache[i].valid && umlCache[i].resource_id == resource_id && umlCache[i].plugins == plugins &&
            umlCache[i].owner == owner)
            return &umlCache[i];
    }
    return 0;
}

static TyaUmlCacheEntry *uml_cache_alloc_slot(void) {
    TyaUmlCacheEntry *victim = &umlCache[0];
    int i;

    for (i = 0; i < TYA_UML_CACHE_SLOTS; i++) {
        if (!umlCache[i].valid)
            return &umlCache[i];
        if (umlCache[i].last_used < victim->last_used)
            victim = &umlCache[i];
    }
    uml_cache_entry_free(victim);
    return victim;
}

static void uml_cache_apply(TyaUmlCacheEntry *entry, TyaUmlDispParam *parameter, u8 *area) {
    const ZGameRunArgs *session = x1_frame_session();
    ZrContext *ctx = session != 0 ? session->render : 0;
    int same_upload = (umlUploadedResourceId == entry->resource_id && umlUploadedContext == ctx && ctx != 0);
    int i;

    if (entry->stream != 0 && entry->stream_size <= TYA_UML_FILE_AREA_SIZE)
        memcpy(area, entry->stream, entry->stream_size);
    for (i = 0; i < TYA_UML_IMAGE_COUNT; i++) {
        if (entry->images[i].pixels != 0) {
            ZrImage *image = x1_picture_image(&x1_image[i], entry->images[i].width, entry->images[i].height);

            if (image != 0) {
                if (!(same_upload && umlUploadedImages[i] == image))
                    zr_image_update(image, entry->images[i].pixels);
                x1_image[i].x = entry->images[i].x;
                x1_image[i].y = entry->images[i].y;
                x1_image[i].width = entry->images[i].width;
                x1_image[i].height = entry->images[i].height;
                x1_image[i].picture = image;
                umlUploadedImages[i] = image;
            } else {
                x1_image[i].picture = 0;
                umlUploadedImages[i] = 0;
            }
        } else {
            x1_image[i].picture = 0;
            umlUploadedImages[i] = 0;
        }
    }
    umlUploadedResourceId = entry->resource_id;
    umlLoadedPlugins = entry->plugins;
    umlUploadedContext = ctx;
    entry->last_used = ++umlCacheTick;
    parameter->loaded_resource_id = parameter->resource_id;
    parameter->bufferUsed = entry->buffer_used;
}

static unsigned int owner_handle(TyaUmlDispParam *parameter) {
    int slot;

    for (slot = 0; slot < TYA_UML_OWNER_COUNT; slot++) {
        if (umlOwners[slot] == parameter)
            return (unsigned int)slot;
    }
    slot = umlOwnerNext;
    umlOwnerNext = (umlOwnerNext + 1) % TYA_UML_OWNER_COUNT;
    umlOwners[slot] = parameter;
    return (unsigned int)slot;
}

static TyaUmlDispParam *owner_get(unsigned int handle) {
    return handle < TYA_UML_OWNER_COUNT ? umlOwners[handle] : 0;
}

static int log_channel(void) {
    static int channel = -1;

    if (channel < 0)
        channel = zlog_channel("x1");
    return channel;
}

/*
 * The work area of tyaUmlDispInit. The original used the fixed address 0x01000000 of the
 * console's memory, which nothing else claimed while a page screen ran. The port takes a
 * block of game memory the first time a page is loaded without a work area of its own
 * (tyaUmlDispInit2 gives the U.M.N. its arena, so the terminal never takes this one).
 */
static u8 *default_work_area(void) {
    static ZmemScope *scope;
    static u8 *area;

    if (area == 0) {
        if (scope == 0)
            scope = zmem_scope_open(ZMEM_SESSION, "x1 uml pages");
        area = scope != 0 ? zmem_alloc(scope, TYA_UML_FILE_AREA_SIZE, 64, "uml work area") : 0;
        if (area == 0)
            zlog_write(log_channel(), ZLOG_ERROR, "no memory for the work area of the UML pages");
    }
    return area;
}

/* The work area of the page loader. */
static u8 *work_area(void) {
    if (umlWorkArea == 0)
        umlWorkArea = default_work_area();
    return umlWorkArea;
}

/*
 * Font callback at a "@*" code: stores where the code is, counted from the top of the text,
 * as the next entry of marks. The cursor's y is in the original drawing space less the
 * cursor's offset, and render_y is in the drawing space. The original wrote past marks when
 * a page had more codes than its slots (no page has more than one): the port stops there.
 */
static void mark(FontDrawCursor *x1_cursor, unsigned int owner) {
    TyaUmlDispParam *line = owner_get(owner);

    if (line == 0 || line->mark_count >= TYA_UML_MARK_COUNT)
        return;
    line->marks[line->mark_count] =
        line->clip_y + ((s16)x1_cursor->y - (line->render_y - (s16)x1_cursor->offset_y));
    line->mark_count++;
}

/* Font callback at the end of the text: stores the height of the whole text in clip_height. */
static void tail(FontDrawCursor *x1_cursor, unsigned int owner) {
    TyaUmlDispParam *line = owner_get(owner);

    if (line == 0)
        return;
    line->clip_height = line->clip_y + ((s16)x1_cursor->y - (line->render_y - (s16)x1_cursor->offset_y));
}

/* Writes control code 23 with a callback and its owner, high byte first. Returns the end. */
static u8 *write_callback(u8 *out, FontExtCodeFunc function, unsigned int owner) {
    unsigned int callback = (unsigned int)x1_xglFontRegisterExtFunc(function);

    out[0] = OV02_FONT_OP_CALLBACK;
    out[1] = callback >> 16;
    out[2] = callback >> 8;
    out[3] = callback;
    out[4] = owner >> 24;
    out[5] = owner >> 16;
    out[6] = owner >> 8;
    out[7] = owner;
    return out + 8;
}

/* The size of a JPEG from its frame header, 0 when it has none. */
static void jpeg_size(const u8 *data, int *width, int *height) {
    const u8 *p = data + 2;
    int guard;

    *width = 0;
    *height = 0;
    if (data[0] != 0xFF || data[1] != 0xD8)
        return;
    for (guard = 0; guard < 64; guard++) {
        int length;

        if (p[0] != 0xFF)
            return;
        length = (p[2] << 8) | p[3];
        if (p[1] >= 0xC0 && p[1] <= 0xC3) {
            *height = (p[5] << 8) | p[6];
            *width = (p[7] << 8) | p[8];
            return;
        }
        if (p[1] == 0xD9 || p[1] == 0xDA)
            return;
        p += 2 + length;
    }
}

/*
 * Decodes the picture at data into the runtime image of slot. The original decoded it into
 * 16-bit texels behind the text. The port decodes 32-bit pixels into a block of its own and
 * keeps of each channel the five bits the 16-bit texel had, with the alpha the texture
 * memory gave such a texel. Returns 0, or -1 when the picture was not taken.
 */
static int picture_load(TyaUmlImage *slot, u8 *data, ZmemScope *scope, int *width_out, int *height_out,
                        u8 **cached_pixels_out) {
    JpegDecodeControl request;
    ZrImage *image;
    u8 *pixels;
    int width;
    int height;
    int count;
    int i;

    jpeg_size(data, &width, &height);
    *width_out = width;
    *height_out = height;
    if (width <= 0 || height <= 0 || width > TYA_UML_PICTURE_MAX || height > TYA_UML_PICTURE_MAX) {
        zlog_write(log_channel(), ZLOG_WARN, "a picture of %s of %d by %d pixels is not shown", name_0, width,
                   height);
        return -1;
    }
    pixels = scope != 0 ? zmem_alloc(scope, (size_t)width * (height + TYA_UML_PICTURE_SLACK_ROWS) * 4, 64,
                                     "uml picture")
                        : 0;
    if (pixels == 0)
        return -1;
    memset(&request, 0, sizeof(request));
    request.source = data;
    request.destination = pixels;
    x1_xglJpegDecode(&request);
    width = request.imageLimits.width;
    height = request.imageLimits.height;
    *width_out = width;
    *height_out = height;
    count = width * height;
    for (i = 0; i < count; i++) {
        pixels[i * 4 + 0] &= TYA_UML_TEXEL_CHANNEL_MASK;
        pixels[i * 4 + 1] &= TYA_UML_TEXEL_CHANNEL_MASK;
        pixels[i * 4 + 2] &= TYA_UML_TEXEL_CHANNEL_MASK;
        pixels[i * 4 + 3] = TYA_UML_TEXEL_ALPHA;
    }
    image = x1_picture_image(slot, width, height);
    if (image == 0)
        return -1;
    zr_image_update(image, pixels);
    slot->picture = image;
    if (cached_pixels_out != 0) {
        size_t pixel_bytes = (size_t)width * (size_t)height * 4;
        u8 *copy = malloc(pixel_bytes);

        if (copy != 0)
            memcpy(copy, pixels, pixel_bytes);
        *cached_pixels_out = copy;
    }
    return 0;
}

/*
 * Loads the text resource named by parameter->resource_id into the buffer: the
 * header, the text with its @-codes turned into font operations, and the
 * decoded images of the texture table. Returns 0.
 */
static int tyaUmlDispLoad(TyaUmlDispParam *parameter) {
    const TyaUmlTableEntry *table;
    TyaUmlCacheEntry *cached;
    TyaUmlCacheEntry *cache_slot;
    int cache_ok;
    size_t stream_size;
    unsigned short resource_id;
    unsigned int number;
    unsigned int owner;
    unsigned short plugins;
    ZmemScope *scope;
    u8 *area;
    u8 *file;
    u8 *out;
    const u8 *x1_cursor;
    u8 code;
    u32 bold;
    u32 shake;
    int count;
    int size;
    int blockSize;
    int bytes;
    int i;

    {
        int slot;

        for (slot = TYA_UML_IMAGE_COUNT - 1; slot >= 0; slot--)
            x1_image[slot].picture = 0;
    }

    resource_id = parameter->resource_id;
    parameter->mark_count = 0;
    parameter->render_scrolling = 0;

    area = work_area();
    if (area == 0)
        return 0;

    owner = owner_handle(parameter);
    plugins = x1_UmnMailSaveData()->plugin_unlock_flags;
    cached = uml_cache_find(parameter->resource_id, plugins, owner);
    if (cached != 0) {
        uml_cache_apply(cached, parameter, area);
        return 0;
    }

    uml_upload_invalidate();

    number = resource_id;
    name_0[12] = '0' + number % 10;
    number /= 10;
    name_0[11] = '0' + number % 10;
    number /= 10;
    name_0[10] = '0' + number % 10;
    number /= 10;
    name_0[9] = '0' + number % 10;

    out = area;
    size = x1_xglCdGetFileSize(name_0);
    blockSize = (size + TYA_UML_SECTOR_SIZE - 1) & -TYA_UML_SECTOR_SIZE;
    file = area - blockSize + TYA_UML_FILE_AREA_SIZE;
    x1_xglCdReadFile(name_0, file, 0, 1);

    *(TyaUmlHeader *)out = *(TyaUmlHeader *)file;
    out += TYA_UML_HEADER_SIZE;
    x1_cursor = file + TYA_UML_HEADER_SIZE;
    bold = 0;
    shake = 0;

    /* Copy the text, turning @-codes into font callbacks and effect packets. */
    for (;;) {
        if (*x1_cursor == 0) {
            break;
        }
        if (*x1_cursor < 32) {
            count = x1_xglFontGetSPcodeSize(*x1_cursor, x1_cursor);

            while (count >= 0) {
                *out++ = *x1_cursor;
                x1_cursor++;
                count--;
            }
        } else if (*x1_cursor == '@') {
            x1_cursor++;
            code = *x1_cursor++;
            switch (code) {
            case '(':
                if ((plugins & TYA_UML_PLUGIN_DISARM) == 0)
                    shake = 1;
                break;
            case ')': shake = 0; break;
            case '<':
                if ((plugins & TYA_UML_PLUGIN_DISARM_SUPPORT) != TYA_UML_PLUGIN_DISARM_SUPPORT)
                    bold = 1;
                break;
            case '>': bold = 0; break;
            case '*': out = write_callback(out, mark, owner); break;
            }
        } else if (shake != 0 || bold != 0) {
            int index;

            /* A hidden character: a "W" overprinted with a random letter between two effect codes. */
            out[0] = OV02_FONT_OP_EFFECT_PACKET;
            out[1] = -125;
            out[2] = -125;
            out[3] = 87;
            out[4] = 8;
            out[5] = -120;
            out[6] = -1;
            out[7] = -11;
            x1_cursor++;
            index = x1_xglSRand() & 3;
            out[8] = x1_tyaUmlEffectCodeTable[index];
            out[9] = 19;
            out[10] = 0;
            out[11] = 0;
            out += 12;
        } else {
            *out++ = *x1_cursor;
            x1_cursor++;
        }
    }

    /* End the text with a tail() callback. */
    out = write_callback(out, tail, owner);
    out[0] = 0;
    out = __builtin_align_up(out + 1, 16);
    stream_size = (size_t)(out - area);

    cache_slot = uml_cache_alloc_slot();
    cache_slot->stream = malloc(stream_size);
    cache_ok = cache_slot->stream != 0;
    if (cache_ok) {
        memcpy(cache_slot->stream, area, stream_size);
        cache_slot->stream_size = stream_size;
    }

    /*
     * Decode each picture of the table that has data. The original put a 16-byte transfer
     * header and the 16-bit texels of each picture behind the text and moved on by the size
     * of the texels from the header, so that the next header covered the last texels. The
     * port keeps the pixels in the picture's image and the same space in the work area, so
     * that bufferUsed is the original's.
     */
    table = ((const TyaUmlHeader *)file)->pictures;
    scope = 0;
    for (i = 0; i < TYA_UML_IMAGE_COUNT; i++) {
        if (table[i].dataOffset != 0) {
            int width;
            int height;

            if (scope == 0)
                scope = zmem_scope_open(ZMEM_SCREEN, "uml pictures");
            if (picture_load(&x1_image[i], file + table[i].dataOffset, scope, &width, &height,
                             cache_ok ? &cache_slot->images[i].pixels : 0) != 0) {
                cache_ok = 0;
                continue;
            }
            x1_image[i].x = table[i].originX;
            x1_image[i].y = table[i].originY;
            bytes = width * height * 2;
            out += bytes;
            out = __builtin_align_up(out, 16);
            x1_image[i].width = width;
            x1_image[i].height = height;
            if (cache_ok) {
                if (cache_slot->images[i].pixels == 0) {
                    cache_ok = 0;
                } else {
                    cache_slot->images[i].x = x1_image[i].x;
                    cache_slot->images[i].y = x1_image[i].y;
                    cache_slot->images[i].width = x1_image[i].width;
                    cache_slot->images[i].height = x1_image[i].height;
                }
            }
        }
    }
    if (scope != 0)
        zmem_scope_close(scope);

    parameter->loaded_resource_id = parameter->resource_id;
    parameter->bufferUsed = out - area;
    umlLoadedPlugins = plugins;
    if (cache_ok) {
        const ZGameRunArgs *session = x1_frame_session();

        cache_slot->valid = 1;
        cache_slot->resource_id = parameter->resource_id;
        cache_slot->plugins = plugins;
        cache_slot->owner = owner;
        cache_slot->last_used = ++umlCacheTick;
        cache_slot->buffer_used = parameter->bufferUsed;
        umlUploadedResourceId = parameter->resource_id;
        umlUploadedContext = session != 0 ? session->render : 0;
        for (i = 0; i < TYA_UML_IMAGE_COUNT; i++)
            umlUploadedImages[i] = x1_image[i].picture;
    } else {
        uml_cache_entry_free(cache_slot);
    }
    return 0;
}

/* Decodes a UML page JPEG into a heap RGBA buffer without touching x1_image or the GPU. */
static u8 *picture_decode_pixels(u8 *data, const char *log_path, ZmemScope *scope, int *width_out, int *height_out) {
    JpegDecodeControl request;
    u8 *pixels;
    u8 *copy;
    int width;
    int height;
    int count;
    int i;

    jpeg_size(data, &width, &height);
    *width_out = width;
    *height_out = height;
    if (width <= 0 || height <= 0 || width > TYA_UML_PICTURE_MAX || height > TYA_UML_PICTURE_MAX) {
        zlog_write(log_channel(), ZLOG_WARN, "a picture of %s of %d by %d pixels is not shown", log_path, width,
                   height);
        return 0;
    }
    pixels = scope != 0 ? zmem_alloc(scope, (size_t)width * (height + TYA_UML_PICTURE_SLACK_ROWS) * 4, 64,
                                     "uml picture")
                        : 0;
    if (pixels == 0)
        return 0;
    memset(&request, 0, sizeof(request));
    request.source = data;
    request.destination = pixels;
    x1_xglJpegDecode(&request);
    width = request.imageLimits.width;
    height = request.imageLimits.height;
    *width_out = width;
    *height_out = height;
    count = width * height;
    for (i = 0; i < count; i++) {
        pixels[i * 4 + 0] &= TYA_UML_TEXEL_CHANNEL_MASK;
        pixels[i * 4 + 1] &= TYA_UML_TEXEL_CHANNEL_MASK;
        pixels[i * 4 + 2] &= TYA_UML_TEXEL_CHANNEL_MASK;
        pixels[i * 4 + 3] = TYA_UML_TEXEL_ALPHA;
    }
    copy = malloc((size_t)count * 4);
    if (copy != 0)
        memcpy(copy, pixels, (size_t)count * 4);
    return copy;
}

/* Transforms a UML page's header and text into `dst`, returning the aligned end pointer. */
static u8 *uml_format_stream(u8 *dst, const u8 *file, unsigned short plugins, unsigned int owner) {
    u8 *out = dst;
    const u8 *x1_cursor = file + TYA_UML_HEADER_SIZE;
    u32 bold = 0;
    u32 shake = 0;

    *(TyaUmlHeader *)out = *(const TyaUmlHeader *)file;
    out += TYA_UML_HEADER_SIZE;
    for (;;) {
        if (*x1_cursor == 0)
            break;
        if (*x1_cursor < 32) {
            int count = x1_xglFontGetSPcodeSize(*x1_cursor, x1_cursor);

            while (count >= 0) {
                *out++ = *x1_cursor++;
                count--;
            }
        } else if (*x1_cursor == '@') {
            u8 code;

            x1_cursor++;
            code = *x1_cursor++;
            switch (code) {
            case '(':
                if ((plugins & TYA_UML_PLUGIN_DISARM) == 0)
                    shake = 1;
                break;
            case ')': shake = 0; break;
            case '<':
                if ((plugins & TYA_UML_PLUGIN_DISARM_SUPPORT) != TYA_UML_PLUGIN_DISARM_SUPPORT)
                    bold = 1;
                break;
            case '>': bold = 0; break;
            case '*': out = write_callback(out, mark, owner); break;
            }
        } else if (shake != 0 || bold != 0) {
            int index;

            /* A hidden character: a "W" overprinted with a random letter between two effect codes. */
            out[0] = OV02_FONT_OP_EFFECT_PACKET;
            out[1] = -125;
            out[2] = -125;
            out[3] = 87;
            out[4] = 8;
            out[5] = -120;
            out[6] = -1;
            out[7] = -11;
            x1_cursor++;
            index = x1_xglSRand() & 3;
            out[8] = x1_tyaUmlEffectCodeTable[index];
            out[9] = 19;
            out[10] = 0;
            out[11] = 0;
            out += 12;
        } else {
            *out++ = *x1_cursor++;
        }
    }
    out = write_callback(out, tail, owner);
    out[0] = 0;
    return __builtin_align_up(out + 1, 16);
}

/* Returns 1 if formatting `file` with `plugins` would enter a hidden-text span
 * ("@(" or "@<") and thus call x1_xglSRand(). */
static int uml_stream_uses_rng(const u8 *file, int file_size, unsigned short plugins) {
    int need_disarm = (plugins & TYA_UML_PLUGIN_DISARM) == 0;
    int need_support = (plugins & TYA_UML_PLUGIN_DISARM_SUPPORT) != TYA_UML_PLUGIN_DISARM_SUPPORT;
    const u8 *cursor;
    const u8 *end;

    if (!need_disarm && !need_support)
        return 0;
    cursor = file + TYA_UML_HEADER_SIZE;
    end = file + file_size;
    while (cursor < end && *cursor != 0) {
        if (*cursor < 32) {
            int count = x1_xglFontGetSPcodeSize(*cursor, cursor);

            if (count < 0 || end - cursor <= count)
                break;
            cursor += count + 1;
        } else if (*cursor == '@') {
            u8 code;

            cursor++;
            if (cursor >= end || *cursor == 0)
                break;
            code = *cursor++;
            if ((code == '(' && need_disarm) || (code == '<' && need_support))
                return 1;
        } else {
            cursor++;
        }
    }
    return 0;
}

/* Preloads `resource_id` into umlCache[] in the background without touching work_area(),
 * x1_image[], or umlLoadedPlugins (safe to call while TYA_UML_DB_LIST draws from work_area()). */
static void uml_cache_preload_bg(TyaUmlDispParam *parameter, int resource_id) {
    char path[18];
    memcpy(path, name_0, sizeof(path));
    unsigned int number;
    unsigned int owner;
    unsigned short plugins;
    int size;
    int blockSize;
    u8 *tmp_file;
    u8 *tmp_stream;
    u8 *out;
    size_t stream_size;
    int buffer_used;
    const TyaUmlTableEntry *table;
    TyaUmlCacheEntry *cache_slot;
    ZmemScope *scope = 0;
    int cache_ok;
    int i;

    if (parameter == 0 || resource_id < 0 || zrt_clock_mode() == ZRT_CLOCK_STEP)
        return;
    owner = owner_handle(parameter);
    plugins = x1_UmnMailSaveData()->plugin_unlock_flags;
    if (uml_cache_find(resource_id, plugins, owner) != 0)
        return;

    number = (unsigned int)resource_id;
    path[12] = (char)('0' + number % 10);
    number /= 10;
    path[11] = (char)('0' + number % 10);
    number /= 10;
    path[10] = (char)('0' + number % 10);
    number /= 10;
    path[9] = (char)('0' + number % 10);

    size = x1_xglCdGetFileSize(path);
    if (size <= TYA_UML_HEADER_SIZE)
        return;
    blockSize = (size + TYA_UML_SECTOR_SIZE - 1) & -TYA_UML_SECTOR_SIZE;
    if (blockSize <= 0 || blockSize > TYA_UML_FILE_AREA_SIZE)
        return;

    tmp_file = malloc((size_t)blockSize);
    tmp_stream = malloc(TYA_UML_FILE_AREA_SIZE);
    if (tmp_file == 0 || tmp_stream == 0) {
        free(tmp_file);
        free(tmp_stream);
        return;
    }
    if (x1_xglCdReadFile(path, tmp_file, 0, 1) < 0) {
        free(tmp_file);
        free(tmp_stream);
        return;
    }
    if (uml_stream_uses_rng(tmp_file, size, plugins)) {
        free(tmp_file);
        free(tmp_stream);
        return;
    }

    out = uml_format_stream(tmp_stream, tmp_file, plugins, owner);
    stream_size = (size_t)(out - tmp_stream);

    cache_slot = uml_cache_alloc_slot();
    cache_slot->stream = malloc(stream_size);
    cache_ok = cache_slot->stream != 0;
    if (cache_ok) {
        memcpy(cache_slot->stream, tmp_stream, stream_size);
        cache_slot->stream_size = stream_size;
    }
    free(tmp_stream);

    buffer_used = (int)stream_size;
    table = ((const TyaUmlHeader *)tmp_file)->pictures;
    for (i = 0; cache_ok && i < TYA_UML_IMAGE_COUNT; i++) {
        if (table[i].dataOffset != 0) {
            int width = 0;
            int height = 0;
            u8 *pixels;

            if (scope == 0)
                scope = zmem_scope_open(ZMEM_SCREEN, "uml pictures");
            pixels = picture_decode_pixels(tmp_file + table[i].dataOffset, path, scope, &width, &height);
            if (pixels == 0) {
                cache_ok = 0;
                break;
            }
            buffer_used = (buffer_used + width * height * 2 + 15) & ~15;
            cache_slot->images[i].pixels = pixels;
            cache_slot->images[i].x = table[i].originX;
            cache_slot->images[i].y = table[i].originY;
            cache_slot->images[i].width = (u16)width;
            cache_slot->images[i].height = (s16)height;
        }
    }
    if (scope != 0)
        zmem_scope_close(scope);
    free(tmp_file);

    if (cache_ok) {
        cache_slot->valid = 1;
        cache_slot->resource_id = resource_id;
        cache_slot->plugins = plugins;
        cache_slot->owner = owner;
        cache_slot->last_used = ++umlCacheTick;
        cache_slot->buffer_used = buffer_used;
    } else {
        uml_cache_entry_free(cache_slot);
    }
}

void x1_tyaUmlDispPreload(TyaUmlDispParam *parameter);

/* Preloads parameter->resource_id (from cache or disc) before the window begins sliding open. */
void x1_tyaUmlDispPreload(TyaUmlDispParam *parameter) {
    if (parameter == 0 || parameter->resource_id < 0)
        return;
    if (parameter->resource_id != parameter->loaded_resource_id ||
        umlLoadedPlugins != x1_UmnMailSaveData()->plugin_unlock_flags)
        tyaUmlDispLoad(parameter);
}

/* Font control stream drawn by xglFontPrint in tyaUmlDispType3: no effect, line height 12,
 * neutral colour, default width 4, proportional with wide ASCII, no wrap. */
static const char tyaUmlType3FontText[24] = {
    0x0D, 0x00, 0x15, 0x02, 0x01, 0x0C, 0x0C, 0x80, 0x80, 0x80, 0x15, 0x02,
    0x02, 0x04, 0x19, 0x03, 0x15, 0x03, 0x03, 0x00, 0x00, 0x00, 0x00, 0x00,
};
/* Path of db_fileno.txt, which dbfileno_load parses into base_tbl. */
const char x1_db_fileno_path[24] = "data\\umn\\db_fileno.txt";

/* rgba of a vertex: red in the low byte. */
static u32 uml_rgba(const u8 color[4]) {
    return (u32)color[0] | ((u32)color[1] << 8) | ((u32)color[2] << 16) | ((u32)color[3] << 24);
}

/*
 * The state of the page's sprites, decoded from the original's registers:
 *   TEST_1 0x70000: no alpha test, no destination alpha test, depth test on with GREATER.
 *   ALPHA_1 0x44: (Cs - Cd) * As + Cd, but no primitive enabled blending (PRIM ABE 0), so
 *     the colour is written as it comes.
 *   TEX0_1 0x664223800: the picture at the upload page, 16-bit texels, the texture's alpha
 *     used (TCC 1), MODULATE. The page is the runtime image of the slot here.
 *   TEX1_1 0: nearest sampling, no mipmaps. CLAMP_1 0: the texture repeats.
 *   SCISSOR_1: the render rectangle, its right and bottom edges inclusive.
 * The frame's alpha is the modulated alpha, the mask follows its top bit.
 */
static void uml_state(ZrState *state, const TyaUmlDispParam *parameter, ZrImage *image, unsigned int alpha) {
    zr_state_default(state);
    state->blend = ZR_BLEND_NONE;
    state->depth_test = ZR_DEPTH_GREATER;
    state->depth_write = 1;
    state->alpha_test = ZR_ATEST_ALWAYS;
    state->mask_write = alpha >= 0x80 ? ZR_MASK_SET : ZR_MASK_CLEAR;
    state->filter_linear = 0;
    state->clamp_u = 0;
    state->clamp_v = 0;
    state->scissor_enable = 1;
    state->scissor[0] = parameter->render_x - OV02_GS_ORIGIN_X;
    state->scissor[1] = parameter->render_y - OV02_GS_ORIGIN_Y;
    state->scissor[2] = parameter->render_width;
    state->scissor[3] = parameter->render_height;
    if (image != 0) {
        state->texture_function = ZR_TFX_MODULATE;
        state->texture_alpha = 1;
        state->texture.kind = ZR_TEXTURE_IMAGE;
        state->texture.image = image;
    } else {
        state->texture.kind = ZR_TEXTURE_NONE;
    }
}

/*
 * One sprite between two corners in pixels of the original drawing space, with the whole
 * texture across it (the original gave texel coordinates 0 to the picture's size).
 */
static void uml_sprite(ZrFrame *frame, int left, int top, int right, int bottom, u32 rgba, u32 depth) {
    Zr2dVertex corners[2];

    memset(corners, 0, sizeof(corners));
    corners[0].x = (left - OV02_GS_ORIGIN_X) * 16;
    corners[0].y = (top - OV02_GS_ORIGIN_Y) * 16;
    corners[1].x = (right - OV02_GS_ORIGIN_X) * 16;
    corners[1].y = (bottom - OV02_GS_ORIGIN_Y) * 16;
    corners[0].s = 0.0f;
    corners[0].t = 0.0f;
    corners[1].s = 1.0f;
    corners[1].t = 1.0f;
    corners[0].rgba = corners[1].rgba = rgba;
    corners[0].z = corners[1].z = depth & TYA_UML_DEPTH_MASK;
    corners[0].q = corners[1].q = 1.0f;
    corners[0].fog = corners[1].fog = 255;
    zr_2d_sprite(frame, corners);
}

/*
 * Font callback before the page text: limits the drawing to the render rectangle, fills it
 * with the first picture tiled from the scroll position, or with the page colour when there
 * is no first picture, then draws the other pictures that overlap it. The text that follows
 * stays inside the rectangle until tyaUmlDispType3Sub1.
 */
static void tyaUmlDispType3Sub0(FontDrawCursor *x1_cursor, void *argument) {
    TyaUmlDispParam *parameter = argument;
    TyaUmlImage *first = &x1_image[0];
    const TyaUmlHeader *header = (const TyaUmlHeader *)work_area();
    ZrFrame *frame = x1_cursor->frame;
    int rect_left = parameter->render_x - OV02_GS_ORIGIN_X;
    int rect_top = parameter->render_y - OV02_GS_ORIGIN_Y;
    u32 depth = (u32)parameter->color;
    ZrState state;
    int row;
    int column;
    int i;
    u16 height;

    if (frame == 0 || header == 0)
        return;

    /* First image: tiled across the render rectangle, modulated by the page colour. */
    if (first->picture != 0) {
        u32 rgba = uml_rgba(header->color);

        uml_state(&state, parameter, first->picture, header->color[3]);
        zr_2d_set_state(frame, &state);
        height = first->height;
        row = -(parameter->clip_y % (s16)height);
        if (row < parameter->render_height) {
            do {
                int top = parameter->render_y + row;

                column = -(parameter->clip_x % (s16)first->width);
                while (column < parameter->render_width) {
                    int left = parameter->render_x + column;

                    uml_sprite(frame, left, top, left + (s16)first->width, top + (s16)first->height, rgba, depth);
                    column += (s16)first->width;
                }
                row += (s16)first->height;
            } while (row < parameter->render_height);
        }
    } else {
        /* An untextured sprite of the page colour over the whole rectangle. */
        uml_state(&state, parameter, 0, header->color[3]);
        zr_2d_set_state(frame, &state);
        uml_sprite(frame, parameter->render_x, parameter->render_y, parameter->render_x + parameter->render_width,
                   parameter->render_y + parameter->render_height, uml_rgba(header->color), depth);
    }

    /* Remaining pictures that overlap the render rectangle, in their own colours, one step nearer. */
    for (i = 1; i < TYA_UML_IMAGE_COUNT; i++) {
        static const u8 neutral[4] = {0x80, 0x80, 0x80, 0x80};
        TyaUmlImage *tile = &x1_image[i];
        int dx;
        int dy;
        int end_x;
        int end_y;
        int left;
        int top;

        if (tile->picture == 0)
            continue;
        dx = tile->x - parameter->clip_x;
        dy = tile->y - parameter->clip_y;
        end_x = dx + (s16)tile->width;
        end_y = dy + tile->height;
        if (parameter->render_width < dx || end_x < 0 || parameter->render_height < dy || end_y < 0)
            continue;

        uml_state(&state, parameter, tile->picture, neutral[3]);
        zr_2d_set_state(frame, &state);
        left = parameter->render_x - parameter->clip_x + tile->x;
        top = parameter->render_y - parameter->clip_y + tile->y;
        uml_sprite(frame, left, top, left + (s16)tile->width, top + (s16)tile->height, uml_rgba(neutral), depth + 1);
    }

    x1_xglFontReloadTexture(x1_cursor, 1);
    x1_font_clip(x1_cursor, rect_left, rect_top, parameter->render_width, parameter->render_height);
}

/* Font callback after the page text: opens the clip to the whole frame again. */
static void tyaUmlDispType3Sub1(FontDrawCursor *x1_cursor, void *argument) {
    (void)argument;
    x1_font_clip(x1_cursor, 0, 0, x1_sRender.reso.frame_width, x1_sRender.reso.frame_height);
}

/*
 * Draws the type 3 text: an extension callback, the font stream, the header
 * text at the render position, then a second extension callback.
 */
static void tyaUmlDispType3(TyaUmlDispParam *parameter) {
    int render_x = parameter->render_x - OV02_GS_ORIGIN_X;
    int render_y = parameter->render_y - OV02_GS_ORIGIN_Y;
    u8 *area = work_area();
    int x;
    int y;

    if (area == 0)
        return;
    parameter->mark_count = 0;
    x1_xglFontPrintExtFunc((int)(parameter->color + TYA_UML_OT_BACKGROUND), tyaUmlDispType3Sub0, parameter);
    x1_xglFontPrint(0, 0, (int)(parameter->color + TYA_UML_OT_TEXT), tyaUmlType3FontText);

    x = render_x - parameter->clip_x;
    y = render_y - parameter->clip_y;
    x1_xglFontPrint(x, y, (int)(parameter->color + TYA_UML_OT_TEXT), (const char *)(area + TYA_UML_HEADER_SIZE));
    x1_xglFontPrintExtFunc((int)(parameter->color + TYA_UML_OT_BACKGROUND), tyaUmlDispType3Sub1, parameter);
}

/*
 * Draws the display. A negative resource_id clears the buffers and draws only
 * the type 3 text; another resource is loaded first. Returns -1 for a null
 * parameter and 0 otherwise.
 */
int x1_tyaUmlDispMain(TyaUmlDispParam *parameter) {
    u8 *area;

    if (parameter == 0)
        return -1;

    /* A draw run (main/step_loop.h) draws the page of the last pass and changes nothing: it
     * clears and loads nothing, and a page still to be loaded is not drawn. */
    if (x1_StepDrawRun) {
        if (parameter->resource_id >= 0 && parameter->resource_id != parameter->loaded_resource_id)
            return 0;
        tyaUmlDispType3(parameter);
        return 0;
    }
    if (parameter->resource_id < 0) {
        area = work_area();
        if (area != 0)
            memset(area, 0, 100);
        memset(x1_image, 0, sizeof(x1_image));
        uml_upload_invalidate();
        tyaUmlDispType3(parameter);
        return 0;
    }
    if (parameter->resource_id != parameter->loaded_resource_id ||
        umlLoadedPlugins != x1_UmnMailSaveData()->plugin_unlock_flags) {
        tyaUmlDispLoad(parameter);
        if (parameter->resource_id != parameter->loaded_resource_id)
            return 0;
    }

    tyaUmlDispType3(parameter);
    return 0;
}

/* Returns the text of record `id`, or 0 if it is missing or still locked. */
static u8 *find_text(TyaUmlTextRecord *record, int id) {
    for (;;) {
        int size = record->size;

        if (size == 0)
            return 0;
        if (id == record->id) {
            u8 *text = record->text;

            /* PORT: terminal=database shows every entry (x1_boot.h). */
            if (x1_xglFlagsGet(record->flag, 1) == 0 && !x1_boot_terminal_database())
                text = 0;
            return text;
        }
        record = (TyaUmlTextRecord *)((u8 *)record + size + 4);
    }
}

/*
 * Looks target_id up in the filtered table tbl. Returns its table value and
 * stores its 1-based position in *file_index, or returns -1 with *file_index set
 * to -1 when it is not there.
 */
static int get_fileno(int target_id, int *file_index) {
    s16 *entry = tbl;
    int index = 0;

    while (*entry != TYA_UML_TABLE_END) {
        s16 value = *entry;

        if (value != TYA_UML_TABLE_SEPARATOR && value != TYA_UML_TABLE_LOCKED) {
            index++;
            if (value - TYA_UML_ID_BASE == target_id) {
                *file_index = index;
                return value;
            }
        }
        entry++;
    }

    *file_index = -1;
    return -1;
}

/*
 * Returns the group of target_id in base_tbl, counted as the number of
 * separators before its entry, or -1 when it is not there.
 */
static int get_indexno(int target_id) {
    s16 *entry = base_tbl;
    int index = 0;

    while (*entry != TYA_UML_TABLE_END) {
        s16 value = *entry;

        if (value == TYA_UML_TABLE_SEPARATOR)
            index++;
        if (value != TYA_UML_TABLE_SEPARATOR && value != TYA_UML_TABLE_LOCKED && value - TYA_UML_ID_BASE == target_id)
            return index;
        entry++;
    }

    return -1;
}

/*
 * The inverse of get_indexno: walks base_tbl counting n down at every -1
 * separator and returns the running entry index once n reaches zero.
 */
static int get_selectno(int n) {
    s16 *entry = base_tbl;
    int index = 0;

    while (*entry != TYA_UML_TABLE_END) {
        s16 value = *entry;

        if (value == TYA_UML_TABLE_SEPARATOR)
            n--;
        if (value != TYA_UML_TABLE_SEPARATOR && value != TYA_UML_TABLE_LOCKED) {
            if (n == 0)
                return index;
            index++;
        }
        entry++;
    }

    return -1;
}

/* Parses db_fileno.txt into the base identifier table. */
static void dbfileno_load(void) {
    u8 *source = work_area();
    s16 *destination = base_tbl;
    int length;

    if (source == 0) {
        *destination = TYA_UML_TABLE_END;
        return;
    }
    length = x1_xglCdGetFileSize(x1_db_fileno_path);
    x1_xglCdReadFile(x1_db_fileno_path, source, 0, 1);
    source[length] = 0;

    while (*source != 0) {
        if ((u8)(*source - '0') < 10) {
            int value = 0;

            do {
                value = value * 10 + *source++ - '0';
            } while ((u8)(*source - '0') < 10);
            *destination = (s16)value;
        } else {
            if (*source != '-')
                goto skip_destination;
            *destination = TYA_UML_TABLE_SEPARATOR;
        }
        destination++;

        do {
        skip_destination:
            if ((u8)*source == 0)
                goto done;
        } while (*source++ != '\n');
    }

done:
    *destination = TYA_UML_TABLE_END;
}

typedef struct DbHeaderIndexEntry {
    int id;
    const TyaUmlTextRecord *record;
} DbHeaderIndexEntry;

static const TyaUmlTextRecord *dbheader_index_find(const DbHeaderIndexEntry *table, int id) {
    unsigned int slot = ((unsigned int)id * 2654435761u) & TYA_UML_DB_INDEX_MASK;
    unsigned int probe;

    for (probe = 0; probe < TYA_UML_DB_INDEX_SLOTS; probe++) {
        const DbHeaderIndexEntry *entry = &table[(slot + probe) & TYA_UML_DB_INDEX_MASK];

        if (entry->record == 0)
            return 0;
        if (entry->id == id)
            return entry->record;
    }
    return 0;
}

/*
 * Builds the filtered table tbl from base_tbl. Entries whose text is unlocked
 * get their text copied into the buffer; locked entries become
 * TYA_UML_TABLE_LOCKED. Sets database->foundCount and lastEntry.
 * Caches the built stream and table across list <-> view transitions until
 * unlock flags change or U.M.N. exits.
 */
static void dbheader_load(TyaUmlDatabase *database) {
    int size;
    int blockSize;
    u8 *area;
    u8 *file;
    s16 *dest;
    u8 *out;
    const s16 *source;
    int lines = 0;
    int found = 0;
    int terminal_db = x1_boot_terminal_database();
    int japanese = x1_release_is_japanese();
    DbHeaderIndexEntry index_table[TYA_UML_DB_INDEX_SLOTS];
    int index_count_used = 0;
    int index_overflow = 0;
    int flag_count = 0;
    u16 entry_flags[TYA_UML_BASE_TBL_MAX];
    u8 entry_unlocked[TYA_UML_BASE_TBL_MAX];

    area = work_area();
    if (area == 0) {
        static s16 empty_table[1] = {TYA_UML_TABLE_END};

        tbl = empty_table;
        database->foundCount = 0;
        database->lastEntry = -1;
        return;
    }
    if (uml_db_list_cache_valid() && dbListCache.stream_size <= TYA_UML_FILE_AREA_SIZE) {
        memcpy(area, dbListCache.stream, dbListCache.stream_size);
        tbl = dbListCache.tbl;
        memset(x1_image, 0, sizeof(x1_image));
        uml_upload_invalidate();
        database->foundCount = dbListCache.found_count;
        database->lastEntry = dbListCache.last_entry;
        return;
    }

    source = base_tbl;
    out = area;
    dbfileno_load();
    size = x1_xglCdGetFileSize(x1_tyaUmlDbHeaderPath);
    blockSize = (size + TYA_UML_SECTOR_SIZE - 1) & -TYA_UML_SECTOR_SIZE;
    file = out - blockSize + TYA_UML_FILE_AREA_SIZE;
    x1_xglCdReadFile(x1_tyaUmlDbHeaderPath, file, 0, 1);

    /* Index dbheader.lst in a single O(N) pass instead of O(M*N) find_text scans. */
    memset(index_table, 0, sizeof(index_table));
    {
        const TyaUmlTextRecord *record = (const TyaUmlTextRecord *)file;

        while (record->size != 0) {
            if (!index_overflow) {
                if (index_count_used >= (TYA_UML_DB_INDEX_SLOTS * 3) / 4) {
                    index_overflow = 1;
                } else {
                    unsigned int slot = ((unsigned int)record->id * 2654435761u) & TYA_UML_DB_INDEX_MASK;
                    unsigned int probe;

                    for (probe = 0; probe < TYA_UML_DB_INDEX_SLOTS; probe++) {
                        DbHeaderIndexEntry *e = &index_table[(slot + probe) & TYA_UML_DB_INDEX_MASK];

                        if (e->record == 0) {
                            e->id = record->id;
                            e->record = record;
                            index_count_used++;
                            break;
                        }
                        /* Keep the first record with this id, matching find_text. */
                        if (e->id == record->id)
                            break;
                    }
                }
            }
            record = (const TyaUmlTextRecord *)((const u8 *)record + record->size + 4);
        }
    }

    tbl = (s16 *)(file - TYA_UML_FILTERED_TABLE_SIZE);
    dest = tbl;

    memset(out, 0, 100);
    out += TYA_UML_HEADER_SIZE;
    memset(x1_image, 0, sizeof(x1_image));
    uml_upload_invalidate();

    out[0] = 8;
    out[1] = 8;
    /* The Japanese program writes 16. */
    out[3] = japanese ? 16 : 24;
    out[2] = 0;
    out += 4;

    for (;;) {
        s16 value;

        while (*source == TYA_UML_TABLE_SEPARATOR) {
            *dest++ = *source;
            source++;
        }
        value = *source;
        if (value == TYA_UML_TABLE_END) {
            int tbl_count;
            size_t stream_size;

            *dest++ = value;
            *out++ = 0;
            database->foundCount = found;
            database->lastEntry = lines - 1;

            tbl_count = (int)(dest - tbl);
            stream_size = (size_t)(out - area);
            uml_db_list_cache_clear();
            if (!index_overflow && tbl_count > 0 && tbl_count <= TYA_UML_BASE_TBL_MAX &&
                stream_size <= TYA_UML_FILE_AREA_SIZE) {
                dbListCache.stream = malloc(stream_size);
                if (dbListCache.stream != 0) {
                    memcpy(dbListCache.stream, area, stream_size);
                    dbListCache.stream_size = stream_size;
                    memcpy(dbListCache.tbl, tbl, (size_t)tbl_count * sizeof(s16));
                    if (flag_count > 0) {
                        memcpy(dbListCache.entry_flags, entry_flags, (size_t)flag_count * sizeof(u16));
                        memcpy(dbListCache.entry_unlocked, entry_unlocked, (size_t)flag_count * sizeof(u8));
                    }
                    dbListCache.entry_flag_count = flag_count;
                    dbListCache.found_count = found;
                    dbListCache.last_entry = lines - 1;
                    dbListCache.files = x1_files_system();
                    dbListCache.japanese = japanese;
                    dbListCache.terminal_db = terminal_db;
                    dbListCache.valid = 1;
                    tbl = dbListCache.tbl;
                }
            }
            return;
        } else {
            const u8 *text = 0;

            if (!index_overflow) {
                const TyaUmlTextRecord *rec = dbheader_index_find(index_table, value);

                if (rec != 0) {
                    u8 unlocked = (x1_xglFlagsGet(rec->flag, 1) != 0 || terminal_db) ? 1 : 0;

                    if (flag_count < TYA_UML_BASE_TBL_MAX) {
                        entry_flags[flag_count] = rec->flag;
                        entry_unlocked[flag_count] = unlocked;
                        flag_count++;
                    }
                    if (unlocked)
                        text = rec->text;
                }
            } else {
                text = find_text((TyaUmlTextRecord *)file, value);
            }

            if (text != 0) {
                *dest++ = *source;
                while (*text != 0) {
                    u8 ch = *text;

                    if (ch < 32) {
                        int count = x1_xglFontGetSPcodeSize(ch, text);

                        for (; count >= 0; count--) {
                            *out++ = *text++;
                        }
                    } else {
                        *out++ = *text++;
                    }
                }
                found++;
            } else {
                *dest++ = TYA_UML_TABLE_LOCKED;
            }
            *out++ = '\n';
            source++;
            lines++;
        }
    }
}

/* The number of index entries the cursor runs over: the 26 letters, or with the Japanese release's
 * data the 11 of its bar (releases.md). */
static int index_count(void) {
    return x1_release_is_japanese() ? TYA_UML_INDEX_COUNT_JAPAN : TYA_UML_INDEX_COUNT;
}

/* Prints the index bar, highlighting database->indexCursor: 26 letters, or with the Japanese
 * release's data the 10 kana rows of its program, further right, each label four bytes. */
static void disp_index(TyaUmlDatabase *database, int suffix) {
    TyaUmlDispParam *display = &database->display;
    int ot = (int)(display->color + 4);
    const int japanese = x1_release_is_japanese();
    int i;

    x1_xglFontPrint(display->render_x + display->render_width - (japanese ? 0x7CC : 0x824),
                 display->render_y + display->render_height - 0x71C, ot,
                 japanese ? tyaUmlIndexBarHeaderJapan : x1_tyaUmlIndexBarHeaderText);
    if (japanese) {
        for (i = 0; i < TYA_UML_INDEX_SHOWN_JAPAN; i++) {
            if (i == database->indexCursor)
                x1_xglFontPrintDirectOT(ot, x1_text(X1_TEXT_OV02_TYA_UML_INDEX_HIGHLIGHT_TEXT));
            else
                x1_xglFontPrintDirectOT(ot, x1_text(X1_TEXT_OV02_TYA_UML_INDEX_NORMAL_TEXT));
            x1_xglFontPrintDirectOT(ot, idx_kana + i * 4);
            if (suffix != 0) {
                msg_8[2] = suffix >> 8;
                msg_8[3] = suffix;
                x1_xglFontPrintDirectOT(ot, msg_8);
            }
        }
        return;
    }
    for (i = 0; i < TYA_UML_INDEX_COUNT; i++) {
        if (i == database->indexCursor)
            x1_xglFontPrintDirectOT(ot, x1_text(X1_TEXT_OV02_TYA_UML_INDEX_HIGHLIGHT_TEXT));
        else
            x1_xglFontPrintDirectOT(ot, x1_text(X1_TEXT_OV02_TYA_UML_INDEX_NORMAL_TEXT));
        x1_xglFontPrintDirectOT(ot, idx_7 + i * 2);
        if (suffix != 0) {
            msg_8[2] = suffix >> 8;
            msg_8[3] = suffix;
            x1_xglFontPrintDirectOT(ot, msg_8);
        }
    }
}

/*
 * Runs one frame of the database screen: open, header load, list, text view and
 * close. Returns -1 for a null database, 1 for an unknown state and 0 otherwise.
 */
int x1_tyaUmlDatabaseMain(TyaUmlDatabase *database) {
    ECursolMainData *cursorB;
    ECursolMainData *cursorA;
    MenuTopMenuPanel *menu;
    WindowDX *window;

    if (database == 0)
        return -1;

    window = database->window;
    menu = database->menu;
    cursorA = database->cursorA;
    cursorB = database->cursorB;

    /*
     * A draw run (main/step_loop.h) changes nothing: it draws what the last pass drew, with the
     * scroll of the text view where the picture has reached. The list moves by whole rows and
     * stays as the pass left it.
     */
    if (x1_StepDrawRun) {
        switch (database->state) {
        case TYA_UML_DB_LIST:
            x1_WindowDXMain(window);
            x1_MenuSelectWindow(window, menu);
            if (window->state == WINDOWDX_STATE_READY) {
                if (database->topRow != 0)
                    x1_eCursolMain(cursorA);
                if (database->topRow + database->rowsPerPage - 1 != database->lastEntry)
                    x1_eCursolMain(cursorB);
                tyaUmlDispType3(&database->display);
            }
            disp_index(database, 0);
            return 0;
        case TYA_UML_DB_VIEW_TEXT: {
            s16 shownMax;

            x1_StepShownAgain(&database->display.clip_y);
            shownMax = (s16)(database->display.clip_height - database->display.render_height);
            if (shownMax < 0)
                shownMax = 0;
            x1_tyaUmlDispMain(&database->display);
            if (database->display.clip_y != 0)
                x1_eCursolMain(cursorA);
            if (database->display.clip_y != shownMax)
                x1_eCursolMain(cursorB);
            return 0;
        }
        case TYA_UML_DB_CLOSE:
        case TYA_UML_DB_CLOSE_2:
        case TYA_UML_DB_CLOSE_3:
            x1_WindowDXMain(window);
            x1_MenuSelectWindow(window, menu);
            disp_index(database, database->state - 3);
            return 0;
        default: return 0;
        }
    }

    switch (database->state) {
    /* Open the window and place its two cursors, then load the header. */
    case TYA_UML_DB_INIT:
        database->listCursor = 0;
        database->indexCursor = 0;
        x1_WindowDXSet(window);
        window->x = database->display.render_x - OV02_GS_ORIGIN_X;
        window->style = (int)(database->display.color + 1);
        window->y = database->display.render_y - OV02_GS_ORIGIN_Y;
        window->width = database->display.render_width;
        window->height = database->display.render_height;
        window->state = WINDOWDX_STATE_OPEN;
        x1_MenuSelectWindow(window, menu);
        x1_WindowDXMain(window);
        menu->marker.active = 1;
        menu->rows = 0;
        menu->text = 0;
        x1_eCursolSet(cursorA, 1);
        cursorA->state = E_MODE_SHOW_START;
        cursorA->x = window->x + window->width - 17;
        cursorA->y = window->y + 4;
        cursorA->work = (int)(database->display.color + 2);
        x1_eCursolSet(cursorB, 2);
        cursorB->state = E_MODE_SHOW_START;
        cursorB->work = (int)(database->display.color + 2);
        cursorB->x = window->x + window->width - 17;
        cursorB->y = window->y + window->height - 19;
        database->topRow = 0;
        database->rowsPerPage = database->display.render_height / TYA_UML_ROW_HEIGHT;
        /* fall through */
    case TYA_UML_DB_LOAD_HEADER:
        dbheader_load(database);
        database->state = TYA_UML_DB_LIST;
        /* fall through */
    /* List: move the cursor, open the selected text on Circle, close on Cross. */
    case TYA_UML_DB_LIST: {
        s16 origCursor;
        s16 indexCursor;
        int direction;
        int limit;
        s16 sel;
        s16 fileNo;
        int suffix;
        u16 pressed;
        u16 repeat;

        origCursor = database->listCursor;
        if (x1_PadData.mappedRepeat & PAD_UP)
            database->listCursor--;
        if (x1_PadData.mappedRepeat & PAD_DOWN)
            database->listCursor++;

        while (0 < database->topRow && database->listCursor < database->topRow + 1)
            database->topRow--;

        while (database->topRow + database->rowsPerPage <= database->lastEntry &&
               database->topRow + database->rowsPerPage - 2 < database->listCursor)
            database->topRow++;

        if (database->listCursor < 0)
            database->listCursor = 0;
        if (database->listCursor > database->lastEntry)
            database->listCursor = database->lastEntry;
        if (database->listCursor != origCursor)
            x1_xglSoundEffectNormalDirect(SE_CURSOR);

        menu->x1_cursor = database->listCursor - database->topRow;
        database->display.clip_y = database->topRow * TYA_UML_ROW_HEIGHT;
        database->indexCursor = get_indexno(database->listCursor);
        fileNo = get_fileno(database->listCursor, &suffix);
        database->fileIndex = suffix;

        if (x1_PadData.half_2a & PAD_CIRCLE) {
            if (fileNo >= 0) {
                window->state = WINDOWDX_STATE_READY;
                x1_xglSoundEffectNormalDirect(SE_DECIDE);
                database->display.resource_id = fileNo;
                database->display.clip_y = 0;
                tyaUmlDispLoad(&database->display);
                database->state = TYA_UML_DB_VIEW_TEXT;
                return 0;
            }
            x1_xglSoundEffectNormalDirect(SE_BUZZER);
        }
        if (x1_PadData.half_2a & PAD_CROSS) {
            database->indexCursor = index_count();
            database->state = TYA_UML_DB_CLOSE;
            window->state = WINDOWDX_STATE_CLOSE;
        }

        pressed = x1_PadData.mappedPressed;
        repeat = x1_PadData.mappedRepeat;
        indexCursor = database->indexCursor;
        limit = ((pressed & (PAD_LEFT | PAD_RIGHT | PAD_SQUARE)) == 0) ? indexCursor : -1;
        direction = 0;
        if (x1_PadData.half_2a & PAD_SQUARE)
            direction = 1;
        if (pressed & PAD_RIGHT)
            direction = 1;
        if (pressed & PAD_LEFT)
            direction = -1;
        if (repeat & PAD_RIGHT)
            direction = 1;
        if (repeat & PAD_LEFT)
            direction = -1;

        while (direction != 0) {
            indexCursor = indexCursor + direction;
            if (indexCursor < 0)
                indexCursor = index_count() - 2;
            if (indexCursor >= index_count() - 1)
                indexCursor = 0;
            sel = get_selectno(indexCursor);
            if (sel >= 0) {
                database->listCursor = sel;
                break;
            }
        }

        if (limit >= 0 && ((direction > 0 && indexCursor < limit) || (direction < 0 && limit < indexCursor))) {
            indexCursor = limit;
            database->listCursor = get_selectno(indexCursor);
        }
        if (indexCursor != database->indexCursor)
            x1_xglSoundEffectNormalDirect(SE_CURSOR);
        database->indexCursor = indexCursor;

        x1_WindowDXMain(window);
        x1_MenuSelectWindow(window, menu);
        if (window->state == WINDOWDX_STATE_READY) {
            if (database->topRow != 0)
                x1_eCursolMain(cursorA);
            if (database->topRow + database->rowsPerPage - 1 != database->lastEntry)
                x1_eCursolMain(cursorB);
            tyaUmlDispType3(&database->display);
            /* Warm the UML page cache for the highlighted keyword once the cursor settles
             * so opening it with Circle is instantaneous, without disturbing work_area(). */
            if (fileNo >= 0 && database->listCursor == origCursor && zrt_clock_mode() != ZRT_CLOCK_STEP)
                uml_cache_preload_bg(&database->display, fileNo);
        }
        disp_index(database, 0);
        break;
    }
    /* Text view: scroll with Up and Down, return to the list on Cross. */
    case TYA_UML_DB_VIEW_TEXT: {
        s16 max;
        s16 scrollFrom;

        max = (s16)(database->display.clip_height - database->display.render_height);
        if (max < 0)
            max = 0;
        scrollFrom = x1_StepShownLogical(&database->display.clip_y);
        if (x1_PadData.mappedRepeat & PAD_UP)
            database->display.clip_y -= TYA_UML_SCROLL_STEP;
        if (x1_PadData.mappedRepeat & PAD_DOWN)
            database->display.clip_y += TYA_UML_SCROLL_STEP;
        if (database->display.clip_y < 0)
            database->display.clip_y = 0;
        if (database->display.clip_y > max)
            database->display.clip_y = max;
        /* The picture shows the scroll of this step reached of the way. */
        x1_StepShownMove(&database->display.clip_y, scrollFrom, database->display.clip_y);
        if (x1_PadData.half_2a & PAD_CROSS) {
            x1_xglSoundEffectNormalDirect(SE_CANCEL);
            database->display.resource_id = -1;
            database->state = TYA_UML_DB_LOAD_HEADER;
        }
        x1_tyaUmlDispMain(&database->display);
        if (database->display.clip_y != 0)
            x1_eCursolMain(cursorA);
        if (database->display.clip_y != max)
            x1_eCursolMain(cursorB);
        return 0;
    }
    /* Close: redraw the window and index bar, one close state per frame. Keep the UML page
     * and keyword-list caches warm until U.M.N. exits (tsk_umn_object_task_main.c). */
    case TYA_UML_DB_CLOSE:
    case TYA_UML_DB_CLOSE_2:
    case TYA_UML_DB_CLOSE_3:
        x1_WindowDXMain(window);
        x1_MenuSelectWindow(window, menu);
        disp_index(database, database->state - 3);
        database->state = database->state + 1;
        return 0;
    default: return 1;
    }
    return 0;
}

/* Sets a display parameter to no resource, full-screen render and clip rectangles, and the default colour. */
int x1_tyaUmlDispParamReset(TyaUmlDispParam *parameter, int mode) {
    (void)mode;
    parameter->resource_id = -1;
    parameter->render_x = 0;
    parameter->render_y = 0;
    parameter->render_width = OV02_SCREEN_WIDTH;
    parameter->render_height = OV02_SCREEN_HEIGHT;
    parameter->color = 0x00FFFF00ULL;
    parameter->clip_x = 0;
    parameter->clip_y = 0;
    parameter->clip_width = OV02_SCREEN_WIDTH;
    parameter->clip_height = OV02_SCREEN_HEIGHT;
    parameter->loaded_resource_id = -1;
    return 0;
}

TyaUmlImage x1_image[TYA_UML_IMAGE_COUNT] = {{0}};

/* Uses work_buffer for the loads and clears the picture slots. A null work_buffer selects
 * the loader's own work area. */
void x1_tyaUmlDispInit2(u8 *work_buffer) {
    x1_tyaUmlDispCacheClear();
    umlWorkArea = work_buffer;
}

/* Uses the loader's own work area (the original's fixed area at 0x01000000). */
void x1_tyaUmlDispInit(void) {
    x1_tyaUmlDispInit2(0);
}

static char name_0[18] = "data\\umn\\0000.uml";

static const char *idx_7 = X1_TEXT_CELL(X1_TEXT_OV02_UML_INDEX_LETTERS);

static char msg_8[5] = "\010\210";

/* The labels of the Japanese release's index bar, four bytes each: the first kana of each row. */
static const char *idx_kana = X1_TEXT_CELL(X1_TEXT_OV02_TYA_UML_IDX_KANA);

/* Text: {effect params 2,2 #000000}{effect 2}: the Japanese bar's header. */
static const char tyaUmlIndexBarHeaderJapan[16] = "\016\002\002\000\000\000\r\002";

unsigned char x1_UmnMailData[256] = {0};

const unsigned char x1_tyaUmlEffectCodeTable[4] = {'O', 'Q', 'V', 'Y'};

const char x1_tyaUmlDbHeaderPath[24] = "data\\umn\\dbheader.lst";

const char x1_tyaUmlIndexBarHeaderText[16] = "\016\001\002\000\000\000\r\002";

/* TEXT: cells of the tables of this file that x1_text_mount fills. */
static const X1TextCell x1_text_cells[] = {
    X1_TEXT_POINTER_CELL(idx_7, X1_TEXT_OV02_UML_INDEX_LETTERS),
    X1_TEXT_POINTER_CELL(idx_kana, X1_TEXT_OV02_TYA_UML_IDX_KANA),
};
X1_TEXT_CELLS(x1_text_cells)
