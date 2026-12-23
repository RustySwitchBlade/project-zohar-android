/*
 * Episode III: SEF frame-moved two-point lines (line->inUse bits 0x8001) must enable
 * SefCpuBlockInt(0x2B0) in x3_sefLoadLineParameters so the kind-pair frame matrix (0x50),
 * its inverse (0x90), and the length scale (0x27C / gravity 0x270) match SV_LINE_FRAME_MOVED
 * in sv_get_image_item.c.
 */
#include "common.h"
#include "main/m_math.h"
#include "main/sefGeometry.h"
#include "main/seft.h"
#include "ztest.h"

#include <math.h>
#include <string.h>

typedef struct SefPointMotion {
    int drawFlags;
    float gravityStep;
    float bounceScale;
    float floorY;
    float floorBase;
    short keyMatched;
    short hermiteEnabled;
    SefTrackKey16 *keys;
} SefPointMotion;

extern SefEffectRecord *x3_sefCurrentEffectRecord;
extern SefLinkedContext x3_sefRequestKeyBlock;
extern SefPointMotion x3_sefMotionFloorCurve;
void x3_sefLoadLineParameters(SefLineData *line);

static int build_frame_calls;
static int build_frame_kind_a;
static int build_frame_kind_b;

short x3_sefSelectRunThreshold(SefTrackKey16 *keys) {
    (void)keys;
    return 42;
}

void x3_sefBuildKindPairFrame(Matrix4 *destination, Vector4 *pointAOut, Vector4 *pointBOut, int kindA, int kindB) {
    /* 180-degree rotation around Y plus translation (3, 4, -5), matching a beam aimed along -Z. */
    static const Matrix4 frame = {
        {-1.0f, 0.0f, 0.0f, 0.0f},
        {0.0f, 1.0f, 0.0f, 0.0f},
        {0.0f, 0.0f, -1.0f, 0.0f},
        {3.0f, 4.0f, -5.0f, 1.0f},
    };

    build_frame_calls++;
    build_frame_kind_a = kindA;
    build_frame_kind_b = kindB;
    memcpy(destination, frame, sizeof(Matrix4));
    if (pointAOut) {
        pointAOut->x = 3.0f;
        pointAOut->y = 4.0f;
        pointAOut->z = -5.0f;
        pointAOut->w = 1.0f;
    }
    if (pointBOut) {
        pointBOut->x = 3.0f;
        pointBOut->y = 5.0f;
        pointBOut->z = -5.0f;
        pointBOut->w = 1.0f;
    }
}

int main(void) {
    SefEffectRecord record;
    SefLineData line;
    /* Two header shorts immediately before the key payload: [-2] = kindA, [-1] = tag. */
    short keyBuf[16];
    SefTrackKey16 *posKeys = (SefTrackKey16 *)(void *)&keyBuf[2];

    memset(&record, 0, sizeof(record));
    memset(&line, 0, sizeof(line));
    memset(keyBuf, 0, sizeof(keyBuf));
    memset(&x3_sefRequestKeyBlock, 0, sizeof(x3_sefRequestKeyBlock));
    memset(&x3_sefMotionFloorCurve, 0, sizeof(x3_sefMotionFloorCurve));

    record.mapper = 3;
    x3_sefCurrentEffectRecord = &record;
    keyBuf[0] = 7; /* SEF_KEY_HEADER(line.keys[0], -2) */
    line.keys[0] = posKeys;

    /* Scale 2.0 on kind256Matrix row 0 and gravity -0.5. */
    x3_sefRequestKeyBlock.kind256Matrix[0][0] = 2.0f;
    x3_sefMotionFloorCurve.gravityStep = -0.5f;

    /* Only bit 0x0001 set: not frame-moved. */
    memset(&x3_sefScratchpad, 0, sizeof(x3_sefScratchpad));
    build_frame_calls = 0;
    line.inUse = 0x0001;
    x3_sefLoadLineParameters(&line);
    ZTEST_CHECK_EQ(SEF_SCRATCHPAD(int, 0x2B0), 0);
    ZTEST_CHECK_EQ(build_frame_calls, 0);
    ZTEST_CHECK(fabsf(SEF_SCRATCHPAD(float, 0x270) - (-0.5f)) < 1e-6f);

    /* Only bit 0x8000 set: not frame-moved. */
    memset(&x3_sefScratchpad, 0, sizeof(x3_sefScratchpad));
    build_frame_calls = 0;
    line.inUse = 0x8000;
    x3_sefLoadLineParameters(&line);
    ZTEST_CHECK_EQ(SEF_SCRATCHPAD(int, 0x2B0), 0);
    ZTEST_CHECK_EQ(build_frame_calls, 0);

    /* Both bits 0x8001 set: frame-moved two-point line enables 0x2B0, length/gravity scale, and pair frame/inverse. */
    memset(&x3_sefScratchpad, 0, sizeof(x3_sefScratchpad));
    build_frame_calls = 0;
    line.inUse = 0x8001;
    x3_sefLoadLineParameters(&line);
    ZTEST_CHECK_EQ(SEF_SCRATCHPAD(int, 0x2B0), 1);
    ZTEST_CHECK_EQ(build_frame_calls, 1);
    ZTEST_CHECK_EQ(build_frame_kind_a, 7);
    ZTEST_CHECK_EQ(build_frame_kind_b, 42);
    ZTEST_CHECK(fabsf(SEF_SCRATCHPAD(float, 0x27C) - 2.0f) < 1e-6f);
    ZTEST_CHECK(fabsf(SEF_SCRATCHPAD(float, 0x270) - (-1.0f)) < 1e-6f);

    /* Transforming a point by the frame (0x50) and back by its inverse (0x90) returns the original local point. */
    {
        Vector4 local = {1.5f, -2.25f, 3.75f, 1.0f};
        Vector4 world;
        Vector4 roundtrip;

        x3_MMathApplyMatrix(&world, &SEF_SCRATCHPAD(Matrix4, 0x50), &local);
        x3_MMathApplyMatrix(&roundtrip, &SEF_SCRATCHPAD(Matrix4, 0x90), &world);
        ZTEST_CHECK(fabsf(world.x - 1.5f) < 1e-5f);
        ZTEST_CHECK(fabsf(world.y - 1.75f) < 1e-5f);
        ZTEST_CHECK(fabsf(world.z - (-8.75f)) < 1e-5f);
        ZTEST_CHECK(fabsf(roundtrip.x - local.x) < 1e-5f);
        ZTEST_CHECK(fabsf(roundtrip.y - local.y) < 1e-5f);
        ZTEST_CHECK(fabsf(roundtrip.z - local.z) < 1e-5f);
    }

    ZTEST_END();
}
