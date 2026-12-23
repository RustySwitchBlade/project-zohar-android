/* The lens flares of the sdv effect player: the flare table (sdvFlareTable.c, sdvFlareAccess.c) and the flare draw
 * (sdvFlare.c).
 *
 * PORT: one definition of the table for the three files. The original's accessors file declared its own view of the
 * table with the heads and image records as opaque byte blocks of 0x90 and 0x18 bytes. A head holds a pointer to its
 * key run, so the head grows on a 64-bit host and the byte views no longer agree with the table. Every file now uses
 * these types. The table lives in memory only (it is never saved or read from a file), so its size is free. */
#ifndef INCLUDE_MAIN_SDVFLARE_H
#define INCLUDE_MAIN_SDVFLARE_H

#include "common.h"
#include "shared.h"
#include "main/sdv.h"

#define SDV_FLARE_HEAD_COUNT 16
#define SDV_FLARE_IMAGE_COUNT 64
/* The image records one flare head lists, and the flares one owner starts. */
#define SDV_FLARE_HEAD_IMAGES 16
#define SDV_FLARE_OWNER_HEADS 4

/* One key of a flare (0x30 bytes of the effect script, read in place): start vector (position, w = scale), end vector
 * (tint, w = alpha) and the key's time and tag. A time of 0x1000 or more ends the run. */
typedef struct SdvFlareKey {
    Vector4 start;       /* +0x00 */
    Vector4 end;         /* +0x10 */
    unsigned short time; /* +0x20 */
    unsigned short tag;  /* +0x22: the ghost sprite set */
    unsigned char unmodeled_24[0x0C];
} SdvFlareKey;
_Static_assert(sizeof(SdvFlareKey) == 0x30, "a flare key is 0x30 bytes of the script");

/* One part (sprite) of a flare, 0x10 bytes of the effect script: weight, kind and the two image and palette pairs. */
typedef struct SdvFlarePart {
    float weight;        /* +0x00: size weight of the sprite */
    short kind;          /* +0x04: sprite kind 1, 2 or 3; 0x1000 or more ends the list */
    unsigned char blend; /* +0x06 */
    unsigned char unmodeled_07;
    short image0;   /* +0x08 */
    short palette0; /* +0x0A */
    short image1;   /* +0x0C */
    short palette1; /* +0x0E */
} SdvFlarePart;
_Static_assert(sizeof(SdvFlarePart) == 0x10, "a flare part is 0x10 bytes of the script");

/* One image record of the 64-entry image table: the picture of one flare sprite. pictureTex0 is the texture word of
 * the first image pair, the picture the sprite is drawn with, maskTex0 that of the second pair, which is drawn first
 * into the alpha of the picture as a mask (0 for none). */
typedef struct SdvFlareImage {
    u64 pictureTex0;      /* +0x00 */
    u64 maskTex0;         /* +0x08 */
    float weight;         /* +0x10: size weight of the sprite */
    signed char kind;     /* +0x14: 1 glow at the light, 2 ghost chain, 3 far sprite */
    unsigned char blend;  /* +0x15: 1 additive, 2 subtractive, else alpha blending */
    unsigned char width;  /* +0x16: of the first image pair, in texels */
    unsigned char height; /* +0x17 */
} SdvFlareImage;

/* The flags word of a flare head: bit 0 the matrix follows its source every frame, bit 1 the ghosts turn towards the
 * screen centre, bit 2 the last key is held instead of released. */
#define SDV_FLARE_FOLLOW_SOURCE 1u
#define SDV_FLARE_TURN_GHOSTS 2u
#define SDV_FLARE_HOLD_LAST_KEY 4u

/* One flare head of the 16-entry head table: the placement matrix, the motion block and the image record ids. The
 * motion block runs from position to keys, which the release clears. */
typedef struct SdvFlareHead {
    Matrix4 placement;     /* +0x00: carries position into the world */
    Vector4 position;      /* +0x40 */
    Vector4 heading;       /* +0x50: tint (x, y, z) and alpha (w) */
    float previousScale;   /* +0x60: the scale of the ghost chain */
    unsigned short time;   /* +0x64: frames since the head was claimed */
    short keyIndex;        /* +0x66: -1 for a flare that holds its last key */
    unsigned short tag;    /* +0x68: the ghost sprite set */
    const SdvFlareKey *keys; /* +0x6C on the console: the key run in the effect script */
    signed char imageIds[SDV_FLARE_HEAD_IMAGES]; /* +0x70: image records of the flare, -1 for none */
    u64 keyFlags;                                /* +0x80: SDV_FLARE_ bits */
} SdvFlareHead;

/* The lens flare table: flare heads, image records, their claim flags and the two search cursors. */
typedef struct SdvFlareTable {
    SdvFlareHead heads[SDV_FLARE_HEAD_COUNT];
    SdvFlareImage imageRecords[SDV_FLARE_IMAGE_COUNT];
    signed char headFlags[SDV_FLARE_HEAD_COUNT];   /* 1 while the head is claimed */
    signed char imageFlags[SDV_FLARE_IMAGE_COUNT]; /* 1 while the image record is claimed */
    unsigned char headCursor;                      /* the next head to try */
    unsigned char imageCursor;                     /* the next image record to try */
} SdvFlareTable;

extern SdvFlareTable x3_gSdvFlareTable;

/* The flare owner of an effect record (the block at +0xE4 of the record, 16 bytes on the console): a sequence (its
 * time, its rows and the row reached, the stride is not read) and the head indices of the four flares it started. A
 * row is two halfwords: the frame and the offset of a key run in the effect script. The record lives in memory only. */
typedef struct SdvFlareOwner {
    SdvSequence sequence;                       /* +0x00: keys is 0 when the effect has no flares */
    signed char headIds[SDV_FLARE_OWNER_HEADS]; /* +0x0C: head of each flare started, -1 for none */
} SdvFlareOwner;

void *x3_sdvFlareHeadGet(unsigned int headIndex);
void *x3_sdvFlareImageGet(unsigned int recordIndex);
int x3_sdvFlareAllocHead(void);
void x3_sdvFlareHeadRelease(int headIndex);
int x3_sdvFlareAllocImage(void);
void *x3_sdvFlareImageRelease(int imageIndex);
void x3_sdvFlareInitTable(void);
void x3_sdvFlareEncodeImagePair(u64 *tex0Out, unsigned char *outWidth, unsigned char *outHeight, int listType,
                                unsigned int imageIndex, unsigned int paletteIndex);
void x3_sdvFlareUpdateOwner(SdvFlareOwner *owner, const void *scriptBase, int elapsed);
void x3_sdvFlareBlockDraw(SdvFlareOwner *block, int resourceType);
void x3_sdvReleaseFlareBlock(SdvFlareOwner *block);
void x3_sefPacketFlush(void);
/* PORT: the flare heads between two logic frames (see sefShowBegin in seft.c). */
void x3_sdvFlareShowKeep(unsigned long long logic);
void x3_sdvFlareShowPut(float r);
void x3_sdvFlareShowTake(void);
void x3_sdvFlareShowForget(int index);
void x3_sdvFlareShowAudit(unsigned long long logic, float reached);

#endif
