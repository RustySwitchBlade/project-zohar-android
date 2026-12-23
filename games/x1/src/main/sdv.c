#include "common.h"
#include "shared.h"
#include "main/sdv.h"
#include "sdv.h"
#include "main/m_ef_obj.h"
#include "main/m_math.h"
#include "main/sef_print.h"
#include "main/xgl_studio.h"
#include "quadword.h"
#include "engine/zgs_vec.h"
#include "x1_frame.h"
#include "main/xgl_thread.h"
#include "main/game_defocus.h"

/* Interpolates one key field between key0 and key1; blend is the 8-bit fraction. */
#define SDV_BLEND(dest, field)                                                                                         \
    (dest) =                                                                                                           \
        (key1->field == key0->field ? key0->field                                                                      \
                                    : (key0->field + (((key1->field - key0->field) * blend + 128) >> 8)) & 0xffff)

/* An event of the sound timeline: four words, the last two the sound number. */
typedef struct SdvSoundEvent {
    short command;
    short latch;
    unsigned short sound_low;
    unsigned short sound_high;
} SdvSoundEvent;

/* An event of the trail timeline: eighteen words. */
typedef struct SdvAlterEvent {
    unsigned short unmodeled_00;
    short life;
    unsigned short mode;
    unsigned short blend;
    short rgba[4];
    short selector[2];
    short max_samples;
    unsigned short shrink;
    unsigned short image_frames;
    short length;
    short images[2][2]; /* image and palette numbers of up to two images, -1 for none */
} SdvAlterEvent;

_Static_assert(sizeof(SdvSoundEvent) == 4 * sizeof(short) && sizeof(SdvAlterEvent) == 18 * sizeof(short),
               "disc layout of the timeline events");

/* The blend equations of a trail by its blend value: (Cs - Cd) * As + Cd, Cs * As + Cd,
 * Cd - Cs * As and Cd. The original held the values of the blend register. */
static const unsigned char sdvAlterBlend[4] = {ZR_BLEND_NORMAL, ZR_BLEND_ADD, ZR_BLEND_SUBTRACT, ZR_BLEND_KEEP};

/* The names of the script machine's instructions that jni.c defines. */
extern const char x1_SdvOpcodeNameAconstNull[16];
extern const char x1_SdvOpcodeNameIconstM1[16];
extern const char x1_SdvOpcodeNameIconst0[16];
extern const char x1_SdvOpcodeNameIconst1[16];
extern const char x1_SdvOpcodeNameIconst2[16];
extern const char x1_SdvOpcodeNameIconst3[16];
extern const char x1_SdvOpcodeNameIconst4[16];
extern const char x1_SdvOpcodeNameIconst5[16];
extern const char x1_SdvOpcodeNameLconst0[16];
extern const char x1_SdvOpcodeNameLconst1[16];
extern const char x1_SdvOpcodeNameFconst0[16];
extern const char x1_SdvOpcodeNameFconst1[16];
extern const char x1_SdvOpcodeNameFconst2[16];
extern const char x1_SdvOpcodeNameDconst0[16];
extern const char x1_SdvOpcodeNameDconst1[16];
extern const char x1_SdvOpcodeNameIstore0[16];
extern const char x1_SdvOpcodeNameIstore1[16];
extern const char x1_SdvOpcodeNameIstore2[16];
extern const char x1_SdvOpcodeNameIstore3[16];
extern const char x1_SdvOpcodeNameLstore0[16];
extern const char x1_SdvOpcodeNameLstore1[16];
extern const char x1_SdvOpcodeNameLstore2[16];
extern const char x1_SdvOpcodeNameLstore3[16];
extern const char x1_SdvOpcodeNameFstore0[16];
extern const char x1_SdvOpcodeNameFstore1[16];
extern const char x1_SdvOpcodeNameFstore2[16];
extern const char x1_SdvOpcodeNameFstore3[16];
extern const char x1_SdvOpcodeNameDstore0[16];
extern const char x1_SdvOpcodeNameDstore1[16];
extern const char x1_SdvOpcodeNameDstore2[16];
extern const char x1_SdvOpcodeNameDstore3[16];
extern const char x1_SdvOpcodeNameAstore0[16];
extern const char x1_SdvOpcodeNameAstore1[16];
extern const char x1_SdvOpcodeNameAstore2[16];
extern const char x1_SdvOpcodeNameAstore3[16];
extern const char x1_SdvOpcodeNameInt2byte[16];
extern const char x1_SdvOpcodeNameInt2char[16];
extern const char x1_SdvOpcodeNameInt2short[16];
extern const char x1_SdvOpcodeNameIfIcmpeq[16];
extern const char x1_SdvOpcodeNameIfIcmpne[16];
extern const char x1_SdvOpcodeNameIfIcmplt[16];
extern const char x1_SdvOpcodeNameIfIcmpge[16];
extern const char x1_SdvOpcodeNameIfIcmpgt[16];
extern const char x1_SdvOpcodeNameIfIcmple[16];
extern const char x1_SdvOpcodeNameIfAcmpeq[16];
extern const char x1_SdvOpcodeNameIfAcmpne[16];
extern const char x1_SdvOpcodeNameTableswitch[16];
extern const char x1_SdvOpcodeNameLookupswitch[16];
extern const char x1_SdvOpcodeNameGetstatic[16];
extern const char x1_SdvOpcodeNamePutstatic[16];
extern const char x1_SdvOpcodeNameGetfield[16];
extern const char x1_SdvOpcodeNamePutfield[16];
extern const char x1_SdvOpcodeNameInvokevirtual[16];
extern const char x1_SdvOpcodeNameInvokespecial[16];
extern const char x1_SdvOpcodeNameInvokestatic[16];
extern const char x1_SdvOpcodeNameInvokeinterface[16];
extern const char x1_SdvOpcodeNameNewarray[16];
extern const char x1_SdvOpcodeNameAnewarray[16];
extern const char x1_SdvOpcodeNameArraylength[16];
extern const char x1_SdvOpcodeNameCheckcast[16];
extern const char x1_SdvOpcodeNameInstanceof[16];
extern const char x1_SdvOpcodeNameMonitorenter[16];
extern const char x1_SdvOpcodeNameMonitorexit[16];
extern const char x1_SdvOpcodeNameMultianewarray[16];
extern const char x1_SdvOpcodeNameIfnonnull[16];
extern const char x1_SdvOpcodeNameBreakpoint[16];
extern const char x1_SdvOpcodeNameCheckcastFast[16];
extern const char x1_SdvOpcodeNameInstanceofFast[16];


/* The map color and the ambient light saved by sdvSaveAmbient, which the ambient fade dims. */
static Vector4 _sdvMapRgb = {1.0f, 1.0f, 1.0f, 1.0f};

static Vector4 _sdvAmbient = {0.25f, 0.25f, 0.25f, 1.0f};

static short blksiz_2[9] = {1, 3, 7, 15, 31, 63, 127, 255, 511};

static int _sdvAmbFrame = 0;

static int _sdvAmbState = 0;

/* Game state that the original's object of this file held: the party's unit and character
 * records, the item boxes, the battle data file and the enemy think buffer. */
unsigned char x1_orgData[33][0x180];

GamePlayerRecord x1_plChaData[16];

unsigned short x1_itmBox[255];

unsigned short x1_wpnBox[255];

unsigned short x1_bltBox[255];

unsigned short x1_accBox[255];

unsigned short x1_evtBox[255];

unsigned long long x1_moneyBox = 0;

BattleDataStorage x1_batDatBuf;

unsigned char x1_thinkBuf[0x4000];

MEfObjCamParams x1_mefCamParams;

/* 256 bytes of zeros whose use is not known. */
unsigned char x1_mdstr[256];

static int serial_3 = 0;

/* The names of the instructions of the script machine, for its trace. */
const char *x1_instructionCodeName[240] = {x1_sdvOpNameNop,
                                        x1_SdvOpcodeNameAconstNull,
                                        x1_SdvOpcodeNameIconstM1,
                                        x1_SdvOpcodeNameIconst0,
                                        x1_SdvOpcodeNameIconst1,
                                        x1_SdvOpcodeNameIconst2,
                                        x1_SdvOpcodeNameIconst3,
                                        x1_SdvOpcodeNameIconst4,
                                        x1_SdvOpcodeNameIconst5,
                                        x1_SdvOpcodeNameLconst0,
                                        x1_SdvOpcodeNameLconst1,
                                        x1_SdvOpcodeNameFconst0,
                                        x1_SdvOpcodeNameFconst1,
                                        x1_SdvOpcodeNameFconst2,
                                        x1_SdvOpcodeNameDconst0,
                                        x1_SdvOpcodeNameDconst1,
                                        x1_sdvOpNameBipush,
                                        x1_sdvOpNameSipush,
                                        x1_sdvOpNameLdc1,
                                        x1_sdvOpNameLdc2,
                                        x1_sdvOpNameLdc2w,
                                        x1_sdvOpNameIload,
                                        x1_sdvOpNameLload,
                                        x1_sdvOpNameFload,
                                        x1_sdvOpNameDload,
                                        x1_sdvOpNameAload,
                                        x1_sdvOpNameIload0,
                                        x1_sdvOpNameIload1,
                                        x1_sdvOpNameIload2,
                                        x1_sdvOpNameIload3,
                                        x1_sdvOpNameLload0,
                                        x1_sdvOpNameLload1,
                                        x1_sdvOpNameLload2,
                                        x1_sdvOpNameLload3,
                                        x1_sdvOpNameFload0,
                                        x1_sdvOpNameFload1,
                                        x1_sdvOpNameFload2,
                                        x1_sdvOpNameFload3,
                                        x1_sdvOpNameDload0,
                                        x1_sdvOpNameDload1,
                                        x1_sdvOpNameDload2,
                                        x1_sdvOpNameDload3,
                                        x1_sdvOpNameAload0,
                                        x1_sdvOpNameAload1,
                                        x1_sdvOpNameAload2,
                                        x1_sdvOpNameAload3,
                                        x1_sdvOpNameIaload,
                                        x1_sdvOpNameLaload,
                                        x1_sdvOpNameFaload,
                                        x1_sdvOpNameDaload,
                                        x1_sdvOpNameAaload,
                                        x1_sdvOpNameBaload,
                                        x1_sdvOpNameCaload,
                                        x1_sdvOpNameSaload,
                                        x1_sdvOpNameIstore,
                                        x1_sdvOpNameLstore,
                                        x1_sdvOpNameFstore,
                                        x1_sdvOpNameDstore,
                                        x1_sdvOpNameAstore,
                                        x1_SdvOpcodeNameIstore0,
                                        x1_SdvOpcodeNameIstore1,
                                        x1_SdvOpcodeNameIstore2,
                                        x1_SdvOpcodeNameIstore3,
                                        x1_SdvOpcodeNameLstore0,
                                        x1_SdvOpcodeNameLstore1,
                                        x1_SdvOpcodeNameLstore2,
                                        x1_SdvOpcodeNameLstore3,
                                        x1_SdvOpcodeNameFstore0,
                                        x1_SdvOpcodeNameFstore1,
                                        x1_SdvOpcodeNameFstore2,
                                        x1_SdvOpcodeNameFstore3,
                                        x1_SdvOpcodeNameDstore0,
                                        x1_SdvOpcodeNameDstore1,
                                        x1_SdvOpcodeNameDstore2,
                                        x1_SdvOpcodeNameDstore3,
                                        x1_SdvOpcodeNameAstore0,
                                        x1_SdvOpcodeNameAstore1,
                                        x1_SdvOpcodeNameAstore2,
                                        x1_SdvOpcodeNameAstore3,
                                        x1_sdvOpNameIastore,
                                        x1_sdvOpNameLastore,
                                        x1_sdvOpNameFastore,
                                        x1_sdvOpNameDastore,
                                        x1_sdvOpNameAastore,
                                        x1_sdvOpNameBastore,
                                        x1_sdvOpNameCastore,
                                        x1_sdvOpNameSastore,
                                        x1_sdvOpNamePop,
                                        x1_sdvOpNamePop2,
                                        x1_sdvOpNameDup,
                                        x1_sdvOpNameDupX1,
                                        x1_sdvOpNameDupX2,
                                        x1_sdvOpNameDup2,
                                        x1_sdvOpNameDup2X1,
                                        x1_sdvOpNameDup2X2,
                                        x1_sdvOpNameSwap,
                                        x1_sdvOpNameIadd,
                                        x1_sdvOpNameLadd,
                                        x1_sdvOpNameFadd,
                                        x1_sdvOpNameDadd,
                                        x1_sdvOpNameIsub,
                                        x1_sdvOpNameLsub,
                                        x1_sdvOpNameFsub,
                                        x1_sdvOpNameDsub,
                                        x1_sdvOpNameImul,
                                        x1_sdvOpNameLmul,
                                        x1_sdvOpNameFmul,
                                        x1_sdvOpNameDmul,
                                        x1_sdvOpNameIdiv,
                                        x1_sdvOpNameLdiv,
                                        x1_sdvOpNameFdiv,
                                        x1_sdvOpNameDdiv,
                                        x1_sdvOpNameIrem,
                                        x1_sdvOpNameLrem,
                                        x1_sdvOpNameFrem,
                                        x1_sdvOpNameDrem,
                                        x1_sdvOpNameIneg,
                                        x1_sdvOpNameLneg,
                                        x1_sdvOpNameFneg,
                                        x1_sdvOpNameDneg,
                                        x1_sdvOpNameIshl,
                                        x1_sdvOpNameLshl,
                                        x1_sdvOpNameIshr,
                                        x1_sdvOpNameLshr,
                                        x1_sdvOpNameIushr,
                                        x1_sdvOpNameLushr,
                                        x1_sdvOpNameIand,
                                        x1_sdvOpNameLand,
                                        x1_sdvOpNameIor,
                                        x1_sdvOpNameLor,
                                        x1_sdvOpNameIxor,
                                        x1_sdvOpNameLxor,
                                        x1_sdvOpNameIinc,
                                        x1_sdvOpNameI2l,
                                        x1_sdvOpNameI2f,
                                        x1_sdvOpNameI2d,
                                        x1_sdvOpNameL2i,
                                        x1_sdvOpNameL2f,
                                        x1_sdvOpNameL2d,
                                        x1_sdvOpNameF2i,
                                        x1_sdvOpNameF2l,
                                        x1_sdvOpNameF2d,
                                        x1_sdvOpNameD2i,
                                        x1_sdvOpNameD2l,
                                        x1_sdvOpNameD2f,
                                        x1_SdvOpcodeNameInt2byte,
                                        x1_SdvOpcodeNameInt2char,
                                        x1_SdvOpcodeNameInt2short,
                                        x1_sdvOpNameLcmp,
                                        x1_sdvOpNameFcmpl,
                                        x1_sdvOpNameFcmpg,
                                        x1_sdvOpNameDcmpl,
                                        x1_sdvOpNameDcmpg,
                                        x1_sdvOpNameIfeq,
                                        x1_sdvOpNameIfne,
                                        x1_sdvOpNameIflt,
                                        x1_sdvOpNameIfge,
                                        x1_sdvOpNameIfgt,
                                        x1_sdvOpNameIfle,
                                        x1_SdvOpcodeNameIfIcmpeq,
                                        x1_SdvOpcodeNameIfIcmpne,
                                        x1_SdvOpcodeNameIfIcmplt,
                                        x1_SdvOpcodeNameIfIcmpge,
                                        x1_SdvOpcodeNameIfIcmpgt,
                                        x1_SdvOpcodeNameIfIcmple,
                                        x1_SdvOpcodeNameIfAcmpeq,
                                        x1_SdvOpcodeNameIfAcmpne,
                                        x1_sdvOpNameGoto,
                                        x1_sdvOpNameJsr,
                                        x1_sdvOpNameRet,
                                        x1_SdvOpcodeNameTableswitch,
                                        x1_SdvOpcodeNameLookupswitch,
                                        x1_sdvOpNameIreturn,
                                        x1_sdvOpNameLreturn,
                                        x1_sdvOpNameFreturn,
                                        x1_sdvOpNameDreturn,
                                        x1_sdvOpNameAreturn,
                                        x1_sdvOpNameReturn,
                                        x1_SdvOpcodeNameGetstatic,
                                        x1_SdvOpcodeNamePutstatic,
                                        x1_SdvOpcodeNameGetfield,
                                        x1_SdvOpcodeNamePutfield,
                                        x1_SdvOpcodeNameInvokevirtual,
                                        x1_SdvOpcodeNameInvokespecial,
                                        x1_SdvOpcodeNameInvokestatic,
                                        x1_SdvOpcodeNameInvokeinterface,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameNew,
                                        x1_SdvOpcodeNameNewarray,
                                        x1_SdvOpcodeNameAnewarray,
                                        x1_SdvOpcodeNameArraylength,
                                        x1_sdvOpNameAthrow,
                                        x1_SdvOpcodeNameCheckcast,
                                        x1_SdvOpcodeNameInstanceof,
                                        x1_SdvOpcodeNameMonitorenter,
                                        x1_SdvOpcodeNameMonitorexit,
                                        x1_sdvOpNameWide,
                                        x1_SdvOpcodeNameMultianewarray,
                                        x1_sdvOpNameIfnull,
                                        x1_SdvOpcodeNameIfnonnull,
                                        x1_sdvOpNameGotoW,
                                        x1_sdvOpNameJsrW,
                                        x1_SdvOpcodeNameBreakpoint,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_sdvOpNameUnknown,
                                        x1_SdvOpcodeNameCheckcastFast,
                                        x1_SdvOpcodeNameInstanceofFast};

static short _sdvSpecialBuf[8];

static SdvAlter _sdvAlter[SDV_ALTER_COUNT];
/* The logic frame of the alters, counted by sdvExecAlters, and the one in which each trail took
 * its newest sample (0 for none): the pictures between logic frames draw that sample's place
 * part of the way from the one before. */
static unsigned int sdvAlterFrame;
static unsigned int sdvAlterSampled[SDV_ALTER_COUNT];
/* The sample count of each trail before its last logic step. When the count did not change, the
 * step took the oldest sample out of the drawn trail, which is still in its slot of the ring. */
static int sdvAlterPrevCount[SDV_ALTER_COUNT];

static int charID_0;

static int eftCate_1;

/* The context of the scheduler being stepped (sef.c). */
static const SefBattleData *sdvBattle(void) {
    return (const SefBattleData *)x1_sefGetBattleData();
}

/* Whether the battle code reports the hits of the current request: the timelines then wait
 * for a hit at a key of 4096. The original read the low byte of the request's special word. */
static int sdvWaitsForHit(void) {
    return (unsigned char)sdvBattle()->request.special != 0;
}

static int _sdvAmbStepped;
static int _sdvAmbShown;

void x1_sdvInitAmbient(void) {
    _sdvAmbFrame = 0;
    _sdvAmbState = 0;
    _sdvAmbStepped = 0;
    _sdvAmbShown = 0;
}

/* Saves the current ambient and map colors, then resets the ambient fade. */
void x1_sdvSaveAmbient(void) {
    StudioLight *light = x1_xglStudioGetLight2();
    Vector4 *map_rgb = (Vector4 *)X1_OVERLAY_CALL(1, x1_mapMulGet)();

    /* The ambient intensity is the first vector of the light set. */
    QuadwordCopy(&_sdvAmbient, light);
    QuadwordCopy(&_sdvMapRgb, map_rgb);
    _sdvAmbFrame = 0;
    _sdvAmbState = 0;
    _sdvAmbStepped = 0;
    _sdvAmbShown = 0;
}

/*
 * Sets the ambient state. Without force, the state changes only for effect
 * category 0xE or effect 0xB25, and not for effect numbers 0x8FC to 0x9B1.
 */
static void sdvSetAmbStateSub(int state, int effect_no, int force) {
    if (force != 0) {
        _sdvAmbState = state;
        return;
    }

    x1_srsAnalyzeEftNo(effect_no, &charID_0, &eftCate_1);
    if (eftCate_1 == 0xE || effect_no == 0xB25) {
        if ((unsigned int)(effect_no - 0x8FC) >= 0xB6) {
            _sdvAmbState = state;
        }
    }
}

void x1_sdvSetAmbState(int state, int effect_no) {
    sdvSetAmbStateSub(state, effect_no, 0);
}

void x1_sdvSetAmbState2(int state, int effect_no) {
    sdvSetAmbStateSub(state, effect_no, 1);
}

void x1_sdvSetAmbient(const Vector4 *map_rgb, const Vector4 *ambient) {
    XglLightVector intensity;

    intensity.value = *ambient;
    x1_xglLightIntensityAmbient(x1_xglStudioGetLight2(), &intensity.quadword);
    X1_OVERLAY_CALL(1, x1_mapMulSet)((const union MapMultiplier *)map_rgb);
}

void x1_sdvRestoreAmbient(void) {
    x1_sdvSetAmbient(&_sdvMapRgb, &_sdvAmbient);
}

/* The frame of the ambient fade before the logic frame's step (_sdvAmbStepped: that step
 * dimmed, _sdvAmbShown: a picture shows a value between the two). */
static int _sdvAmbBefore;

/* Dims the map color and the ambient light to the given frame (0 to 20) of the fade. */
static void sdvAmbientApply(float frame) {
    Vector4 map_rgb;
    Vector4 ambient;
    float parameter;
    float half = 0.5f;
    float divisor = 20.0f;

    parameter = zgs_console_div(frame, divisor);
    /* Halve the RGB of both saved colors; the interpolation below moves toward these. */
    map_rgb = zgs_vec_scale_xyz(_sdvMapRgb, half);
    ambient = zgs_vec_scale_xyz(_sdvAmbient, half);
    x1_MMathVectorInterpolation(&map_rgb, &_sdvMapRgb, &map_rgb, parameter);
    x1_MMathVectorInterpolation(&ambient, &_sdvAmbient, &ambient, parameter);
    x1_sdvSetAmbient(&map_rgb, &ambient);
}

/*
 * Advances the ambient fade by one frame and applies the resulting colors.
 * State 1 counts the frame up to 20; state 2 counts it down to 0.
 */
void x1_sdvExecAmbient(void) {
    int state = _sdvAmbState;

    _sdvAmbStepped = 0;
    _sdvAmbShown = 0;
    if (state == 0) {
        return;
    }
    _sdvAmbBefore = _sdvAmbFrame;

    if (state == 1) {
        if (_sdvAmbFrame >= 20) {
            _sdvAmbState = 0;
            _sdvAmbFrame = 20;
            state = 0;
        } else {
            _sdvAmbFrame++;
        }
    } else if (state == 2) {
        if (_sdvAmbFrame <= 0) {
            _sdvAmbFrame = 0;
            state = 0;
            _sdvAmbState = 0;
        } else {
            _sdvAmbFrame--;
        }
    }

    if (state != 0) {
        _sdvAmbStepped = 1;
        sdvAmbientApply((float)_sdvAmbFrame);
    }
}

/* Shows the ambient fade at the part of the logic frame that a picture reaches, between the
 * frame before the step and the frame after it. The end of the logic frame is what the logic
 * applied. */
static void sdvShowAmbient(float reached) {
    if (!_sdvAmbStepped) {
        return;
    }
    if (reached >= 1.0f) {
        if (_sdvAmbShown) {
            sdvAmbientApply((float)_sdvAmbFrame);
            _sdvAmbShown = 0;
        }
        return;
    }
    sdvAmbientApply((float)_sdvAmbBefore + (float)(_sdvAmbFrame - _sdvAmbBefore) * reached);
    _sdvAmbShown = 1;
}

/* Gives the ambient fade the value of the logic frame back, before the next logic frame. */
static void sdvShowAmbientFinish(void) {
    if (_sdvAmbStepped && _sdvAmbShown) {
        sdvAmbientApply((float)_sdvAmbFrame);
    }
    _sdvAmbShown = 0;
}

/*
 * Advances a timeline by one frame. Returns the event that fires this frame,
 * 1024 at the end marker, or -1.
 */
int x1_sdvExecSeqTbl(SefTimeline *sequence) {
    int result = -1;
    const short *events = (const short *)sequence->events;
    short opcode = events[sequence->position * sequence->stride];

    if (opcode == 1024) {
        return 1024;
    }
    if (opcode == 4096) {
        if (!sdvWaitsForHit()) {
            sequence->position++;
        } else {
            int *position = &sequence->position;
            if (x1__hitFlag != 0 || x1__hitSignal != 0) {
                result = *position;
                *position = result + 1;
            }
        }
    } else if (sequence->elapsed >= opcode) {
        int *position = &sequence->position;
        result = *position;
        *position = result + 1;
    }

    sequence->elapsed++;
    if (sequence->elapsed >= 1024) {
        sequence->elapsed = 1023;
    }
    return result;
}

/*
 * Advances a key cursor by one frame. Returns the key that fires this frame,
 * 1024 at the end marker, or -1. Same logic as sdvExecSeqTbl.
 */
int x1_sdvProgressKey(const short *keys, SdvKeyCursor *x1_cursor, int stride) {
    int result = -1;
    short opcode = keys[x1_cursor->position * stride];

    if (opcode == 1024) {
        return 1024;
    }
    if (opcode == 4096) {
        if (!sdvWaitsForHit()) {
            x1_cursor->position++;
        } else if (x1__hitFlag != 0 || x1__hitSignal != 0) {
            result = x1_cursor->position;
            x1_cursor->position++;
        }
    } else if (x1_cursor->elapsed >= opcode) {
        result = x1_cursor->position;
        x1_cursor->position++;
    }

    x1_cursor->elapsed++;
    if (x1_cursor->elapsed >= 1024) {
        x1_cursor->elapsed = 1023;
    }
    return result;
}

void x1_sdvPlaySound(int sound_id, int unused, int flags) {
    (void)unused;
    (void)flags;
    x1_xglSoundEffectNormalID(sound_id, 0);
}

/*
 * Advances the sound timeline and plays the sound of the event that fires. The event
 * is remembered as the last sound when its latch is positive.
 */
void x1_sdvScheduleSound(SefTimeline *sequence) {
    const SdvSoundEvent *event;
    int event_index;
    int sound_id;
    short latch;

    if (sequence == 0) {
        return;
    }
    if (sequence->events == 0) {
        return;
    }
    event_index = x1_sdvExecSeqTbl(sequence);
    if ((unsigned int)event_index >= 1024) {
        return;
    }

    event = (const SdvSoundEvent *)(sequence->events + event_index * sequence->stride);
    sound_id = (int)((unsigned int)event->sound_low | (unsigned int)event->sound_high << 16);
    latch = event->latch;
    if (sound_id > 0) {
        x1_sdvPlaySound(sound_id, 0, 0);
        if (latch > 0) {
            sequence->lastSound = sound_id;
        }
    }
}

/*
 * Picks a camera script from cameraTable: the fifth candidate in an entry-boss battle,
 * otherwise a weighted roll over the first four. Fills the scheduler's camera work and
 * returns whether a candidate was chosen. Places in cameraTable are word offsets into table.
 */
int x1_sdvSelectCamera(SefCameraWork *work, short *table, const unsigned short *cameraTable) {
    SdvCameraWork *choice = (SdvCameraWork *)work->bytes;
    int weights[8];
    const unsigned short *candidates[8];
    const unsigned short *chosen = 0;
    int roll = rand() % 100;
    int i;
    int weight_sum;

    if (cameraTable == 0 || table == 0) {
        return 0;
    }
    for (i = 0; i < 5; i++) {
        candidates[i] = x1_scGetImmPtrImmIdx2(table, cameraTable, i * 2);
        weights[i] = x1_scGetImmNumIdx((short *)cameraTable, i * 2 + 1);
    }

    if (x1_sefIsEntryBoss() != 0 && candidates[4] != 0) {
        chosen = candidates[4];
    } else {
        weight_sum = 0;
        for (i = 0; i < 4; i++) {
            weight_sum += weights[i];
            if (roll < weight_sum && candidates[i] != 0) {
                chosen = candidates[i];
                break;
            }
        }
    }

    if (chosen != 0) {
        for (i = 0; i < SDV_CAMERA_PHASES; i++) {
            choice->phases[i].keys = x1_scGetImmPtrImmIdx2(table, chosen, i);
        }
    }
    choice->table = table;
    choice->selected = chosen;
    choice->animation = 0;
    return chosen != 0;
}

/*
 * Fills a camera point from a selection code. Mode 0 takes a position scaled by 0.01 from
 * position (point code 5 adds the position of that point); mode 1 an actor of the request
 * and its part; modes 2 and 3 the caster and the target with part 15.
 */
static void sdvSetCameraParam(SdvCameraPoint *camera, int selection, const short *position) {
    Vector4 origin;
    int part = -1;
    int source = 0;
    int kind;
    const SefEffectRequest *request = &sdvBattle()->request;

    if (selection == 256 || selection == 512) {
        kind = 1;
        part = 0;
        if (selection == 256)
            source = 1;
    } else if ((unsigned int)(selection - 257) < 16) {
        kind = 1;
        part = selection - 256;
        source = 1;
    } else if (selection == 529) {
        kind = 1;
        part = x1_sefGetDmgNull() - 512;
    } else if ((unsigned int)(selection - 513) < 16) {
        kind = 1;
        part = selection - 512;
    } else {
        kind = 2;
        if (selection != 32)
            kind = selection == 33 ? 3 : 0;
    }
    memset(camera, 0, sizeof(*camera));
    camera->mode = kind;
    switch (kind) {
    case 0: {
        float x = position[0] * 0.01f;
        float y = position[1] * 0.01f;
        float z = position[2] * 0.01f;
        camera->fixedCoord.z = z;
        camera->fixedCoord.x = x;
        camera->fixedCoord.y = y;
        if (selection == 5) {
            x1_sefGetPosition(&origin, 0, 5);
            camera->fixedCoord = zgs_vec_add_xyz(camera->fixedCoord, origin);
        }
        return;
    }
    case 1:
        camera->actor = source ? request->source : request->target;
        camera->unitId = source ? request->character_id : (short)request->character_id_copy;
        camera->partSelector = part;
        return;
    case 2:
    case 3:
        camera->actorA = request->source;
        camera->atkUnitId = request->character_id;
        camera->partSelectorA = 15;
        camera->actorB = request->target;
        camera->defUnitId = (short)request->character_id_copy;
        camera->partSelectorB = 15;
        break;
    }
}

/*
 * Clears a camera offset, then fills it from vec: mode 1 stores a position
 * scaled by 0.01, mode 2 stores polar values.
 */
static void sdvSetCameraOffset(SdvCameraOffset *offset, int kind, const short *vec) {
    memset(offset, 0, sizeof(*offset));
    offset->mode = kind;

    if (kind == 1) {
        offset->offset.x = (float)vec[0] * 0.01f;
        offset->offset.y = (float)vec[1] * 0.01f;
        offset->offset.z = (float)vec[2] * 0.01f;
    } else if (kind == 2) {
        offset->distance = (float)vec[0];
        offset->pitch = (float)vec[1];
        offset->yaw = (float)vec[2];
    }
}

/*
 * Advances a camera track by one key step and sends the parameters of camera point kind to
 * the battle camera: the point of the current key at once, then a move toward the point of
 * the next key. Kind 0x41 shakes the camera instead. Returns the key from sdvProgressKey.
 */
int x1_sdvProgressPrm(int kind, SdvCameraPhase *phase, int size) {
    const short *keys = phase->keys;
    const short *current;
    const short *next;
    SdvCameraPoint params;
    SdvCameraMove transition;
    int frame;
    int time_delta;
    int now_effect_no;
    int has_camera_params;
    int in_reset_window;

    frame = x1_sdvProgressKey(keys, &phase->cursor, size);
    if ((unsigned int)frame < 0x400U) {
        current = keys + frame * size;
        next = current + size;
        time_delta = next[0] - current[0];
        now_effect_no = x1__nowEftNo;
        in_reset_window = (unsigned int)now_effect_no - 2000U < 100U;
        if (now_effect_no == 0x9A1 || now_effect_no == 0x99D) {
            in_reset_window = 1;
        }

        if (kind == 0x41) {
            if (current[1] >= 0) {
                X1_OVERLAY_CALL(1, x1_MCamShake)(current[1], current[2], current[3], current[4], current[5]);
            }
            return frame;
        }

        /* The point of the current key. */
        if (time_delta <= 0 || frame == 0 || current[0] == 0x1000 || next[0] == 0x400) {
            has_camera_params = 0;
            if (X1_OVERLAY_CALL(1, x1_MCamIsMoving)(kind) != 0) {
                X1_OVERLAY_CALL(1, x1_MCamStopMove)(kind);
            }
            memset(&params, 0, sizeof(params));
            if ((unsigned int)kind < 2U) {
                /* The camera's position or target goes to the key's point at once: a cut. */
                x1_frame_camera_cut();
                has_camera_params = 1;
                sdvSetCameraParam(&params, current[7], current + 4);
                sdvSetCameraOffset(&params.coordOffset, current[11], current + 8);
                params.ratio = 0.5f;
            } else if (kind == 3) {
                params.perspectiveAngle = (float)current[2];
                params.bank = (float)current[3] * 0.017453292f;
                X1_OVERLAY_CALL(1, x1_MCamSet)(2, &params);
            }
            X1_OVERLAY_CALL(1, x1_MCamSet)(kind, &params);
            if (in_reset_window && has_camera_params) {
                memset(&params, 0, sizeof(params));
                X1_OVERLAY_CALL(1, x1_MCamGetCurrentCoord)(&params.fixedCoord, kind);
                params.mode = 0;
                params.coordOffset.mode = 0;
                X1_OVERLAY_CALL(1, x1_MCamSet)(kind, &params);
            }
        }

        /* The move from this key toward the next one. */
        if (time_delta > 0 && next[0] < 0x400) {
            memset(&transition, 0, sizeof(transition));
            transition.path = (signed char)((unsigned short)current[1] >> 8);
            transition.mode = (unsigned short)current[1] & 0xFFU;
            transition.duration = time_delta;
            if ((unsigned int)kind < 2U) {
                sdvSetCameraParam(&transition.target, next[7], next + 4);
                sdvSetCameraOffset(&transition.target.coordOffset, next[11], next + 8);
                transition.target.ratio = 0.5f;
                transition.fixOnArrival = 1;
            } else if (kind == 3) {
                if (next[3] != current[3]) {
                    transition.target.bank = (float)next[3] * 0.017453292f;
                    X1_OVERLAY_CALL(1, x1_MCamMove)(2, &transition);
                }
                if (next[2] == current[2]) {
                    return frame;
                }
                transition.target.perspectiveAngle = (float)next[2];
            }
            X1_OVERLAY_CALL(1, x1_MCamMove)(kind, &transition);
            if (next[size] == 0x400) {
                phase->cursor.position++;
            }
        }
    }

    return frame;
}

/*
 * Advances the position, angle, scale and shake tracks of the camera timeline during battle.
 * Without a scale track the default bank and a perspective angle of 40 degrees are set.
 */
void x1_sdvScheduleCamera(SefCameraWork *work) {
    SdvCameraWork *camera = work != 0 ? (SdvCameraWork *)work->bytes : 0;
    SdvCameraPoint params;

    if (x1__sefBattleMode != 0 && camera != 0 && camera->selected != 0) {
        if (camera->phases[SDV_CAMERA_POSITION].keys != 0) {
            x1_sdvProgressPrm(0, &camera->phases[SDV_CAMERA_POSITION], 0xC);
        }
        if (camera->phases[SDV_CAMERA_ANGLE].keys != 0) {
            x1_sdvProgressPrm(1, &camera->phases[SDV_CAMERA_ANGLE], 0xC);
        }
        if (camera->phases[SDV_CAMERA_SCALE].keys != 0) {
            x1_sdvProgressPrm(3, &camera->phases[SDV_CAMERA_SCALE], 4);
        } else {
            memset(&params, 0, sizeof(params));
            X1_OVERLAY_CALL(1, x1_MCamSet)(2, &params);
            params.perspectiveAngle = 40.0f;
            X1_OVERLAY_CALL(1, x1_MCamSet)(3, &params);
        }
        if (camera->phases[SDV_CAMERA_SHAKE].keys != 0) {
            x1_sdvProgressPrm(0x41, &camera->phases[SDV_CAMERA_SHAKE], 6);
        }
    }
}

/*
 * Projects a special effect's offset to screen pixels and returns 1 on success.
 * Part 3 is taken as a position on the screen with its origin in the middle; other parts go
 * through the camera and return 0 when clipped.
 */
static int sdvTransOffset(SdvScreenPoint *screen, const SdvScreenPoint *offset, SdvSpecialSlot *slot,
                          const SdvSpecialKey *key) {
    Vector4 position;
    Vector4 local_offset;
    Matrix4 local_matrix;
    Matrix4 view_matrix;
    SchedulerState *scheduler;
    StudioCamera *camera;
    SdvScreenQuad projected;
    int part = slot->table->part;

    if (part == 3) {
        *screen = *offset;
        screen->x += 256;
        screen->y += 224;
        screen->z = key->depth_step << 16;
        return 1;
    }

    scheduler = x1_sefGetNowScheduler();
    local_offset = zgs_vec_make(zgs_vec_from_fixed(offset->x, 0), zgs_vec_from_fixed(offset->y, 0),
                               zgs_vec_from_fixed(offset->z, 0), zgs_vec_from_fixed(offset->w, 0));
    local_offset.w = 1.0f;
    local_offset.z *= 0.01f;
    x1_sefGetPosition(&position, &local_offset, part);
    if (scheduler->flags & 2) {
        x1_MMathMulMatrix(&local_matrix, &slot->matrix, &scheduler->localMatrix);
        x1_MMathApplyMatrix(&position, &local_matrix, &position);
    }
    /* A translation to the position: the rows of the unit matrix from the origin vector. */
    zgs_vec_identity(local_matrix);
    zgs_vec_set_row(local_matrix, 3, zgs_vec_with_w(position, 1.0f));
    camera = x1_xglStudioGetActiveCamera();
    x1_MMathMulMatrix(&view_matrix, &camera->viewMatrix, &local_matrix);
    position = zgs_vec_origin();
    if (x1_MMathRotTransPersClip(&projected.vector, camera, &view_matrix, &position) != 0)
        return 0;
    *screen = projected.point;
    {
        int frameWidth = x1_frame_picture_width();
        int projectedX = screen->x >> 4;

        /* PORT: DefocusMainType07 draws in 512-wide space stretched via ZR_ANCHOR_FILL; remap wide
         * projected X back into [0 .. 512] so off-center radial zoom aligns with the 3D scene. */
        if (frameWidth > ZR_GAME_WIDTH) {
            screen->x = ((projectedX - (2048 - frameWidth / 2)) * ZR_GAME_WIDTH) / frameWidth;
        } else {
            screen->x = projectedX - 1792;
        }
    }
    screen->y = (screen->y >> 4) - 1824;
    if (key->depth_step != 0) {
        screen->z += key->depth_step;
        if (screen->z > 0xF000)
            screen->z = 0xF000;
    }
    return 1;
}

/*
 * What the pictures between two logic frames show of the screen filters and colour fills of the
 * special effects. A logic frame sets each layer's parameters once. The layers that stay the
 * same kind from one logic frame to the next show their continuous parameters (the colour, the
 * place, the size, the intensity, the depth) part of the way from the logic frame before to this
 * one. A layer that starts, ends or changes kind shows the logic's values.
 */
typedef struct SdvSpecialShow {
    int valid;
    int type;
    int before[GAME_DEFOCUS_LAYER_PARAMETERS];
    int after[GAME_DEFOCUS_LAYER_PARAMETERS];
    int shown[GAME_DEFOCUS_LAYER_PARAMETERS];
} SdvSpecialShow;

static SdvSpecialShow sdvSpecialShow[8];
/* 0: nothing to show, 1: the layers before the logic frame are kept, 2: a picture has shown. */
static int sdvSpecialShowState;

/* The parameters of a layer type that move between two logic frames, one bit each, and the
 * parameter that holds a packed colour, or -1. */
static unsigned int sdvSpecialShowMask(int type, int *color) {
    *color = -1;
    switch (type) {
    case 7:
    case 6:
    case 5:
    case 3:
        *color = 1;
        return type == 7 ? 0x7Fu : 0x3Fu;
    case 1:
        *color = 3;
        return 0xFEu;
    default:
        return 0;
    }
}

/* The layers go back to the values of the logic frame that a picture moved. */
static void sdvSpecialShowFinish(void) {
    int i;
    int p;

    if (sdvSpecialShowState == 2) {
        for (i = 0; i < 8; i++) {
            SdvSpecialShow *show = &sdvSpecialShow[i];
            DefocusLayer *layer = &x1_GameDefocusParam[i];

            if (!show->valid || layer->type != show->type) {
                continue;
            }
            for (p = 0; p < GAME_DEFOCUS_LAYER_PARAMETERS; p++) {
                if (layer->parameters[p] == show->shown[p]) {
                    layer->parameters[p] = show->after[p];
                }
            }
        }
    }
    sdvSpecialShowState = 0;
}

/* Keeps the layers that the logic frame before set, before this one clears them. */
static void sdvSpecialShowBegin(void) {
    int i;

    sdvSpecialShowFinish();
    for (i = 0; i < 8; i++) {
        SdvSpecialShow *show = &sdvSpecialShow[i];
        DefocusLayer *layer = &x1_GameDefocusParam[i];
        int color;

        show->valid = 0;
        if (_sdvSpecialBuf[i] != 0 && layer->type > 0 && sdvSpecialShowMask(layer->type, &color) != 0) {
            show->valid = 1;
            show->type = layer->type;
            memcpy(show->before, layer->parameters, sizeof(show->before));
        }
    }
    sdvSpecialShowState = 1;
}

/* One packed colour moved part of the way, a byte at a time. */
static int sdvSpecialShowColor(int before, int after, float reached) {
    unsigned int result = 0;
    int shift;

    for (shift = 0; shift < 32; shift += 8) {
        int a = (int)(((unsigned int)before >> shift) & 0xFF);
        int b = (int)(((unsigned int)after >> shift) & 0xFF);

        result |= (unsigned int)(a + (int)((float)(b - a) * reached)) << shift;
    }
    return (int)result;
}

/* Shows the layers of the special effects at the part of the logic frame that a picture reaches. */
static void sdvShowSpecial(float reached) {
    int i;
    int p;
    int first = 0;

    if (sdvSpecialShowState == 0) {
        return;
    }
    if (sdvSpecialShowState == 1) {
        for (i = 0; i < 8; i++) {
            SdvSpecialShow *show = &sdvSpecialShow[i];
            DefocusLayer *layer = &x1_GameDefocusParam[i];

            if (show->valid && _sdvSpecialBuf[i] != 0 && layer->type == show->type) {
                memcpy(show->after, layer->parameters, sizeof(show->after));
                memcpy(show->shown, layer->parameters, sizeof(show->shown));
            } else {
                show->valid = 0;
            }
        }
        sdvSpecialShowState = 2;
        first = 1;
    }
    if (reached >= 1.0f) {
        sdvSpecialShowFinish();
        return;
    }
    for (i = 0; i < 8; i++) {
        SdvSpecialShow *show = &sdvSpecialShow[i];
        DefocusLayer *layer = &x1_GameDefocusParam[i];
        int color;
        unsigned int mask;

        if (!show->valid || layer->type != show->type) {
            continue;
        }
        mask = sdvSpecialShowMask(show->type, &color);
        for (p = 0; p < GAME_DEFOCUS_LAYER_PARAMETERS; p++) {
            int value;

            if (!(mask & (1u << p)) || show->before[p] == show->after[p]) {
                continue;
            }
            /* A value that something else wrote since the last picture is left as written. */
            if (!first && layer->parameters[p] != show->shown[p]) {
                continue;
            }
            if (p == color) {
                value = sdvSpecialShowColor(show->before[p], show->after[p], reached);
            } else {
                value = show->before[p] + (int)((float)(show->after[p] - show->before[p]) * reached);
            }
            layer->parameters[p] = value;
            show->shown[p] = value;
        }
    }
}

void x1_sdvInitSpecialWork(void) {
    memset(_sdvSpecialBuf, 0, sizeof(_sdvSpecialBuf));
    memset(sdvSpecialShow, 0, sizeof(sdvSpecialShow));
    sdvSpecialShowState = 0;
}

/* Resets each active special work slot through GameDefocusSet. */
void x1_sdvClearSpecialWork(void) {
    int i;

    sdvSpecialShowBegin();
    for (i = 0; i < 8; i++) {
        if (_sdvSpecialBuf[i] != 0) {
            x1_GameDefocusSet(i, 0, 0);
            _sdvSpecialBuf[i] = 0;
        }
    }
}

/* Shows the ambient dimming and the screen filters of the special effects at the part of the
 * logic frame that a picture reaches (sef.c places the particles with them). */
void x1_sdvShow(float reached);
void x1_sdvShow(float reached) {
    sdvShowAmbient(reached);
    sdvShowSpecial(reached);
}

/* Gives both the values of the logic frame back, before a logic frame runs. */
void x1_sdvShowFinish(void);
void x1_sdvShowFinish(void) {
    sdvShowAmbientFinish();
    sdvSpecialShowFinish();
}

/*
 * Claims a free special work slot and returns its index, or -1 when none is free.
 * Kind 0 uses only slot 0; other kinds use slots 1 to 7.
 */
static int sdvAllocSpecialWork(int kind) {
    int slot;

    if (kind == 0) {
        if (_sdvSpecialBuf[0] == 0) {
            _sdvSpecialBuf[0] = 1;
            return 0;
        }
        return -1;
    }

    for (slot = 1; slot < 8; slot++) {
        if (_sdvSpecialBuf[slot] == 0) {
            _sdvSpecialBuf[slot] = 1;
            return slot;
        }
    }
    return -1;
}

static SdvSpecialSlot *sdvSpecialSlots(SefSpecialWork *work) {
    return (SdvSpecialSlot *)work->bytes;
}

/*
 * Advances a special timeline. When it fires, the next free slot takes the event's key
 * table. Then every active slot steps its key track and blends between keys.
 */
void x1_sdvExecSpecial(SefTimeline *special, SefSpecialWork *work) {
    int index;
    int n;
    SchedulerState *scheduler;
    SdvSpecialSlot *slot;
    SdvSpecialSlot *slots;

    if (special == 0 || work == 0) {
        return;
    }
    if (special->events == 0) {
        return;
    }
    slots = sdvSpecialSlots(work);
    index = x1_sdvExecSeqTbl(special);
    /* Start a free slot from the event that fired. */
    if ((unsigned int)index < 1024) {
        scheduler = x1_sefGetNowScheduler();
        for (n = 0; n < SDV_SPECIAL_SLOTS; n++) {
            slot = &slots[n];
            if (slot->table == 0) {
                slot->table = x1_scGetImmPtrImmIdx2(special->table, special->events + index * special->stride, 1);
                slot->frame = 0;
                slot->index = 0;
                memcpy(slot->matrix, scheduler->worldMatrix, sizeof(Matrix4));
                break;
            }
        }
    }

    /* Step each active slot's key track and blend between its two current keys. */
    for (n = 0; n < special->position && n < SDV_SPECIAL_SLOTS; n++) {
        const SdvSpecialKey *keys;
        const SdvSpecialKey *key0;
        const SdvSpecialKey *key1;
        int blend;

        slot = &slots[n];
        if (slot->table == 0) {
            continue;
        }
        keys = slot->table->keys;
        key0 = &keys[slot->index];
        key1 = key0 + 1;
        if (key0->time != 1024) {
            if (key0->time < slot->frame && key1->time > 1024) {
                slot->table = 0;
            } else if (key1->time >= 1024) {
                slot->key = *key0;
            } else if (key0->time != key1->time) {
                blend = ((slot->frame - key0->time) << 8) / (key1->time - key0->time);
                SDV_BLEND(slot->key.depth_step, depth_step);
                SDV_BLEND(slot->key.color[0], color[0]);
                SDV_BLEND(slot->key.color[1], color[1]);
                SDV_BLEND(slot->key.color[2], color[2]);
                SDV_BLEND(slot->key.color[3], color[3]);
                SDV_BLEND(slot->key.x, x);
                SDV_BLEND(slot->key.y, y);
                SDV_BLEND(slot->key.width, width);
                SDV_BLEND(slot->key.height, height);
                SDV_BLEND(slot->key.intensity, intensity);
                /* The original blends z toward the intensity of the next key. */
                slot->key.z = key1->z == key0->z
                                  ? key0->z
                                  : (key0->z + (((key1->intensity - key0->z) * blend + 128) >> 8)) & 0xffff;
            }
        }
        if (slot->frame < 1024) {
            slot->frame++;
            if (slot->frame >= key1->time) {
                slot->index++;
            }
        }
    }
}

/* The color of a key as the screen filters take it: red in the low byte. */
static int sdvKeyColor(const SdvSpecialKey *key) {
    return (int)((unsigned int)key->color[0] | (unsigned int)key->color[1] << 8 | (unsigned int)key->color[2] << 16 |
                 (unsigned int)key->color[3] << 24);
}

/*
 * Shows the active slots of a special timeline. Each slot's key is sent to GameDefocusSet
 * with a parameter block for its kind; keys with zero alpha are skipped.
 */
void x1_sdvDrawSpecial(SefTimeline *special, SefSpecialWork *work) {
    int params[16];
    SdvScreenPoint offset;
    SdvScreenPoint screen;
    SdvSpecialSlot *slots;
    int n;

    if (special == 0 || work == 0) {
        return;
    }
    slots = sdvSpecialSlots(work);
    for (n = 0; n < special->position && n < SDV_SPECIAL_SLOTS; n++) {
        SdvSpecialSlot *slot = &slots[n];
        const SdvSpecialKey *key;
        int work_index;
        int size;
        unsigned int i;

        if (slot->table == 0) {
            continue;
        }
        key = &slot->key;
        params[0] = 0;
        /* One parameter block per display kind; kinds without a case draw nothing. */
        switch (slot->table->kind) {
        case 7:
            if (key->color[3] == 0) {
                break;
            }
            offset.x = key->x;
            offset.y = key->y;
            offset.z = key->z != -1 ? key->z : 0;
            offset.w = 0;
            if (sdvTransOffset(&screen, &offset, slot, key) == 0) {
                break;
            }
            params[1] = 1;
            params[0] = 0;
            if (sdvAllocSpecialWork(0) >= 0) {
                x1_GameDefocusSet(0, 2, params);
            }
            params[0] = screen.z;
            params[2] = screen.x;
            params[1] = sdvKeyColor(key);
            params[3] = screen.y;
            params[4] = key->width;
            params[5] = key->height;
            params[6] = key->intensity;
            work_index = sdvAllocSpecialWork(1);
            if (work_index > 0) {
                x1_GameDefocusSet(work_index, 7, params);
            }
            break;
        case 6:
            if (key->color[3] == 0) {
                break;
            }
            params[1] = 1;
            params[0] = 0;
            if (sdvAllocSpecialWork(0) >= 0) {
                x1_GameDefocusSet(0, 2, params);
            }
            i = key->depth_step != 0 ? key->depth_step : 0xfffff8;
            params[0] = (int)i;
            params[2] = key->x;
            params[3] = key->y;
            params[4] = key->width;
            params[5] = key->height;
            params[1] = sdvKeyColor(key);
            work_index = sdvAllocSpecialWork(1);
            if (work_index > 0) {
                x1_GameDefocusSet(work_index, 6, params);
            }
            break;
        case 5:
            if (key->color[3] == 0) {
                break;
            }
            size = 1;
            params[0] = key->depth_step;
            params[1] = sdvKeyColor(key);
            params[2] = key->x;
            params[3] = key->y;
            params[4] = key->width;
            params[5] = key->height;
            for (i = 0; i < 9; i++) {
                if (blksiz_2[i] >= key->intensity) {
                    size = blksiz_2[i];
                    break;
                }
            }
            params[6] = size;
            params[7] = size;
            work_index = sdvAllocSpecialWork(1);
            if (work_index > 0) {
                x1_GameDefocusSet(work_index, 5, params);
            }
            break;
        case 3:
            if (key->color[3] == 0) {
                break;
            }
            x1_GameDefocusSet(0, 2, params);
            params[0] = key->intensity;
            params[2] = key->x;
            params[1] = sdvKeyColor(key);
            params[3] = key->y;
            params[4] = key->width;
            params[5] = key->height;
            work_index = sdvAllocSpecialWork(1);
            if (work_index > 0) {
                x1_GameDefocusSet(work_index, 3, params);
            }
            break;
        case 1:
            if (key->color[3] == 0) {
                break;
            }
            params[1] = key->intensity;
            params[2] = key->depth_step;
            params[4] = key->x;
            params[5] = key->y;
            params[6] = key->width;
            params[7] = key->height;
            params[0] = 0;
            params[3] = sdvKeyColor(key);
            work_index = sdvAllocSpecialWork(1);
            if (work_index > 0) {
                x1_GameDefocusSet(work_index, 1, params);
            }
            break;
        case 4:
            if (key->color[3] == 0) {
                break;
            }
            params[0] = 1;
            params[3] = sdvKeyColor(key);
            params[4] = 0;
            params[5] = 0;
            params[6] = 0;
            params[7] = 0;
            params[1] = 1;
            params[2] = key->depth_step;
            work_index = sdvAllocSpecialWork(1);
            if (work_index > 0) {
                x1_GameDefocusSet(work_index, 1, params);
            }
            break;
        case 9:
            work_index = sdvAllocSpecialWork(1);
            if (work_index > 0) {
                x1_GameDefocusSet(work_index, 9, params);
            }
            break;
        }
    }
}

/*
 * Creates a trail for the timeline event that fires: copies the event's settings and up to
 * two images (an image and its palette each) of the effect's mapper list, then calls
 * sdvCreateAlter.
 */
void x1_sdvScheduleAlter(SefTimeline *sequence, SefEffectRequest *request) {
    const SdvAlterEvent *event;
    SdvAlterParameters parameters;
    int character_id;
    int event_index;
    int category;
    int mapper_index;
    int pair;

    if (sequence == 0)
        return;
    if (sequence->events == 0)
        return;

    event_index = x1_sdvExecSeqTbl(sequence);
    if ((unsigned int)event_index >= 0x400)
        return;

    event = (const SdvAlterEvent *)(sequence->events + event_index * sequence->stride);
    memset(&parameters, 0, sizeof(parameters));
    parameters.request = *request;
    parameters.life = event->life;
    parameters.selector[0] = event->selector[0];
    parameters.selector[1] = event->selector[1];
    parameters.max_samples = event->max_samples < 0x81 ? event->max_samples : 0x80;
    parameters.shrink = event->shrink;
    parameters.mode = event->mode;
    parameters.blend = event->blend;
    parameters.rgba[0] = event->rgba[0];
    parameters.rgba[1] = event->rgba[1];
    parameters.rgba[2] = event->rgba[2];
    parameters.rgba[3] = event->rgba[3];
    parameters.image_frames = event->image_frames;
    parameters.length = (float)event->length;
    parameters.category = 0xE;

    x1_srsAnalyzeEftNo(request->effect_no, &character_id, &category);
    if (category == 0)
        category = 0xE;

    mapper_index = x1_sefSearchMapperIndex(request->effect_no);
    /* Each valid pair of an image and a palette becomes one image of the trail. */
    for (pair = 0; pair < 2; pair++) {
        short primary_index = event->images[pair][0];
        short secondary_index = event->images[pair][1];

        if (primary_index >= 0 && secondary_index >= 0) {
            const SvTypeListEntry *primary = x1_svGetImageListItem(mapper_index, (unsigned int)primary_index);
            const SvTypeListEntry *secondary = x1_svGetImageListItem(mapper_index, (unsigned int)secondary_index);

            if (primary != 0 && secondary != 0) {
                parameters.images[parameters.image_count].image = primary;
                parameters.images[parameters.image_count].palette = secondary;
                parameters.image_count++;
                parameters.category = (short)category;
            }
        }
    }

    x1_sdvCreateAlter(&parameters);
}

void x1_sdvInitAlter(SdvAlter *alter) {
    x1_sefMemZero(alter, sizeof(*alter));
}

/*
 * Claims a free trail slot and returns its id (serial << 16 | index), or -1 when
 * all 16 slots are in use.
 */
int x1_sdvCreateAlter(const SdvAlterParameters *parameters) {
    int index;

    for (index = 0; index < SDV_ALTER_COUNT; index++) {
        if (_sdvAlter[index].active == 0) {
            int serial = (serial_3 + 1) & 255;
            serial_3 = serial;
            _sdvAlter[index].parameters = *parameters;
            _sdvAlter[index].serial = (short)serial_3;
            _sdvAlter[index].active = 1;
            _sdvAlter[index].samples = 0;
            _sdvAlter[index].phase = 0.0f;
            _sdvAlter[index].x1_cursor = 0;
            sdvAlterSampled[index] = 0;
            return (serial << 16) | index;
        }
    }
    return -1;
}

void x1_sdvDestroyAlter(SdvAlter *alter) {
    x1_sefMemZero(alter, sizeof(*alter));
}

/* Destroys the trail named by alter_id, if its serial still matches; stale ids are ignored. */
void x1_sdvKillAlter(int alter_id) {
    int index;
    int serial;

    if (alter_id < 0)
        return;
    index = alter_id & 0xFFFF;
    serial = alter_id >> 16;
    if (index >= SDV_ALTER_COUNT)
        return;
    if (_sdvAlter[index].active == 0)
        return;
    if (_sdvAlter[index].serial != serial)
        return;
    x1_sdvDestroyAlter(&_sdvAlter[index]);
}

/*
 * Advances a trail by one frame: its sample count grows while life lasts and
 * shrinks after it ends. The trail is destroyed when life goes negative.
 */
void x1_sdvExecAlter(SdvAlter *alter) {
    int i;

    if (alter >= _sdvAlter && alter < _sdvAlter + SDV_ALTER_COUNT) {
        sdvAlterPrevCount[alter - _sdvAlter] = alter->x1_cursor;
    }
    alter->parameters.life--;
    if (alter->parameters.life > 0) {
        if (alter->x1_cursor < SDV_ALTER_SAMPLES) {
            if (alter->x1_cursor < alter->parameters.max_samples) {
                alter->x1_cursor++;
            }
        }
    } else {
        alter->x1_cursor -= alter->parameters.shrink;
    }
    /* Record one sample per edge, then advance the texture phase. */
    if (alter->x1_cursor > 0) {
        for (i = 0; i < 2; i++) {
            int selector = alter->parameters.selector[i];
            Actor *x1_actor = 0;
            Vector4 *slot = &alter->trail[i][alter->samples];

            *slot = zgs_vec_origin();
            if (selector == 529)
                selector = x1_sefGetDmgNull();
            if (selector == 256 || selector == 512) {
                x1_actor = selector == 256 ? alter->parameters.request.source : alter->parameters.request.target;
                if (x1_actor != 0) {
                    QuadwordCopy(slot, &x1_actor->position);
                }
            } else if (selector & 0x100) {
                x1_sefGetNullPosition(slot, alter->parameters.request.source, selector - 257, 1);
            } else if (selector & 0x200) {
                x1_sefGetNullPosition(slot, alter->parameters.request.target, selector - 513, 1);
            } else if (selector & 0x400) {
                x1_sefGetWeaponPosition(slot, (Actor *)alter->parameters.request.parent, selector - 1024);
            } else {
                x1_sefGetPosition(slot, 0, alter->parameters.selector[i]);
            }
        }
        if (alter->parameters.mode >= 3) {
            float phase = alter->phase;

            alter->phase = phase + zgs_console_div(alter->parameters.length, alter->parameters.max_samples);
            if (alter->parameters.mode == 3) {
                if (alter->wrapped == 0)
                    alter->level[alter->samples] = phase;
                else
                    alter->level[alter->samples] = 4.0f;
            }
            if (alter->parameters.mode == 4) {
                alter->level[alter->samples] = phase;
                if (alter->phase > 20.0f)
                    alter->phase -= 20.0f;
            }
        }
        if (alter >= _sdvAlter && alter < _sdvAlter + SDV_ALTER_COUNT) {
            sdvAlterSampled[alter - _sdvAlter] = sdvAlterFrame;
        }
        alter->samples++;
        if (alter->samples >= SDV_ALTER_SAMPLES) {
            alter->wrapped = 1;
            alter->samples &= SDV_ALTER_SAMPLES - 1;
        }
    } else if (alter->parameters.life < 0) {
        x1_sdvDestroyAlter(alter);
    }
}

const Vector4 x1_McMathUnitVector = {0.0f, 0.0f, 0.0f, 1.0f};

const float x1_McMathUnitMatrix[4][4] = {
    {1.0f, 0.0f, 0.0f, 0.0f},
    {0.0f, 1.0f, 0.0f, 0.0f},
    {0.0f, 0.0f, 1.0f, 0.0f},
    {0.0f, 0.0f, 0.0f, 1.0f},
};

/* A vertex of a trail: texture position, color and its point in the world. */
typedef struct SdvAlterVertex {
    float s;
    float t;
    unsigned int rgba[4];
    Vector4 point;
} SdvAlterVertex;

/*
 * Draws one segment of a trail, ten vertices of a strip, as a strip in the world that the
 * render services project. The original's strip skipped a triangle whose last vertex it
 * marked: a vertex outside the view and the two after it. So a triangle is drawn only when its
 * three vertices are inside, which is the rule of the world strips (zr_effect_strip).
 */
static void sdvDrawAlterSegment(SGsPacket *packet, int prim, const SdvAlterVertex *vertices, int count) {
    int v;

    x1_SGsOpenWorldPacket(packet, (prim & ~SGS_PRIM_KIND) | SGS_PRIM_STRIP, 0, 0);
    for (v = 0; v < count; v++)
        x1_SGsAddWorldVertex(packet, &vertices[v].point, vertices[v].s, vertices[v].t,
                             x1_SGsPackRgba(vertices[v].rgba));
    x1_SGsCloseGifPacket(packet);
}

/*
 * Draws one trail into packet as a strip of Hermite-interpolated segments, one per pair of
 * samples, fading toward the oldest sample. Also advances its image animation and texture
 * phase.
 */
void x1_sdvDrawAlter(SdvAlter *alter, SGsPacket *packet) {
    HermiteVector tangent[2];
    HermiteVector points[2][8];
    SdvAlterVertex vertices[10];
    Matrix4 view;
    unsigned int color[4];
    int i;
    int j;
    int k;
    int head;
    StudioCamera *camera;
    int count;
    int counter; /* Hermite sample position */
    int previous;
    int current;
    int next;
    int after;
    int prim;
    float alpha;
    float alpha_step = 0.0f;
    float s_step = 0.0f;
    float textureS;
    Vector4 headSaved[2];
    int headShown = 0;
    Vector4 tailSaved[2];
    int tailShown = 0;

    count = alter->x1_cursor;
    head = alter->samples - 1;
    camera = x1_xglStudioGetActiveCamera();
    if (camera == 0)
        return;
    /* The head of the trail follows the weapon, which a picture shows part of the way along the
     * step of its logic frame: the newest sample is drawn at that part of its step from the
     * sample before, and given back after the draw. */
    if (count >= 2 && alter >= _sdvAlter && alter < _sdvAlter + SDV_ALTER_COUNT &&
        sdvAlterSampled[alter - _sdvAlter] == sdvAlterFrame && (alter->wrapped != 0 || alter->samples >= 2) &&
        x1_StepPhase > 0.0f && x1_StepPhase < 1.0f) {
        const int newest = head & (SDV_ALTER_SAMPLES - 1);
        const int older = (head - 1) & (SDV_ALTER_SAMPLES - 1);

        for (j = 0; j < 2; j++) {
            Vector4 *sample = &alter->trail[j][newest];
            const Vector4 *prior = &alter->trail[j][older];

            headSaved[j] = *sample;
            sample->x = prior->x + (sample->x - prior->x) * x1_StepPhase;
            sample->y = prior->y + (sample->y - prior->y) * x1_StepPhase;
            sample->z = prior->z + (sample->z - prior->z) * x1_StepPhase;
        }
        headShown = 1;
    }
    /* The tail of the trail: a logic step that kept the sample count dropped the oldest sample,
     * which stays in the ring just behind the new oldest one. The tail end is drawn that part of
     * the way along the segment from the dropped sample to the oldest one now. */
    if (count >= 2 && count < SDV_ALTER_SAMPLES && alter >= _sdvAlter && alter < _sdvAlter + SDV_ALTER_COUNT &&
        sdvAlterSampled[alter - _sdvAlter] == sdvAlterFrame && sdvAlterPrevCount[alter - _sdvAlter] == count &&
        (alter->wrapped != 0 || alter->samples > count) && x1_StepPhase > 0.0f && x1_StepPhase < 1.0f) {
        const int oldest = (head - count + 1) & (SDV_ALTER_SAMPLES - 1);
        const int dropped = (head - count) & (SDV_ALTER_SAMPLES - 1);

        for (j = 0; j < 2; j++) {
            Vector4 *sample = &alter->trail[j][oldest];
            const Vector4 *gone = &alter->trail[j][dropped];

            tailSaved[j] = *sample;
            sample->x = gone->x + (sample->x - gone->x) * x1_StepPhase;
            sample->y = gone->y + (sample->y - gone->y) * x1_StepPhase;
            sample->z = gone->z + (sample->z - gone->z) * x1_StepPhase;
        }
        tailShown = 1;
    }
    textureS = alter->phase;
    x1_SGsInitGifPacket(packet);
    /* The trail is drawn on every frame: its texture slides by the length of the drawn frame
     * and its images change once per logic frame. */
    if (alter->parameters.mode == 2) {
        alter->phase -=
            zgs_console_div(alter->parameters.length, (float)alter->parameters.max_samples * 2.0f) * x1_StepFrameDt;
        if (alter->phase < -20.0f) {
            alter->phase += 20.0f;
        }
    }
    memcpy(color, alter->parameters.rgba, sizeof(color));
    alpha = (float)alter->parameters.rgba[3];
    if (count >= 2) {
        alpha_step = zgs_console_div(alpha, count - 1) * 0.25f;
        s_step = zgs_console_div(alter->parameters.length, count - 1) * 0.25f;
    }
    /* Textured strips when the trail has images, plain ones otherwise. The texture repeats
     * along the trail except in mode 3, and is clamped across it. */
    if (alter->parameters.image_count != 0) {
        const SdvAlterImage *image;

        prim = SGS_PRIM_STRIP | SGS_PRIM_SHADED | SGS_PRIM_TEXTURED | SGS_PRIM_BLENDED;
        if (x1_StepDrawTick) {
            alter->parameters.image_timer++;
            if (alter->parameters.image_timer >= alter->parameters.image_frames) {
                alter->parameters.image_timer = 0;
                alter->parameters.image_index++;
                if (alter->parameters.image_index >= alter->parameters.image_count) {
                    alter->parameters.image_index = 0;
                }
            }
        }
        image = &alter->parameters.images[alter->parameters.image_index];
        x1_SGsSetImage(packet, x1_svGetImage(image->image, image->palette));
        x1_SGsSetClamp(packet, alter->parameters.mode == 3, 1);
    } else {
        prim = SGS_PRIM_STRIP | SGS_PRIM_SHADED | SGS_PRIM_BLENDED;
    }
    x1_SGsSetBlend(packet, sdvAlterBlend[alter->parameters.blend & 3], 0x80);
    memcpy(view, camera->viewMatrix, sizeof(Matrix4));
    x1_SGsSetWorldCamera(packet, camera, view, &camera->screenScale, &camera->screenOffset);
    /* One strip segment per pair of samples, from the newest sample back. */
    for (i = 0; i < count - 1; i++) {
        current = (head - i) & (SDV_ALTER_SAMPLES - 1);
        if (i == 0)
            previous = current;
        else
            previous = (current + 1) & (SDV_ALTER_SAMPLES - 1);
        if (i >= count - 2) {
            next = (current - 1) & (SDV_ALTER_SAMPLES - 1);
            after = next;
        } else {
            next = (current - 1) & (SDV_ALTER_SAMPLES - 1);
            after = (current - 2) & (SDV_ALTER_SAMPLES - 1);
        }
        for (j = 0; j < 2; j++) {
            HermiteVector *trail = (HermiteVector *)alter->trail[j];
            HermiteVector *out = points[j];

            x1_MMathCalcHermitePrm(&tangent[0], &tangent[1], &trail[previous], &trail[current], &trail[next],
                                   &trail[after]);
            for (counter = 0; counter <= 100; counter += 25) {
                x1_MMathCalcHermite((float *)out, (float)counter * 0.01f, &tangent[0], &tangent[1], &trail[current],
                                    &trail[next]);
                out++;
            }
        }
        if (alter->parameters.mode >= 3) {
            textureS = alter->level[current];
            s_step = (alter->level[next] - textureS) * 0.25f;
        }
        for (k = 0; k < 5; k++) {
            color[3] = (unsigned int)zgs_console_to_uint(alpha);
            for (j = 0; j < 2; j++) {
                SdvAlterVertex *vertex = &vertices[k * 2 + j];

                vertex->point = zgs_vec_load(&points[j][k]);
                vertex->s = textureS;
                vertex->t = (float)j;
                memcpy(vertex->rgba, color, sizeof(color));
            }
            if (k < 4) {
                textureS += s_step;
                alpha -= alpha_step;
            }
        }
        sdvDrawAlterSegment(packet, prim, vertices, 10);
        if ((i & 7) == 7) {
            x1_SGsSendPacket(packet);
        }
    }
    x1_SGsSendPacket(packet);
    if (tailShown) {
        for (j = 0; j < 2; j++) {
            alter->trail[j][(head - count + 1) & (SDV_ALTER_SAMPLES - 1)] = tailSaved[j];
        }
    }
    if (headShown) {
        for (j = 0; j < 2; j++) {
            alter->trail[j][head & (SDV_ALTER_SAMPLES - 1)] = headSaved[j];
        }
    }
}

void x1_sdvInitAlters(void) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        x1_sdvInitAlter(&_sdvAlter[i]);
    }
}

void x1_sdvDestroyAlters(void) {
    int i;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        x1_sdvDestroyAlter(&_sdvAlter[i]);
    }
}

void x1_sdvExecAlters(void) {
    int i;

    sdvAlterFrame++;
    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        if (_sdvAlter[i].active != 0) {
            x1_sdvExecAlter(&_sdvAlter[i]);
        }
    }
}

/* Draws every active trail of category; the drawing environment is set before the first one. */
void x1_sdvDrawAlters(int category) {
    int i;
    int drawn = 0;

    for (i = 0; i < SDV_ALTER_COUNT; i++) {
        if (_sdvAlter[i].active != 0 && _sdvAlter[i].parameters.category == category) {
            drawn++;
            if (drawn == 1) {
                x1_SGsInitEnv();
            }
            x1_sdvDrawAlter(&_sdvAlter[i], &x1__packet);
        }
    }
}
