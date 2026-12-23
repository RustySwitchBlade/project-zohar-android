/*
 * Original TU 65 of the battle overlay: 0x00a9d888..0x00a9e668 (31 functions)
 *
 * The face cut-ins ("kao" is Japanese for face): a character's face picture (JPEG), its voice and its caption are shown
 * together over the battle, and the letterbox band of the camera window is switched on and off. The old "sound slot"
 * names are cut-in records.
 */
#include "common.h"
#include "ov02/ksprite.h"
#include "x3_frame.h"
#include "x3_memory.h"
#include "x3_picture.h"
#include "x3_sound.h"
#include "main/sound_driver.h"
#include "main/runtime.h"
#include "main/sound_driver.h"
#include "main/xglCdReadQueue.h"
#include "main/xgl_jpeg.h"
#include "ov02/kaogura.h"
#include "main/assert_fail.h"
#include "main/xglDebugFile.h"
#include "main/xgl_2.h"
#include "main/xgl_matrix_stack.h"
#include "main/gs_packet_setup.h"
#include "main/xgl_render.h"
#include "main/xgl_thread.h"
#include "main/Packet.h"
#include "zohar/zstep.h"

typedef signed char s8;

typedef int s32;

typedef short s16;

typedef unsigned int u32;

typedef unsigned char u8;

/* gFaceCutIns (the cut-in table) holds two cut-in records. */
#define FACE_CUT_IN_COUNT 2

/* One entry of gFaceCutInPlacements: the cut-in's model transform. */
typedef struct FaceCutInPlacement {
    Vector4 translation;
    Vector4 rotation; /* x: yaw (xglMatrixStackRotY), y: pitch (xglMatrixStackRotX) */
} FaceCutInPlacement;

/* The gFaceCutInPlacements index the SOUND_SLOT_FLAG_* flags of faceCutInStart select (centre, left, right). */
enum { FACE_CUT_IN_PLACEMENT_CENTER, FACE_CUT_IN_PLACEMENT_LEFT, FACE_CUT_IN_PLACEMENT_RIGHT };

typedef struct FaceCutInRecord {
    float matrix[4][4];          
    Vector4 unk_40;              
    s32 inUse;                   
    const FaceCutInImage *image; /* cleared by faceCutInEnable */
    const char **captionName;    /* written by faceCutInSetCaptionName */
    s32 tag;                     /* written by faceCutInSetTag */
    u8 *jpegBytes;               /* file buffer of the CD read, decoded by faceCutInJpegReadDone */
    u8 *decodedBuffer;           /* JpegDecodeControl.decodedBuffer */
    s32 enabled;                 /* set by faceCutInEnable */
    s32 playState;               /* 2 and 3 count as finished (faceCutInIsFinished) */
    s32 timer;                   /* compared with the limit while playState is 1 */
    s32 unk_74;                  
    s32 unk_78;                  
    f32 unk_7C;                  
    f32 unk_80;                  
    f32 unk_84;                  /* float argument of faceCutInJpegLoad */
} FaceCutInRecord;

/* gFaceCutIns: the two cut-in records, then the state of the caption file read. */
typedef struct FaceCutInTable {
    FaceCutInRecord cutIns[FACE_CUT_IN_COUNT]; 
    u8 *workBuffer;                            
    s32 startConfirmState;                     /* 1 becomes 2 in captionConfirmStart */
    s32 unk_128;                               /* cleared by musicQueueReset */
    s32 sampleAverage;                         /* written by faceCutInVoiceLevelSample */
    s32 paused;                                /* written by faceCutInVoiceSetPaused */
} FaceCutInTable;

/* Fixed work memory below the overlay (x3_memory.h): a picture file buffer and a decode buffer per cut-in, then the
 * caption file buffer. */
/* Camera window rectangles: the whole 512x448 frame, and the horizontal band set by cameraWindowSetBand. */
#define CAMERA_WINDOW_WIDTH 0x200
#define CAMERA_WINDOW_HEIGHT 0x1C0
#define CAMERA_BAND_TOP 0x45
#define CAMERA_BAND_BOTTOM 0x17B
/* FaceCutInRecord.playState: 1 is timed (the timer runs against its limit), 2 a requested stop and 3 a released cut-in;
 * faceCutInIsFinished counts 2 and 3 as finished. */
#define FACE_CUT_IN_VOICE_SLOT 1

#define FACE_CUT_IN_RELEASED 3
/* gFaceCutIns.startConfirmState: 1 while the confirm read runs, 2 once captionConfirmStart has run. */
#define CAPTION_CONFIRM_IDLE 0

/* Sound slot 1 plays the cut-in voice: faceCutInVoicePlay and faceCutInVoiceSetPaused play and pause it (it is a sound
 * driver slot, not a cut-in). */

static FaceCutInTable gFaceCutIns;
extern s32 x3_gLetterboxFlag;

/* PORT: previous/current scale and fade of each face cut-in for smooth 120+ fps pop-in/out. */
typedef struct FaceCutInStepSnap {
    s32 valid;
    Vector4 prevScale;
    Vector4 curScale;
    f32 prevFade;
    f32 curFade;
    uint64_t logic;
} FaceCutInStepSnap;

static FaceCutInStepSnap sFaceCutInStep[FACE_CUT_IN_COUNT];
static u8 sFaceCutInDirty[FACE_CUT_IN_COUNT];
static ZrImage *sFaceCutInImage[FACE_CUT_IN_COUNT];
static uint64_t sFaceCutInGen[FACE_CUT_IN_COUNT];

/* Read-only tables of this TU (read by asm functions and by the C ones below), in address order. */
const FaceCutInPlacement x3_gFaceCutInPlacements[3] = {
    {{0.0f, 1.5f, -10.0f, 1.0f}, {0.0f, 0.34906587f, 0.0f, 0.0f}},
    {{-2.79999995f, 0.0f, -10.0f, 1.0f}, {0.261799395f, 0.0f, 0.0f, 0.0f}},
    {{2.79999995f, 0.0f, -10.0f, 1.0f}, {-0.261799395f, 0.0f, 0.0f, 0.0f}}};

const f32 x3_gFaceCutInKeyframes[36] = {
    0.5f,         0.00999999978f, 1.0f,          0.75f, 0.00999999978f, 1.0f,          1.0f,         0.0149999997f,
    1.0f,         1.25f,          0.0199999996f, 1.0f,  1.5f,           0.0250000004f, 1.0f,         1.20000005f,
    0.100000001f, 0.5f,           1.10000002f,   0.5f,  0.699999988f,   1.0f,          0.800000012f, 0.800000012f,
    1.0f,         0.899999976f,   0.899999976f,  1.0f,  0.939999998f,   1.0f,          1.0f,         0.980000019f,
    1.0f,         1.0f,           1.0f,          1.0f};

const f32 x3_gFaceCutInColourKeys[16] = {1.0f, 1.0f,         1.0f,         1.0f, 0.699999988f, 0.800000012f,
                                      1.0f, 0.600000024f, 0.600000024f, 1.0f, 0.400000006f, 0.400000006f,
                                      1.0f, 0.200000003f, 0.200000003f, 0.0f};

const char x3_gCaptionControlCodes[120] =
    "$bg3;$prop1;$han1;$xx0,24;$xx1,8;$xx2,0;$xx6,1;$alpha0,2,0,2,0,0x80;$shadow+1,+1,01000000;$col707070;\x12"
    "\x10"
    "\x10"
    "";

const DoublewordVector4 x3_gFaceCutInDefaultRect = {{0.0f, 0.0f, 0.300000012f, 1.0f}};

void x3_xglCameraSetWindow(struct XglCamera *camera, s32 left, s32 top, s32 right, s32 bottom);

void x3_faceCutInSetState(FaceCutInRecord *cutIn, s32 newPlayState) {
    cutIn->timer = 0;
    cutIn->playState = newPlayState;
}

void x3_faceCutInVoiceLevelSample(s32 unused_arg0, s32 unused_arg1, s16 *samples) {
    FaceCutInTable *cutInTable;
    s16 *sampleCursor;
    s16 runningAverage;
    s16 sampleValue;
    s32 sampleIndex;
    u32 sampleSum;
    s32 scaledSum;

    cutInTable = &gFaceCutIns;
    runningAverage = samples[0];
    sampleCursor = samples + 1;
    for (sampleIndex = 0; sampleIndex < 7; sampleIndex++) {
        sampleValue = *sampleCursor;
        sampleCursor += 1;
        sampleSum = runningAverage + sampleValue;
        scaledSum = (sampleSum + (sampleSum >> 0x1F)) << 0xF;
        runningAverage = scaledSum >> 0x10;
    }

    cutInTable->sampleAverage = runningAverage;
}

void x3_letterboxOff(void);

/* Puts the sample tap on the stream of the voice slot, which the caption timing and the level read. A slot without a
 * stream (no work buffer) has no tap. */
static void x3_faceCutInVoiceTapSet(X3SndStreamTap tap) {
    X3SndStream *stream = x3_soundSlotStream(FACE_CUT_IN_VOICE_SLOT);

    if (stream != 0) {
        x3_snd_stream_set_tap(stream, tap);
    }
}

void x3_faceCutInsInit(void) {
    memset(&gFaceCutIns, 0, sizeof(FaceCutInTable));
    memset(sFaceCutInStep, 0, sizeof(sFaceCutInStep));
    sFaceCutInDirty[0] = sFaceCutInDirty[1] = 1;
    sFaceCutInImage[0] = sFaceCutInImage[1] = 0;
    sFaceCutInGen[0] = sFaceCutInGen[1] = 0;
    gFaceCutIns.cutIns[0].jpegBytes = x3_memWindowAt(X3_WIN_FACE_FILE_0);
    gFaceCutIns.cutIns[1].jpegBytes = x3_memWindowAt(X3_WIN_FACE_FILE_1);
    gFaceCutIns.cutIns[0].decodedBuffer = x3_memWindowAt(X3_WIN_FACE_DECODE_0);
    gFaceCutIns.cutIns[1].decodedBuffer = x3_memWindowAt(X3_WIN_FACE_DECODE_1);
    gFaceCutIns.workBuffer = x3_memWindowAt(X3_WIN_SYSTEM_CNF);
    x3_faceCutInVoiceTapSet(x3_faceCutInVoiceLevelSample);
    x3_gLetterboxFlag = 1;
}

void x3_faceCutInsShutdown(void) {
    x3_letterboxOff();
    x3_faceCutInVoiceTapSet(0);
}

/* CD read callback set up by faceCutInJpegLoad: the argument is the request, whose parameter is the number of the cut-in
 * record. Decodes the JPEG face picture just read. */
void x3_faceCutInJpegReadDone(void *argument) {
    CdFileRequest *fileRequest = argument;
    JpegDecodeControl decodeControl;
    FaceCutInRecord *cutIn;
    u8 *jpegBytes;

    cutIn = &gFaceCutIns.cutIns[fileRequest->callbackParam];
    cutIn->enabled = 1;
    memset(&decodeControl, 0, sizeof(JpegDecodeControl));
    /* jpegBytes is read before decodedBuffer is stored: two direct member assignments differ by 2 words. */
    jpegBytes = cutIn->jpegBytes;
    decodeControl.decodedBuffer = cutIn->decodedBuffer;
    decodeControl.jpegBytes = jpegBytes;
    x3_xglJpegDecode(&decodeControl);
    if ((u32)fileRequest->callbackParam < FACE_CUT_IN_COUNT) {
        sFaceCutInDirty[fileRequest->callbackParam] = 1;
    }
    x3_seVoiceStartDefault(0x27);
}

void x3_captionConfirmStart(void *unused) {
    if (gFaceCutIns.startConfirmState == FACE_CUT_IN_VOICE_SLOT) {
        gFaceCutIns.startConfirmState = FACE_CUT_IN_COUNT;
    }
}

#include "gs.h"

typedef long long s64;

void x3_faceCutInVoicePlay(const char **voiceName);
s32 x3_faceCutInsAllFree(void);
int x3_soundSlotStatus(int cutInNumber);
void x3_caption_begin(s8 *text);
s32 x3_faceCutInVoiceBusy(s32 value);
void x3_captionTableReset(void);

/* Returns the cut-in record number slotNumber of cutInTable. */
static inline FaceCutInRecord *faceCutInAt(FaceCutInTable *cutInTable, s32 slotNumber) {
    return &cutInTable->cutIns[slotNumber];
}

/* Per-frame update of the face cut-ins (gFaceCutIns): pops the pictures in and out with the keyframe tables, starts the
 * caption and the voice, samples the voice level into unk_128, and updates the tags of the in-use cut-ins once every
 * cut-in is idle and the voice is done. */
void x3_faceCutInsUpdate(void) {
    FaceCutInTable *cutInTable;
    FaceCutInRecord *cutIn;
    s32 voiceSlotStatus;
    s32 allIdle;
    s32 slotIndex;
    s32 voiceLevel;
    f32 scaleX;
    f32 scaleY;
    f32 fade;

    cutInTable = &gFaceCutIns;
    allIdle = 1;
    voiceSlotStatus = x3_soundSlotStatus(FACE_CUT_IN_VOICE_SLOT);
    if (cutInTable->paused != 0) {
        return;
    }
    for (slotIndex = 0; slotIndex < FACE_CUT_IN_COUNT; slotIndex++) {
        if (faceCutInAt(cutInTable, slotIndex)->inUse != 0 && faceCutInAt(cutInTable, slotIndex)->playState == 0) {
            allIdle = 0;
            break;
        }
    }
    if (cutInTable->startConfirmState == FACE_CUT_IN_COUNT) {
        x3_caption_begin((char *)cutInTable->workBuffer);
        cutInTable->startConfirmState = 3;
    }
    if (cutInTable->startConfirmState == 3 && x3_faceCutInVoiceBusy(voiceSlotStatus) != 0) {
        /* The played time of the voice in hundredths of a second, as frames of 30 a second. */
        voiceLevel = x3_snd_stream_time_hundredths(x3_soundSlotStream(FACE_CUT_IN_VOICE_SLOT));
        cutInTable->unk_128 = voiceLevel * 30 / 100;
    }
    if (allIdle != 0 && x3_faceCutInVoiceBusy(voiceSlotStatus) == 0) {
        for (slotIndex = 0; slotIndex < FACE_CUT_IN_COUNT; slotIndex++) {
            cutIn = &cutInTable->cutIns[slotIndex];
            if (cutIn->inUse != 0) {
                if (cutIn->tag & 0x1000) {
                    cutIn->tag = (cutIn->tag & ~0x1000) | 0x400;
                }
                if (cutIn->playState == FACE_CUT_IN_VOICE_SLOT && (cutIn->tag & 0x10000) == 0) {
                    x3_faceCutInSetState(cutIn, FACE_CUT_IN_COUNT);
                }
            }
        }
        x3_captionTableReset();
    }
    x3_faceCutInsAllFree();
    cutIn = cutInTable->cutIns;
    for (slotIndex = 0; slotIndex < FACE_CUT_IN_COUNT; slotIndex++, cutIn++) {
        const s32 wasVisible = cutIn->inUse != 0 && cutIn->enabled == 1;
        /* On tick 0 (playState == 0, timer == 0) the cut-in has not been drawn yet; its initial
         * unk_40 = {1, 0, 1} must not be interpolated backwards into keyframe 0 ({0.5, 0.01, 1}). */
        const s32 hadDrawn = wasVisible && !(cutIn->playState == 0 && cutIn->timer == 0);
        const Vector4 prevScale = cutIn->unk_40;
        const f32 prevFade = cutIn->unk_7C;

        if (wasVisible) {
            if (cutIn->playState == 0) {
                if (cutIn->timer < 12) {
                    scaleX = x3_gFaceCutInKeyframes[cutIn->timer * 3];
                    scaleY = (&x3_gFaceCutInKeyframes[1])[cutIn->timer * 3];
                    fade = (&x3_gFaceCutInKeyframes[2])[cutIn->timer * 3];
                    cutIn->unk_40.x = scaleX;
                    cutIn->unk_40.y = scaleY;
                    cutIn->unk_7C = fade;
                } else if (cutInTable->startConfirmState != FACE_CUT_IN_VOICE_SLOT) {
                    x3_faceCutInVoicePlay(cutIn->captionName);
                    cutIn->unk_40.z = 1.0f;
                    cutIn->unk_40.y = 1.0f;
                    cutIn->unk_40.x = 1.0f;
                    cutIn->unk_7C = 1.0f;
                    x3_faceCutInSetState(cutIn, FACE_CUT_IN_VOICE_SLOT);
                }
            } else if (cutIn->playState == FACE_CUT_IN_COUNT) {
                if (cutIn->timer < 5) {
                    scaleX = x3_gFaceCutInColourKeys[cutIn->timer * 3];
                    scaleY = (&x3_gFaceCutInColourKeys[1])[cutIn->timer * 3];
                    fade = (&x3_gFaceCutInColourKeys[2])[cutIn->timer * 3];
                    cutIn->unk_40.x = scaleX;
                    cutIn->unk_40.y = scaleY;
                    cutIn->unk_7C = fade;
                } else {
                    x3_faceCutInSetState(cutIn, FACE_CUT_IN_RELEASED);
                    cutIn->inUse = 0;
                }
            }
            cutIn->timer++;
        }
        if (hadDrawn && cutIn->inUse != 0 && cutIn->enabled == 1) {
            sFaceCutInStep[slotIndex].prevScale = prevScale;
            sFaceCutInStep[slotIndex].curScale = cutIn->unk_40;
            sFaceCutInStep[slotIndex].prevFade = prevFade;
            sFaceCutInStep[slotIndex].curFade = cutIn->unk_7C;
            sFaceCutInStep[slotIndex].valid = 1;
            sFaceCutInStep[slotIndex].logic = x3_xglStepLogicFrame();
        } else {
            sFaceCutInStep[slotIndex].valid = 0;
        }
    }
}

s32 x3_soundSlotStatus(s32 slotNumber);

void x3_faceCutInVoiceSetPaused(s32 paused) {
    FaceCutInTable *cutInTable = &gFaceCutIns;

    if (x3_soundSlotStatus(FACE_CUT_IN_VOICE_SLOT) != 0) {
        if (paused != 0) {
            x3_soundSlotSetPause(FACE_CUT_IN_VOICE_SLOT, 1);
        } else {
            x3_soundSlotSetPause(FACE_CUT_IN_VOICE_SLOT, 0);
        }
    }
    cutInTable->paused = paused;
}

/* The picture of a face cut-in: the decoder writes 128 by 128 pixels of 4 bytes, red first, with alpha 0. */
#define FACE_PICTURE_WIDTH 128
#define FACE_PICTURE_HEIGHT 128
/* Alpha of the picture's pixels on the original's scale: the picture was sent as 24-bit pixels, which show as opaque. */
#define FACE_PICTURE_ALPHA 0x80
/* Half-extent of the rectangle in model space, and the translation of the rectangle in front of the cut-in. */
#define FACE_RECT_EDGE 1.0f

void x3_captionPlayIndex(s32 index);
void x3_xglFontPrint(int x, int y, unsigned int color, const char *text);
void x3_xglMatrixStackScale(const Vector4 *vector);

/* The image of the decoded picture of a cut-in, filled once when decoded (dirty flag) rather than every frame. */
static ZrImage *faceCutInImage(FaceCutInRecord *cutIn) {
    static u8 rgba[FACE_PICTURE_WIDTH * FACE_PICTURE_HEIGHT * 4];
    ZrImage *image;
    uint64_t gen;
    s32 slot = (s32)(cutIn - gFaceCutIns.cutIns);
    s32 pixel;

    image = x3_picture_image(cutIn->decodedBuffer, FACE_PICTURE_WIDTH, FACE_PICTURE_HEIGHT);
    if (image == 0) {
        return 0;
    }
    gen = x3_picture_image_generation(cutIn->decodedBuffer);
    if (slot >= 0 && slot < FACE_CUT_IN_COUNT && !sFaceCutInDirty[slot] && sFaceCutInImage[slot] == image &&
        gen != 0 && sFaceCutInGen[slot] == gen) {
        return image;
    }
    for (pixel = 0; pixel < FACE_PICTURE_WIDTH * FACE_PICTURE_HEIGHT; pixel++) {
        rgba[pixel * 4 + 0] = cutIn->decodedBuffer[pixel * 4 + 0];
        rgba[pixel * 4 + 1] = cutIn->decodedBuffer[pixel * 4 + 1];
        rgba[pixel * 4 + 2] = cutIn->decodedBuffer[pixel * 4 + 2];
        rgba[pixel * 4 + 3] = FACE_PICTURE_ALPHA;
    }
    zr_image_update(image, rgba);
    if (slot >= 0 && slot < FACE_CUT_IN_COUNT) {
        sFaceCutInDirty[slot] = 0;
        sFaceCutInImage[slot] = image;
        sFaceCutInGen[slot] = gen;
    }
    return image;
}

/* Draws the caption text and each face cut-in that is in use, enabled and has an image: a textured rectangle
 * transformed by the camera, the cut-in's matrix, its scale and its translation. The caption control codes are drawn
 * while startConfirmState is 3.
 *
 * PORT: captions stay centred in a wider picture (ZR_ANCHOR_CENTRE), while left and right face cut-ins keep to the
 * interface edges (ZR_ANCHOR_LEFT / ZR_ANCHOR_RIGHT) and centre cut-ins stay centred. */
void x3_faceCutInsDraw(XglPacket *packet) {
    SpriteRectPrim rectPrim;
    Matrix4 savedMatrix;
    FaceCutInRecord *cutIn;
    struct XglCamera *camera;
    FaceCutInTable *cutInTable;
    s32 slotIndex;
    s32 alpha;
    int savedAnchor;

    (void)packet;
    savedAnchor = x3_frame_anchor();
    cutInTable = &gFaceCutIns;
    camera = x3_xglStudioGetCamera2(0);
    /* PORT: the battle HUD hooks (x3_sceneDrawLayers / x3_sceneDispatchFrame, slot 10) run again on
     * draw runs and flush the font queue before xglRenderMove's X3_KEEP_FONT capture, so captions
     * queued here (slot 9) are not in X3_KEEP_FONT and must be queued on draw runs too (with
     * x3_captionStepText keeping its cursor frozen while x3_StepDrawRun is set). When no slot-10
     * hook is installed, xglRenderMove keeps and replays the caption via X3_KEEP_FONT instead. */
    if (cutInTable->startConfirmState == 3 &&
        (!x3_StepDrawRun || x3_gRenderStateBlock.finalPacketCallbacks[X3_RENDER_HOOK_GAME_LOOP] != 0)) {
        x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
        x3_xglFontPrint(0, 0, 0xFFFFFF, x3_gCaptionControlCodes);
        x3_captionPlayIndex(cutInTable->unk_128);
    }

    for (slotIndex = 0; slotIndex < FACE_CUT_IN_COUNT; slotIndex++) {
        cutIn = &cutInTable->cutIns[slotIndex];
        if (cutIn->inUse != 0 && cutIn->enabled == 1 && cutIn->image != 0) {
            const FaceCutInStepSnap *snap = &sFaceCutInStep[slotIndex];
            const int interp =
                zstep_active() && x3_StepShown < 1.0f && snap->valid && snap->logic == x3_xglStepPictureLogicFrame();
            Vector4 drawScale = cutIn->unk_40;
            f32 drawFade = cutIn->unk_7C;

            if (interp) {
                const f32 r = x3_StepShown;

                drawScale.x = snap->prevScale.x + (snap->curScale.x - snap->prevScale.x) * r;
                drawScale.y = snap->prevScale.y + (snap->curScale.y - snap->prevScale.y) * r;
                drawScale.z = snap->prevScale.z + (snap->curScale.z - snap->prevScale.z) * r;
                drawFade = snap->prevFade + (snap->curFade - snap->prevFade) * r;
            }
            if (cutIn->tag & FACE_CUT_IN_FLAG_LEFT) {
                x3_frame_anchor_set(ZR_ANCHOR_LEFT);
            } else if (cutIn->tag & FACE_CUT_IN_FLAG_RIGHT) {
                x3_frame_anchor_set(ZR_ANCHOR_RIGHT);
            } else {
                x3_frame_anchor_set(ZR_ANCHOR_CENTRE);
            }
            alpha = (s32)(cutIn->unk_80 * drawFade);
            rectPrim.left = -FACE_RECT_EDGE;
            rectPrim.top = FACE_RECT_EDGE;
            rectPrim.right = FACE_RECT_EDGE;
            rectPrim.bottom = -FACE_RECT_EDGE;
            rectPrim.offsetX = 0;
            rectPrim.offsetY = 0;
            rectPrim.extentX = FACE_PICTURE_WIDTH;
            rectPrim.extentY = FACE_PICTURE_HEIGHT;
            rectPrim.color[0] = 0x80;
            rectPrim.color[1] = 0x80;
            rectPrim.color[2] = 0x80;
            rectPrim.color[3] = alpha;
            rectPrim.texOriginX = 0;
            rectPrim.texOriginY = 0;
            rectPrim.texWidth = FACE_PICTURE_WIDTH;
            rectPrim.texHeight = FACE_PICTURE_HEIGHT;
            rectPrim.image = faceCutInImage(cutIn);
            x3_xglMatrixStackUnit();
            x3_xglMatrixStackMul(camera->travel.transform.rows);
            x3_xglMatrixStackMul(cutIn->matrix);
            x3_xglMatrixStackScale(&drawScale);
            x3_xglMatrixStackTrans(&x3_gFaceCutInDefaultRect.vector);
            x3_xglMatrixStackSave(savedMatrix);
            x3_spriteRectDraw(&rectPrim, savedMatrix);
        }
    }
    x3_frame_anchor_set(savedAnchor);
}

extern const FaceCutInPlacement x3_gFaceCutInPlacements[];
/* indexed by FACE_CUT_IN_PLACEMENT_* */
static char gFaceCutInPathBuffer[128];
static char gFaceCutInLanguageCode[16];
int x3_xglCdGetFileSize(const char *path);
void x3_faceCutInJpegLoad(FaceCutInRecord *cutIn, const char *path, f32 value);
void x3_faceCutInEnable(FaceCutInRecord *cutIn);
void x3_captionConfirmLoad(const char *path);

void x3_faceCutInStart(s32 slotNumber, const FaceCutInImage *image, const char **captionName, s32 soundFlags) {
    FaceCutInRecord *cutIn = &gFaceCutIns.cutIns[slotNumber];
    const Vector4 *rotation;
    u32 placementOffset;
    s32 placement;

    cutIn->inUse = 1;
    cutIn->tag = soundFlags;
    cutIn->image = image;
    cutIn->captionName = captionName;
    cutIn->playState = 0;
    cutIn->timer = 0;
    cutIn->unk_40.x = 1.0f;
    cutIn->unk_40.y = 0.0f;
    cutIn->unk_40.z = 1.0f;
    cutIn->unk_40.w = 1.0f;
    cutIn->unk_7C = 1.0f;
    cutIn->unk_80 = 100.0f;
    cutIn->unk_84 = 80.0f;
    cutIn->unk_74 = 0;
    cutIn->unk_78 = 2;

    if (soundFlags & FACE_CUT_IN_FLAG_LEFT) {
        placement = FACE_CUT_IN_PLACEMENT_LEFT;
    } else if (soundFlags & FACE_CUT_IN_FLAG_RIGHT) {
        placement = FACE_CUT_IN_PLACEMENT_RIGHT;
    } else {
        placement = FACE_CUT_IN_PLACEMENT_CENTER;
    }

    x3_xglMatrixStackUnit();
    /* A byte offset advanced in place: &gFaceCutInPlacements[placement].translation / .rotation was compiled and keeps
     * the same 118 words but adds 16 to the table address and swaps s0/s1 (12 words). */
    placementOffset = placement * sizeof(FaceCutInPlacement);
    x3_xglMatrixStackTrans((const Vector4 *)((const u8 *)x3_gFaceCutInPlacements + placementOffset));
    placementOffset += sizeof(Vector4);
    rotation = (const Vector4 *)((const u8 *)x3_gFaceCutInPlacements + placementOffset);
    x3_xglMatrixStackRotY(rotation->x);
    x3_xglMatrixStackRotX(rotation->y);
    x3_xglMatrixStackSave(cutIn->matrix);

    if (image != 0) {
        sprintf(gFaceCutInPathBuffer, "bat\\bat_face\\%s.jpg", image->name);
        x3_faceCutInJpegLoad(cutIn, gFaceCutInPathBuffer, image->unk_04);
    } else {
        x3_faceCutInEnable(cutIn);
    }
    if (captionName != 0) {
        x3_xglGetLanguageCode(gFaceCutInLanguageCode);
        sprintf(gFaceCutInPathBuffer, "mov/%s/bat/%s.txt", gFaceCutInLanguageCode, *captionName);
        if (x3_xglCdGetFileSize(gFaceCutInPathBuffer) > 0) {
            x3_captionConfirmLoad(gFaceCutInPathBuffer);
        } else {
            x3_captionTableReset();
        }
    }
}

static char gFaceCutInVoiceNameBuffer[128];

void x3_faceCutInVoicePlay(const char **voiceName) {
    if (voiceName != 0) {
        sprintf(gFaceCutInVoiceNameBuffer, "bat_voice\\%s", *voiceName);
        x3_soundSlotStartNumbered(FACE_CUT_IN_VOICE_SLOT, gFaceCutInVoiceNameBuffer);
        x3_faceCutInVoiceTapSet(x3_faceCutInVoiceLevelSample);
    }
}

void x3_faceCutInVoiceStop(void) {
    x3_soundSlotStop(FACE_CUT_IN_VOICE_SLOT);
}

s32 x3_faceCutInVoiceBusy(s32 value) {
    if (value == 5 || value == 0 || value == 6) {
        return 0;
    }
    return 1;
}

void x3_faceCutInJpegLoad(FaceCutInRecord *cutIn, const char *path, f32 value) {
    CdFileRequest cdRequest;

    cutIn->unk_84 = value;
    cutIn->enabled = 0;
    x3_xglCdFileRequestClear(&cdRequest);
    cdRequest.path = path;
    cdRequest.fileBuffer = cutIn->jpegBytes;
    cdRequest.callback = x3_faceCutInJpegReadDone;
    cdRequest.callbackParam = (int)(cutIn - gFaceCutIns.cutIns);
    cdRequest.channel = 0;
    if (x3_xglCdReadRecordPrepare(&cdRequest) == 0) {
        x3_assertFailed("bSuccess", "kaogura.euc.c", 0x2B2);
    }
}

void x3_faceCutInEnable(FaceCutInRecord *cutIn) {
    cutIn->image = 0;
    cutIn->enabled = 1;
}

void x3_cameraWindowSetBand(s32 flag);

/* Reads path into the work buffer; captionConfirmStart is the completion callback. */
void x3_captionConfirmLoad(const char *path) {
    CdFileRequest cdRequest;

    gFaceCutIns.startConfirmState = FACE_CUT_IN_VOICE_SLOT;
    gFaceCutIns.unk_128 = 0;
    x3_cameraWindowSetBand(1);
    x3_xglCdFileRequestClear(&cdRequest);
    cdRequest.path = path;
    cdRequest.fileBuffer = gFaceCutIns.workBuffer;
    cdRequest.callback = x3_captionConfirmStart;
    cdRequest.callbackParam = 0;
    cdRequest.channel = 0;
    x3_caption_begin(0);
    if (x3_xglCdReadRecordPrepare(&cdRequest) == 0) {
        x3_assertFailed("bSuccess", "kaogura.euc.c", 0x2D3);
    }
}

void x3_cameraWindowSetFull(s32 flag);

void x3_captionTableReset(void) {
    gFaceCutIns.startConfirmState = CAPTION_CONFIRM_IDLE;
    gFaceCutIns.unk_128 = 0;
    x3_cameraWindowSetFull(0);
    x3_caption_begin(0);
}

void x3_faceCutInVoiceStop();

void x3_faceCutInRequestStop(s32 cutInNumber) {
    FaceCutInRecord *cutIn;

    cutIn = &gFaceCutIns.cutIns[cutInNumber];
    if ((cutIn->inUse != 0) && (cutIn->playState != FACE_CUT_IN_COUNT)) {
        x3_faceCutInVoiceStop();
        x3_faceCutInSetState(cutIn, FACE_CUT_IN_COUNT);
    }
}

void x3_faceCutInSetTag(s32 cutInNumber, s32 tag) {
    gFaceCutIns.cutIns[cutInNumber].tag = tag;
}

void x3_faceCutInRelease(s32 cutInNumber) {
    FaceCutInRecord *cutIn;

    cutIn = &gFaceCutIns.cutIns[cutInNumber];
    x3_faceCutInSetState(cutIn, FACE_CUT_IN_RELEASED);
    cutIn->inUse = 0;
}

/* Returns inUse (+0x50), not the tag member (+0x5C) that faceCutInSetTag writes. */
s32 x3_faceCutInGetInUse(s32 cutInNumber) {
    return gFaceCutIns.cutIns[cutInNumber].inUse;
}

s32 x3_faceCutInIsFinished(s32 cutInNumber, s32 timerLimit) {
    s32 playState;
    u32 stateMinusTwo;
    FaceCutInRecord *cutIn;

    cutIn = &gFaceCutIns.cutIns[cutInNumber];
    playState = cutIn->playState;
    stateMinusTwo = playState - 2;
    if ((stateMinusTwo < 2U) || ((playState == FACE_CUT_IN_VOICE_SLOT) && (cutIn->timer >= timerLimit))) {
        return 1;
    }
    return 0;
}

s32 x3_faceCutInsAllFree(void) {
    s32 slotIndex;

    for (slotIndex = 0; slotIndex < FACE_CUT_IN_COUNT; slotIndex++) {
        if (gFaceCutIns.cutIns[slotIndex].inUse != 0) {
            return 0;
        }
    }
    return 1;
}

void x3_faceCutInSetCaptionName(s32 cutInNumber, const char **captionName) {
    gFaceCutIns.cutIns[cutInNumber].captionName = captionName;
}

void x3_faceCutInsReset(void) {
    gFaceCutIns.cutIns[0].captionName = 0;
    gFaceCutIns.cutIns[1].captionName = 0;
    x3_faceCutInVoiceStop();
}

void x3_letterboxFlagClear();

void x3_letterboxOn(void) {
    x3_cameraWindowSetBand(1);
    x3_letterboxFlagClear();
}

void x3_letterboxFlagSet();

void x3_letterboxOff(void) {
    x3_cameraWindowSetFull(1);
    x3_letterboxFlagSet();
}

void x3_cameraWindowSetBand(s32 flag) {
    struct XglCamera *camera;

    if (flag != 0 || x3_gLetterboxFlag != 0) {
        camera = x3_xglStudioSelectGetActiveCamera(0);
        x3_xglCameraSetWindow(camera, 0, CAMERA_BAND_TOP, CAMERA_WINDOW_WIDTH, CAMERA_BAND_BOTTOM);
    }
}

void x3_cameraWindowSetFull(s32 flag) {
    struct XglCamera *camera;

    if (flag != 0 || x3_gLetterboxFlag != 0) {
        camera = x3_xglStudioSelectGetActiveCamera(0);
        x3_xglCameraSetWindow(camera, 0, 0, CAMERA_WINDOW_WIDTH, CAMERA_WINDOW_HEIGHT);
    }
}

void x3_letterboxFlagSet(void) {
    x3_gLetterboxFlag = 1;
}

void x3_letterboxFlagClear(void) {
    x3_gLetterboxFlag = 0;
}

s32 x3_gLetterboxFlag = 1;
