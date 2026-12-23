#include "common.h"
#include "shared.h"
#include "main/sound_driver.h"
#include "main/soundCue.h"
#include "main/undulate.h"

#include "quadword.h"
#include "engine/zgs_vec.h"

#include "main/xgl_2.h"
#include "main/rg_dispmodel.h"
#include "main/gameLoop.h"
typedef int s32;

typedef short s16;

typedef unsigned short u16;

typedef float f32;

typedef unsigned char u8;

typedef signed char s8;

/* The sound cue state at gSoundCueStorage: the listener, a list of 64 cue records (ambient tracks, fades,
 * positional sources, area zones, sound slots) and the bookkeeping of the current ambient track. */

/* The kinds of SoundCueRecord, the operations of soundCueCommand and the record are in main/soundCue.h. */

/* A voice saved by soundCueSnapshotSave: the voice table word with the handle byte replaced. */
typedef struct SavedVoice {
    u8 soundNumber;
    u8 voiceHandleByte; /* 0xFF marks a sound slot (soundNumber - 1 is the slot) */
    u8 volume;
    u8 pan;
} SavedVoice;

/* The same four bytes as a halfword-aligned element: the save loop addresses the table through it
 * (kept apart: the alignment of the element type decides the induction pointer of each loop). */
typedef struct SavedVoiceHalfAligned {
    u8 soundNumber;
    u8 voiceHandleByte;
    s16 volumeAndPan;
} SavedVoiceHalfAligned;

/* The saved voices as bytes (restore) or as halfword-aligned elements (save). */
typedef union SavedVoiceTable {
    SavedVoice voices[32];
    SavedVoiceHalfAligned halfAlignedVoices[32];
} SavedVoiceTable;

/* The cue records and the bookkeeping that follows them. */
typedef struct SoundCueList {
    SoundCueRecord cueRecords[64]; /* +0x20 */
    u8 cueUpdateEnabled;           /* +0xC20 */
    u8 listenerMode;               /* +0xC21: 0 follows the player */
    s16 listenerTargetId;          /* +0xC22: -1 when no listener record is set */
    f32 audibleRadius;             /* +0xC24 */
    s8 activeAreaId;               /* +0xC28 */
    s8 probedAreaId;               /* +0xC29 */
    u16 ambientHandle;             /* +0xC2A */
    u8 ambientFlags;               /* +0xC2C */
    u8 ambientSoundNumber;         /* +0xC2D */
    u8 unk_C2E[2];
    SavedVoiceTable savedVoices;       /* +0xC30 */
    const char *savedSlotStartArgs[4]; /* +0xCB0: the track path of each sound slot */
    u8 voiceGroupTags[6];              /* +0xCC0 */
    u8 selectedPreset;                 /* +0xCC6 */
    u8 unk_CC7;
    u8 slotGroupTags[4]; /* +0xCC8 */
    u8 unk_CCC[4];
} SoundCueList;

typedef struct SoundCueState {
    AlignedVector4 listenerPos;     /* +0x00 */
    AlignedVector4 panReferencePos; /* +0x10 */
    SoundCueList cues;              /* +0x20 */
} SoundCueState;

extern SoundCueState x3_gSoundCueStorage;

#define gSoundCue (x3_gSoundCueStorage)

s32 x3_mapSoundAreaProbe(Vector4 *position, f32 *outDistance);
void x3_xglVectorInter(Vector4 *interpolated, const Vector4 *startVector, const Vector4 *endVector, f32 ratio);

/* Places the listener: at the player (or the listener record, or the camera) and keeps the area
 * of the player; the pan reference sits halfway between camera and player. */
void x3_soundCueListenerUpdate() {
    Vector4 playerPos;
    s32 i;
    RgDispModel *player = x3_RgDispModelFindByKey(0);
    if (player) {
        s32 areaId;
        QuadwordCopyT0(&playerPos, &player->position);
        areaId = x3_mapSoundAreaProbe(&playerPos, &playerPos.w);
        if (gSoundCue.cues.probedAreaId != areaId) {
            gSoundCue.cues.activeAreaId = areaId;
        }
        gSoundCue.cues.probedAreaId = areaId;
    } else {
        gSoundCue.cues.activeAreaId = 0;
    }
    {
        XglCamera *camera = x3_xglStudioGetCamera2(0);
        gSoundCue.cues.audibleRadius = 10.0f;
        if (player && (player->modelFlags & 0x100)) {
            gSoundCue.cues.audibleRadius = 40.0f;
        }
        gSoundCue.cues.listenerTargetId = -1;
        if (gSoundCue.cues.listenerMode == 0 && player) {
            QuadwordCopyT0(&gSoundCue.listenerPos, &player->position);
            x3_xglVectorInter(&gSoundCue.panReferencePos, &camera->travel.position, &player->position, 0.5f);
        } else {
            Vector4 *listenerSource = &camera->travel.position;
            for (i = 0; i < 64; i++) {
                SoundCueRecord *cueRecord = &gSoundCue.cues.cueRecords[i];
                if (cueRecord->kind == SOUND_CUE_LISTENER) {
                    if (cueRecord->u.listener.targetId >= 0) {
                        RgDispModel *target = x3_RgDispModelFindByKey(cueRecord->u.listener.targetId);
                        if (target) {
                            listenerSource = &target->position;
                        }
                    } else if (cueRecord->u.listener.targetId == -3) {
                        listenerSource = &cueRecord->u.listener.pos;
                    }
                    gSoundCue.cues.audibleRadius = cueRecord->u.listener.pos.w;
                    gSoundCue.cues.listenerTargetId = cueRecord->u.listener.targetId;
                    break;
                }
            }
            gSoundCue.listenerPos.x = gSoundCue.panReferencePos.x = listenerSource->x;
            gSoundCue.listenerPos.y = gSoundCue.panReferencePos.y = listenerSource->y;
            gSoundCue.listenerPos.z = gSoundCue.panReferencePos.z = listenerSource->z;
        }
    }
    gSoundCue.listenerPos.w = gSoundCue.panReferencePos.w = 1.0f;
}

/* Cue list entry point: pushes a record of the given kind, or runs one of the SOUND_CUE_OP_*
 * operations. Returns the record (0 for the operations that return none). */
SoundCueRecord *x3_soundCueCommand(int cueOperation, int operationArg) {
    SoundCueRecord *cueRecord;
    u16 voiceHandle;
    int i;
    int usedRecordCount;

    if (cueOperation == SOUND_CUE_OP_RELEASE && operationArg != 0) {
        cueRecord = gSoundCue.cues.cueRecords;
        i = 0;
        do {
            voiceHandle = cueRecord->voiceHandle;
            if (voiceHandle == operationArg || cueRecord->recordId == operationArg) {
                cueRecord->kind = SOUND_CUE_FREE;
                if (voiceHandle != 0) {
                    x3_soundIdVoicesReset(voiceHandle);
                }
                return 0;
            }
            i++;
            cueRecord++;
        } while (i < 64);
        x3_soundIdVoicesReset(operationArg);
        return 0;
    }
    if (cueOperation == SOUND_CUE_OP_LISTENER) {
        if (operationArg >= 0) {
            gSoundCue.cues.listenerMode = operationArg;
            return 0;
        }
        cueRecord = gSoundCue.cues.cueRecords;
        for (i = 0; i < 64; i++) {
            if (cueRecord->kind == SOUND_CUE_LISTENER) {
                return cueRecord;
            }
            cueRecord++;
        }
    }
    if (cueOperation == SOUND_CUE_OP_REFRESH_LISTENER) {
        x3_soundCueListenerUpdate();
        return 0;
    }
    if (cueOperation == SOUND_CUE_OP_SELECT_PRESET) {
        if (gSoundCue.cues.selectedPreset != operationArg) {
            gSoundCue.cues.selectedPreset = operationArg;
            x3_soundEffectReturnRamp(operationArg + 0x8000, 8);
        }
        return 0;
    }
    cueRecord = gSoundCue.cues.cueRecords;
    usedRecordCount = 0;
    if (cueRecord->kind != SOUND_CUE_FREE) {
        do {
            usedRecordCount++;
            cueRecord++;
        } while (usedRecordCount < 64 && cueRecord->kind != SOUND_CUE_FREE);
    }
    if (usedRecordCount >= 64) {
        return 0;
    }
    cueRecord->kind = cueOperation;
    cueRecord->voiceHandle = operationArg;
    cueRecord->recordId = usedRecordCount + 0x200;
    return cueRecord;
}

/* Fades the current ambient voice out over 10 ticks when its flags ask for it, otherwise stops it. */
void x3_soundCueAmbientFadeOut(void) {
    SoundCueRecord *fadeRecord;

    if (gSoundCue.cues.ambientHandle != 0) {
        if ((gSoundCue.cues.ambientFlags & 2) != 0) {
            unsigned char startVolume;
            unsigned char stopWhenDone;

            fadeRecord = x3_soundCueCommand(SOUND_CUE_VOLUME_FADE, gSoundCue.cues.ambientHandle);
            if (fadeRecord != 0) {
                startVolume = x3_soundHandleChannelState(gSoundCue.cues.ambientHandle).bytes.volume;
                stopWhenDone = 1;
                fadeRecord->u.fade.durationTicks = 10;
                fadeRecord->u.fade.startVolume = startVolume;
                fadeRecord->u.fade.stopWhenDone = stopWhenDone;
                fadeRecord->u.fade.fadeTick = 0;
                fadeRecord->u.fade.endVolume = 0;
            } else {
                x3_soundIdVoicesReset(gSoundCue.cues.ambientHandle);
            }
        } else {
            x3_soundIdVoicesReset(gSoundCue.cues.ambientHandle);
        }
        gSoundCue.cues.ambientHandle = 0;
        gSoundCue.cues.ambientSoundNumber = 0;
    }
}

#define TWO_PI 6.2831855f

float x3_xglAtan2(float, float);

/* Turns a horizontal offset (listener to source, rotated by the camera yaw) into a pan angle
 * from 0 (straight ahead) to 0x7F (behind). */
int x3_soundPanAngleFromOffset(float offsetX, float offsetZ) {
    float angle;
    int panAngle;

    /* The yaw of the active camera of the game loop block. */
    angle = x3_xglAtan2(offsetZ, offsetX) - GAME_LOOP_BLOCK->camera->travel.rotation.y;
    while (angle > TWO_PI) {
        angle -= TWO_PI;
    }
    while (angle < 0.0f) {
        angle += TWO_PI;
    }
    panAngle = (int)(angle * 256.0f / TWO_PI);
    if (panAngle > 0x80) {
        panAngle = 0x100 - panAngle;
    }
    if (panAngle > 0x7F) {
        panAngle = 0x7F;
    }
    return panAngle;
}

/* kept as an inline helper: spelling the test inline changes the emitted order */
static inline int soundCueHasVoice(SoundCueRecord *cueRecord) {
    return cueRecord->voiceHandle != 0;
}

/* Keeps the voice of a positional record in step with its volume and pan: when the record does
 * not own a pre-started voice, a voice is started as soon as the volume is above 0 and stopped when it is 0. */
void x3_soundCueVoiceSync(SoundCueRecord *cueRecord, int voicePreStarted, int volume, int pan) {
    if (!voicePreStarted) {
        if (!volume) {
            if (cueRecord->voiceHandle) {
                x3_soundIdVoicesReset(cueRecord->voiceHandle);
                cueRecord->voiceHandle = 0;
            }
        } else {
            if (!soundCueHasVoice(cueRecord)) {
                cueRecord->voiceHandle = x3_soundCueStart(cueRecord->soundNumber, volume, pan);
            }
        }
    }
    if (soundCueHasVoice(cueRecord)) {
        x3_soundCueStart(cueRecord->voiceHandle, volume, pan);
    }
}

int x3_soundSlotStatus(int);
float x3_xglPointLength(void *, void *);

/* Updates every cue record of the list once per frame: ambient tracks end with their voice, fades
 * step, positional sources follow the listener and area zones start or replace the ambient voice. */
void x3_soundCueUpdate() {
    int i;
    int fadeTickCount;
    int fadeValue;
    int hasAmbientCue;
    int ambientInArea;
    if (gSoundCue.cues.cueUpdateEnabled == 0) {
        return;
    }
    x3_soundCueListenerUpdate();
    {
        unsigned short ambientHandle = gSoundCue.cues.ambientHandle;
        if (ambientHandle != 0 && x3_soundHandleChannelState(ambientHandle).bytes.counter == 0) {
            gSoundCue.cues.ambientHandle = 0;
        }
    }
    hasAmbientCue = 0;
    ambientInArea = 0;
    for (i = 0; i < 64; i++) {
        SoundCueRecord *cueRecord = &gSoundCue.cues.cueRecords[i];
        int cueKind;
        cueKind = cueRecord->kind;
        switch (cueKind) {
        case SOUND_CUE_TRACK: {
            if (cueRecord->voiceHandle == 0 || x3_soundHandleChannelState(cueRecord->voiceHandle).bytes.counter == 0) {
                cueRecord->kind = SOUND_CUE_FREE;
                gSoundCue.cues.ambientHandle = 0;
                gSoundCue.cues.ambientSoundNumber = 0;
            } else {
                if (gSoundCue.cues.ambientHandle != cueRecord->voiceHandle) {
                    if (gSoundCue.cues.ambientHandle != 0 &&
                        cueRecord->u.zone.soundNumber !=
                            x3_soundHandleChannelState(gSoundCue.cues.ambientHandle).bytes.counter) {
                        x3_soundCueAmbientFadeOut();
                    }
                    gSoundCue.cues.ambientHandle = cueRecord->voiceHandle;
                    gSoundCue.cues.ambientSoundNumber = cueRecord->u.zone.soundNumber;
                }
                hasAmbientCue = 1;
                ambientInArea = 1;
            }
            break;
        }
        case SOUND_CUE_VOLUME_FADE:
        case SOUND_CUE_PAN_FADE:
            if (x3_soundHandleChannelState(cueRecord->voiceHandle).bytes.counter == 0) {
                cueRecord->kind = SOUND_CUE_FREE;
                break;
            }
            if (++cueRecord->u.fade.fadeTick <= 0) {
                break;
            }
            fadeTickCount = cueRecord->u.fade.fadeTick;
            if (cueRecord->u.fade.durationTicks < fadeTickCount) {
                cueRecord->kind = SOUND_CUE_FREE;
                fadeValue = cueRecord->u.fade.endVolume;
                if (cueKind == SOUND_CUE_VOLUME_FADE && cueRecord->u.fade.stopWhenDone) {
                    x3_soundIdVoicesReset(cueRecord->voiceHandle);
                    break;
                }
            } else {
                fadeValue = cueRecord->u.fade.startVolume +
                            ((((cueRecord->u.fade.endVolume - cueRecord->u.fade.startVolume) << 8) * fadeTickCount /
                              cueRecord->u.fade.durationTicks) >>
                             8);
            }
            switch (cueKind) {
            case SOUND_CUE_VOLUME_FADE: x3_soundCueStart(cueRecord->voiceHandle, fadeValue, -1); break;
            case SOUND_CUE_PAN_FADE: x3_soundCueStart(cueRecord->voiceHandle, -1, fadeValue); break;
            }
            break;
        case SOUND_CUE_POINT_SOURCE: {
            int volume;
            int pan;
            float distance;
            if (cueRecord->u.positional.voicePreStarted != 0 &&
                x3_soundHandleChannelState(cueRecord->voiceHandle).word == 0) {
                cueRecord->kind = SOUND_CUE_FREE;
                break;
            }
            if (!(x3_gGameLoopRuntimeStorage.loopFlags & 0x100)) {
                break;
            }
            distance = x3_xglPointLength(&gSoundCue.listenerPos, &cueRecord->u.positional.pos);
            pan = -1;
            volume = 0;
            if (distance < cueRecord->u.positional.pos.w) {
                volume = cueRecord->u.positional.volumeLow +
                         (((cueRecord->u.positional.volumeHigh - cueRecord->u.positional.volumeLow) *
                           (int)(distance * cueRecord->u.positional.dir.x)) >>
                          8);
                if (cueRecord->u.positional.isMono == 0) {
                    pan = x3_soundPanAngleFromOffset(-(cueRecord->u.positional.pos.x - gSoundCue.panReferencePos.x),
                                                     cueRecord->u.positional.pos.z - gSoundCue.panReferencePos.z);
                }
            }
            x3_soundCueVoiceSync(cueRecord, cueRecord->u.positional.voicePreStarted, volume, pan);
            break;
        }
        case SOUND_CUE_LINE_SOURCE: {
            AlignedVector4 segmentProbe[2];
            int volume;
            int pan;
            float nearestDistance;
            if (cueRecord->u.positional.voicePreStarted != 0 &&
                x3_soundHandleChannelState(cueRecord->voiceHandle).word == 0) {
                cueRecord->kind = SOUND_CUE_FREE;
                break;
            }
            if (!(x3_gGameLoopRuntimeStorage.loopFlags & 0x100)) {
                break;
            }
            {
                /* The nearest point of the segment from pos along the axis dir (dir.w its length) to the listener.
                 * segmentProbe[0] gets the distance from the axis line, the product that is negative when the
                 * listener lies beyond either end, and the distances to the start and to the end, segmentProbe[1]
                 * the end point and the side of the axis the listener is on. The sums keep the original's order. */
                const Vector4 *start = &cueRecord->u.positional.pos;
                const Vector4 *listener = &gSoundCue.listenerPos;
                const Vector4 *axis = &cueRecord->u.positional.dir;
                float dx = listener->x - start->x;
                float dy = listener->y - start->y;
                float dz = listener->z - start->z;
                float startSquared = ((dx * dx) + (dy * dy)) + (dz * dz);
                float along = ((dx * axis->x) + (dy * axis->y)) + (dz * axis->z);
                float startSide = ((dy * axis->y) + along) + (dz * axis->z);
                float endX = start->x + (axis->x * axis->w);
                float endY = start->y + (axis->y * axis->w);
                float endZ = start->z + (axis->z * axis->w);
                float ex = endX - listener->x;
                float ey = endY - listener->y;
                float ez = endZ - listener->z;
                float endSide = ((ey * axis->y) + (ex * axis->x)) + (ez * axis->z);
                float endSquared = ((ex * ex) + (ey * ey)) + (ez * ez);
                float side = (dx * (0.0f - axis->z)) + (dz * axis->x);

                segmentProbe[0].x = zgs_vec_root(startSquared - (along * along));
                segmentProbe[0].y = startSide * endSide;
                segmentProbe[0].z = zgs_vec_root(startSquared);
                segmentProbe[0].w = zgs_vec_root(endSquared);
                segmentProbe[1].x = endX;
                segmentProbe[1].y = endY;
                segmentProbe[1].z = endZ;
                segmentProbe[1].w = side;
            }
            volume = 0;
            pan = -1;
            nearestDistance = 0.0f;
            if (segmentProbe[0].x < cueRecord->u.positional.pos.w && segmentProbe[0].y >= 0.0f) {
                nearestDistance = segmentProbe[0].x;
                if (cueRecord->u.positional.isMono == 0) {
                    {
                        float axisX;
                        float axisZ;
                        if (segmentProbe[1].w < 0.0f) {
                            axisX = cueRecord->u.positional.dir.x;
                            axisZ = cueRecord->u.positional.dir.z;
                        } else {
                            axisX = -cueRecord->u.positional.dir.x;
                            axisZ = -cueRecord->u.positional.dir.z;
                        }
                        pan = x3_soundPanAngleFromOffset(axisZ, axisX);
                    }
                }
            } else if (segmentProbe[0].z < cueRecord->u.positional.pos.w) {
                nearestDistance = segmentProbe[0].z;
                if (cueRecord->u.positional.isMono == 0) {
                    pan = x3_soundPanAngleFromOffset(-(cueRecord->u.positional.pos.x - gSoundCue.listenerPos.x),
                                                     cueRecord->u.positional.pos.z - gSoundCue.listenerPos.z);
                }
            } else if (segmentProbe[0].w < cueRecord->u.positional.pos.w) {
                nearestDistance = segmentProbe[0].w;
                if (cueRecord->u.positional.isMono == 0) {
                    pan = x3_soundPanAngleFromOffset(-(segmentProbe[1].x - gSoundCue.listenerPos.x),
                                                     segmentProbe[1].z - gSoundCue.listenerPos.z);
                }
            }
            if (nearestDistance > 0.0f) {
                volume = cueRecord->u.positional.volumeLow +
                         (((cueRecord->u.positional.volumeHigh - cueRecord->u.positional.volumeLow) *
                           (int)(zgs_console_div(nearestDistance * 256.0f, cueRecord->u.positional.pos.w))) >>
                          8);
            }
            x3_soundCueVoiceSync(cueRecord, cueRecord->u.positional.voicePreStarted, volume, pan);
            break;
        }
        case SOUND_CUE_AREA_AMBIENT: {
            int ambientVoiceHandle;
            SoundCueRecord *fadeRecord;
            int startVolume;
            if (!(x3_gGameLoopRuntimeStorage.loopFlags & 0x100)) {
                break;
            }
            hasAmbientCue = 1;
            if (cueRecord->u.zone.areaId != gSoundCue.cues.probedAreaId) {
                break;
            }
            ambientInArea = 1;
            if (cueRecord->u.zone.isActive == 0 && cueRecord->u.zone.areaId != gSoundCue.cues.activeAreaId) {
                break;
            }
            if (gSoundCue.cues.ambientSoundNumber != cueRecord->u.zone.soundNumber) {
                x3_soundCueAmbientFadeOut();
                startVolume = cueRecord->u.zone.voiceLevel;
                if (cueRecord->u.zone.zoneFlags & 1) {
                    startVolume = 0;
                }
                ambientVoiceHandle =
                    x3_soundCueStart(cueRecord->u.zone.soundNumber, startVolume, cueRecord->u.zone.voicePan);
                gSoundCue.cues.ambientHandle = ambientVoiceHandle;
                gSoundCue.cues.ambientFlags = cueRecord->u.zone.zoneFlags;
                gSoundCue.cues.ambientSoundNumber = cueRecord->u.zone.soundNumber;
                if (cueRecord->u.zone.zoneFlags & 1) {
                    fadeRecord = x3_soundCueCommand(SOUND_CUE_VOLUME_FADE, ambientVoiceHandle);
                    if (fadeRecord != 0) {
                        fadeRecord->u.fade.startVolume = x3_soundHandleChannelState(ambientVoiceHandle).bytes.volume;
                        fadeRecord->u.fade.endVolume = cueRecord->u.zone.voiceLevel;
                        fadeRecord->u.fade.fadeTick = 0;
                        fadeRecord->u.fade.durationTicks = 10;
                        fadeRecord->u.fade.stopWhenDone = 0;
                    } else {
                        x3_soundCueStart(ambientVoiceHandle, cueRecord->u.zone.voiceLevel, -1);
                    }
                }
            }
            cueRecord->u.zone.isActive = 0;
            break;
        }
        case SOUND_CUE_SOUND_SLOT:
            if (x3_soundSlotStatus(cueRecord->voiceHandle) >= 5) {
                cueRecord->kind = SOUND_CUE_FREE;
            }
            break;
        case SOUND_CUE_FREE:
        case 1:
        case SOUND_CUE_LISTENER: break;
        }
    }
    if (hasAmbientCue && !ambientInArea) {
        x3_soundCueAmbientFadeOut();
    }
}

/* Snapshots the voices the cue list depends on into savedVoices (and the start argument of each
 * sound slot), then calls soundChannelsReset. soundCueSnapshotRestore starts them again. */
void x3_soundCueSnapshotSave(void) {
    int i;
    int savedCount = 0;
    SoundCueList *cueList;

    gSoundCue.cues.cueUpdateEnabled = 0;
    for (i = 0; i < 32; i++) {
        gSoundCue.cues.savedVoices.halfAlignedVoices[i].soundNumber = 0;
    }
    cueList = &gSoundCue.cues;
    for (i = 0; i < 64 && savedCount < 32; i++) {
        switch (cueList->cueRecords[i].kind) {
        case SOUND_CUE_TRACK:
        case SOUND_CUE_POINT_SOURCE:
        case SOUND_CUE_LINE_SOURCE: {
            /* kept: the char read of the handle byte is reloaded after the word store */
            *(s32 *)&gSoundCue.cues.savedVoices.halfAlignedVoices[savedCount] =
                x3_soundHandleChannelState(cueList->cueRecords[i].voiceHandle).word;
            gSoundCue.cues.savedVoices.halfAlignedVoices[savedCount].voiceHandleByte =
                cueList->cueRecords[i].voiceHandle;
            savedCount++;
        } break;
        case SOUND_CUE_SOUND_SLOT: {
            int voiceHandle = (s16)cueList->cueRecords[i].voiceHandle;
            if (voiceHandle >= 0 && voiceHandle < 4) {
                (cueList->savedVoices.halfAlignedVoices + savedCount)->soundNumber = voiceHandle + 1;
                cueList->savedVoices.halfAlignedVoices[savedCount].voiceHandleByte = -1;
                gSoundCue.cues.savedSlotStartArgs[voiceHandle] =
                    cueList->cueRecords[i].u.slotTrackPath;
                savedCount++;
            }
        } break;
        }
    }
    /* PORT: keep Cue 2 (cutscene/event/FMV skip chime) playing across fast PC ZPK scene loads. */
    x3_soundChannelsResetKeepCue(2);
}

void x3_xglSleep(void);
void x3_soundSlotClearLoopFlag(int);

/* Re-enables the cue list and starts again every voice and sound slot that soundCueSnapshotSave saved. */
void x3_soundCueSnapshotRestore(void) {
    int i;

    gSoundCue.cues.cueUpdateEnabled = 1;
    gSoundCue.cues.probedAreaId = gSoundCue.cues.activeAreaId = -1;
    gSoundCue.cues.ambientSoundNumber = 0;
    x3_soundChannelsReset();
    x3_xglSleep();
    for (i = 0; i < 32; i++) {
        if (gSoundCue.cues.savedVoices.voices[i].soundNumber != 0) {
            if (gSoundCue.cues.savedVoices.voices[i].voiceHandleByte == 0xFF) {
                int restoredSlot = gSoundCue.cues.savedVoices.voices[i].soundNumber - 1;

                if (restoredSlot >= 0 && restoredSlot < 4) {
                    x3_soundSlotSetVolume(restoredSlot, -1, 0);
                    x3_soundSlotStartNumbered(restoredSlot, gSoundCue.cues.savedSlotStartArgs[restoredSlot]);
                    x3_soundSlotClearLoopFlag(restoredSlot);
                }
            } else {
                x3_soundCueStart((((int)gSoundCue.cues.savedVoices.voices[i].voiceHandleByte + 256) << 16) +
                                     gSoundCue.cues.savedVoices.voices[i].soundNumber,
                                 gSoundCue.cues.savedVoices.voices[i].volume, gSoundCue.cues.savedVoices.voices[i].pan);
            }
        }
    }
}

extern u8 x3_gSoundBankTagTable[96];
static u8 gSeVoiceStartDelay;
static u8 gSeVoiceStartParity;

/* Reads x3_gSoundBankTagTable with bounds checking: when x3_mapSoundAreaProbe misses it returns -1,
 * making (u8)(areaId - 1) == 254, which would otherwise read past the 96-byte table into unrelated data. */
static u8 soundBankTagAt(u8 index) {
    return index < 96 ? x3_gSoundBankTagTable[index] : 0;
}

/* The footstep command (not a music or voice command). With group 0, the leader: mode -2 only selects the reverb
 * preset of the area areaId, -3 stops the footstep sounds 64..89, other negative modes count down the delayed
 * follow-up step, a mode of 0 or more plays the step of the ground group of the area.
 * With a group above 0, another walking unit: it plays a positional step at pos, louder the nearer it is to the
 * listener (audible radius), and mode -3 stops the four steps of the group. */
void x3_footstepCommand(s32 walkerGroup, s32 stepMode, s32 areaId, Vector4 *pos) {
    s32 areaTag;
    u8 bank;
    s32 groupTag;
    s32 voiceHandleBase;
    s32 i;
    s32 j;
    s32 volume;
    f32 radius;
    f32 distance;
    if (walkerGroup == 0) {
        if (-2 == stepMode) {
            s32 newPreset;
            newPreset = soundBankTagAt((u8)(areaId - 1)) & 3;
            if (gSoundCue.cues.selectedPreset != newPreset) {
                gSoundCue.cues.selectedPreset = newPreset;
                x3_soundEffectReturnRamp(0x8000 + newPreset, 8);
            }
            return;
        }
        if (stepMode == -3) {
            for (stepMode = 64; stepMode < 90; stepMode++) {
                x3_soundIdVoicesReset(stepMode);
            }
            return;
        }
        if (stepMode < 0) {
            if (gSeVoiceStartDelay != 0 && --gSeVoiceStartDelay == 0) {
                x3_seVoiceStartDriver(gSeVoiceStartParity + 64);
            }
            return;
        }
        areaTag = soundBankTagAt((u8)(areaId - 1));
        if (4 <= stepMode) {
            stepMode -= 4;
        }
        bank = areaTag & 3;
        areaTag = areaTag & 0xf8;
        for (i = 0; i < 6; ++i) {
            if (gSoundCue.cues.voiceGroupTags[i] == areaTag) {
                if (gSoundCue.cues.selectedPreset != bank) {
                    gSoundCue.cues.selectedPreset = bank;
                    x3_soundEffectReturnRamp(bank + 0x8000, 8);
                }
                x3_seVoiceStartDriver(stepMode + i * 4 + 0x42);
                break;
            }
        }
        gSeVoiceStartDelay = 4;
        gSeVoiceStartParity = stepMode & 1;
    } else {
        if (stepMode == -3) {
            x3_soundIdVoicesReset(walkerGroup * 4 + 181);
            x3_soundIdVoicesReset(walkerGroup * 4 + 182);
            x3_soundIdVoicesReset(walkerGroup * 4 + 183);
            x3_soundIdVoicesReset(walkerGroup * 4 + 184);
            return;
        }
        if (0 > stepMode) {
            return;
        }
        radius = gSoundCue.cues.audibleRadius;
        if (4 <= stepMode) {
            stepMode -= 4;
            if (stepMode == 1) {
                radius = -1.0f;
            }
        }
        distance = x3_xglPointLength(&gSoundCue.listenerPos, pos);
        if (0.0f > radius || distance < radius) {
            volume = 127;
            if (radius >= 0.0f) {
                volume = 127 - (((s32)(zgs_console_div(distance * 256.0f, radius)) * 127) >> 8);
            }
            if (-2 != gSoundCue.cues.listenerTargetId) {
                /* kept: the original computes the pan angle and then plays with a fixed pan of 64 */
                x3_soundPanAngleFromOffset(-(pos->x - gSoundCue.panReferencePos.x),
                                           pos->z - gSoundCue.panReferencePos.z);
            }
            if (volume >= 1) {
                groupTag = soundBankTagAt((u8)(areaId - 1));
                groupTag = groupTag & 0xf8;
                voiceHandleBase = 4 * walkerGroup;
                voiceHandleBase += stepMode;
                stepMode = voiceHandleBase;
                for (j = 0; j < 4; j++) {
                    if (gSoundCue.cues.slotGroupTags[j] == groupTag) {
                        groupTag = stepMode + j;
                        x3_soundCueStart(groupTag + 181, volume, 64);
                        j = 4; /* kept: the dead store before the break decides the loop exit code */
                        break;
                    }
                }
            }
        }
    }
}

/* One bank name of gSoundBankNameTable: a 3-character name and the 6 group tags that belong to it. */
typedef struct SoundBankTagEntry {
    signed char *bankName;
    char groupTags[8];
} SoundBankTagEntry;

extern SoundBankTagEntry x3_gSoundBankNameTable[];
void x3_seBankInstall(int id, void *bankAddress);

/* Installs the two banks given (as banks 7 and 14) and copies the group tags of the bank named bankName into
 * voiceGroupTags. */
void x3_soundBankTagsSet(void *driverParamFirst, void *driverParamSecond, signed char *bankName) {
    int i;
    int j;

    if (driverParamFirst) {
        x3_seBankInstall(7, driverParamFirst);
    }
    if (driverParamSecond) {
        x3_seBankInstall(14, driverParamSecond);
    }
    i = 0;
    if (!x3_gSoundBankNameTable[i].bankName) {
        return;
    }
again: /* kept: a plain for loop gives different code */
    do {
        if (x3_gSoundBankNameTable[i].bankName[0] == bankName[0] &&
            x3_gSoundBankNameTable[i].bankName[1] == bankName[1] &&
            x3_gSoundBankNameTable[i].bankName[2] == bankName[2]) {
            for (j = 0; j < 6; j++) {
                gSoundCue.cues.voiceGroupTags[j] = x3_gSoundBankNameTable[i].groupTags[j];
            }
            return;
        }
    } while (0);
    i++;
    if (x3_gSoundBankNameTable[i].bankName) {
        goto again;
    }
}

typedef unsigned int u32;

/* Resets the cue list: stops the positional voices, keeps the ambient voice when an ambient
 * record existed, clears the state and fills slotGroupTags with the sorted distinct group tags
 * of the cue list resource (unused slots get 0xFF). */
void x3_soundCueReset(void) {
    u32 groupKeys[32];
    s32 i;
    s32 j;
    s32 cueItemIndex;
    s32 hadAmbientCue = 0;
    u16 savedAmbientHandle;
    u8 savedAmbientSoundNumber;
    MapFixupEntry *areaMesh;
    MapRecord *areaRecord;
    MapRecordKind *kindTable;
    u32 key;
    u32 groupTag;
    u32 *keyEnd;
    u32 *scan;
    u32 *tagScan;
    u32 *tagEnd;
    for (i = 0; i < 64; i++) {
        SoundCueRecord *cueRecord = &gSoundCue.cues.cueRecords[i];
        switch (cueRecord->kind) {
        case SOUND_CUE_TRACK:
        case SOUND_CUE_AREA_AMBIENT: hadAmbientCue = 1; break;
        case SOUND_CUE_POINT_SOURCE:
        case SOUND_CUE_LINE_SOURCE: x3_soundIdVoicesReset(cueRecord->voiceHandle); break;
        case SOUND_CUE_VOLUME_FADE:
        case SOUND_CUE_PAN_FADE:
        case SOUND_CUE_SOUND_SLOT: break;
        }
    }
    savedAmbientHandle = gSoundCue.cues.ambientHandle;
    savedAmbientSoundNumber = gSoundCue.cues.ambientSoundNumber;
    memset(&gSoundCue, 0, sizeof(gSoundCue));
    gSoundCue.cues.cueUpdateEnabled = 1;
    gSoundCue.cues.ambientHandle = savedAmbientHandle;
    gSoundCue.cues.probedAreaId = gSoundCue.cues.activeAreaId = -1;
    if (hadAmbientCue) {
        gSoundCue.cues.ambientSoundNumber = savedAmbientSoundNumber;
    }
    gSoundCue.cues.audibleRadius = -1.0f;
    gSoundCue.cues.selectedPreset = -1;
    groupKeys[0] = 0;
    keyEnd = groupKeys;
    /* The kind codes of the triangles of the sound area mesh (group 0x700). The original read the mesh entry of the
     * map file through a view of its own: the count, the kind table at +0x0C and the triangles from +0x10. */
    areaMesh = x3_mapRecordGroupFind(0x700, -1);
    if (areaMesh) {
        areaRecord = areaMesh->records;
        kindTable = areaMesh->kindTable;
        for (cueItemIndex = 0; cueItemIndex < areaMesh->recordCount; cueItemIndex++, areaRecord++) {
            key = (u32)kindTable[areaRecord->kind].kindCode;
            for (scan = groupKeys; scan < keyEnd; scan++) {
                if (*scan == key) {
                    break;
                }
            }
            if (scan >= keyEnd) {
                *keyEnd++ = key;
            }
        }
    }
    for (scan = groupKeys, tagEnd = groupKeys; scan < keyEnd;) {
        groupTag = soundBankTagAt((u8)*scan++) & 0xf8;
        tagScan = groupKeys;
        while (tagScan < tagEnd) {
            if (*tagScan++ == groupTag) {
                tagScan = 0;
                break;
            }
        }
        if (tagScan) {
            *tagEnd++ = groupTag;
        }
    }
    scan = groupKeys;
    while (scan + 1 < tagEnd) {
        if (scan[0] > scan[1]) {
            u32 swapped = scan[0];
            scan[0] = scan[1];
            scan[1] = swapped;
            scan = groupKeys;
        } else {
            scan++;
        }
    }
    for (scan = groupKeys, j = 0; scan < tagEnd; j++) {
        gSoundCue.cues.slotGroupTags[j] = *scan++;
    }
    for (; j < 4; j++) {
        gSoundCue.cues.slotGroupTags[j] = -1;
    }
}

/* Resets the sound cue state (soundCueReset) and clears the ambient voice handle (the 16-bit word the original named
 * gSoundSubsystemResetWord) at system reset. */
void x3_soundCueResetAtSystemReset(void) {
    x3_soundCueReset();
    gSoundCue.cues.ambientHandle = 0;
}

/* Bank names of gSoundBankNameTable. */
signed char x3_gSoundBankNameMevText[8] = "MEV";
signed char x3_gSoundBankNameMikText[8] = "MIK";
signed char x3_gSoundBankNameHakText[8] = "HAK";
signed char x3_gSoundBankNameDyuText[8] = "DYU";
signed char x3_gSoundBankNameMerText[8] = "MER";
signed char x3_gSoundBankNameRavText[8] = "RAV";
signed char x3_gSoundBankNameHosText[8] = "HOS";
signed char x3_gSoundBankNameCitText[8] = "CIT";
signed char x3_gSoundBankNameDouText[8] = "DOU";
signed char x3_gSoundBankNameKyoText[8] = "KYO";
signed char x3_gSoundBankNameMorText[8] = "MOR";
signed char x3_gSoundBankNameKymText[8] = "KYM";
signed char x3_gSoundBankNameRenText[8] = "REN";
signed char x3_gSoundBankNameZdaText[8] = "ZDA";
signed char x3_gSoundBankNameZcfText[8] = "ZCF";
signed char x3_gSoundBankNameElsText[8] = "ELS";
signed char x3_gSoundBankNameSyuText[8] = "SYU";
signed char x3_gSoundBankNameMujText[8] = "MUJ";
signed char x3_gSoundBankNameUmdText[8] = "UMD";

/* The bank name table: a name pointer and the 8 group tags of each bank, zero terminated. */
SoundBankTagEntry x3_gSoundBankNameTable[20] = {
    {x3_gSoundBankNameUmdText, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameMujText, {0x00, 0x10, 0x50, 0x70, 0x80, 0x88, 0x00, 0x00}},
    {x3_gSoundBankNameSyuText, {0x00, 0x10, 0x78, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameElsText, {0x00, 0x08, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameZcfText, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameZdaText, {0x00, 0x08, 0x30, 0x38, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameRenText, {0x00, 0x48, 0x50, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameKymText, {0x00, 0x18, 0x50, 0x58, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameMorText, {0x00, 0x18, 0x48, 0x50, 0x58, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameKyoText, {0x00, 0x10, 0x18, 0x48, 0x50, 0x58, 0x00, 0x00}},
    {x3_gSoundBankNameDouText, {0x00, 0x08, 0x48, 0x50, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameCitText, {0x00, 0x10, 0x48, 0x50, 0x58, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameHosText, {0x00, 0x30, 0x58, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameRavText, {0x00, 0x08, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameMerText, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameDyuText, {0x00, 0x10, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameHakText, {0x00, 0x20, 0x28, 0x88, 0x00, 0x00, 0x00, 0x00}},
    {x3_gSoundBankNameMikText, {0x00, 0x08, 0x38, 0x40, 0x48, 0x50, 0x00, 0x00}},
    {x3_gSoundBankNameMevText, {0x00, 0x10, 0x30, 0x70, 0x88, 0x00, 0x00, 0x00}},
    {0, {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00}},
};

u8 x3_gSoundBankTagTable[96] = {
    0x00, 0x01, 0x02, 0x08, 0x09, 0x0A, 0x10, 0x11, 0x12, 0x18, 0x19, 0x1A, 0x20, 0x21, 0x22, 0x28,
    0x29, 0x2A, 0x30, 0x31, 0x32, 0x38, 0x39, 0x3A, 0x40, 0x41, 0x42, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x48, 0x49, 0x4A, 0x50, 0x51, 0x52, 0x58, 0x59,
    0x5A, 0x00, 0x01, 0x02, 0x00, 0x01, 0x02, 0x70, 0x71, 0x72, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x78, 0x79, 0x7A, 0x80, 0x81, 0x82, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x88, 0x89, 0x8A, 0x00, 0x00, 0x00,
};

/* Sound cue state, the sbss flags, and the bss of this TU. */
SoundCueState x3_gSoundCueStorage;
