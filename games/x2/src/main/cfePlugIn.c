#include "common.h"
#include "engine/zgs_vec.h"
#include "main/gr_screen.h"
#include "shared.h"
#include "quadword.h"
#include "main/cfePlugIn.h"
#include "x2_freecam.h"
#include "ov01/sb_vm.h"
#include "ov01/sb_natives.h"
#include "main/xgl_thread.h"
#include "main/movie_player.h"
#include "main/sound_driver.h"
#include "main/assert_fail.h"
#include "main/game_camera.h"
#include "main/xgl_mc_request.h"
#include "main/menu_draw.h"
#include "main/effect_request.h"
#include "main/record_render.h"
#include "main/msg_text_draw.h"
#include "main/cfe_entry.h"
#include "main/sef.h"
#include "main/cfe_list.h"
#include "main/cfe_track.h"
#include "main/cfe_node_pool.h"
#include "main/xgl_camera.h"
#include "main/xenoActor.h"
#include "x2_release.h"
#include "main/xeno_actor_set.h"
#include "main/xgl_2.h"
#include "main/xgl_cd.h"
#include "main/xgl_studio.h"
#include "main/cfeEvaluate.h"
#include "main/face_point.h"
#include "main/cfe_init.h"
#include "main/msg_state.h"
#include "main/TiGlobalColl.h"
#include "main/TiWindBase.h"
#include "main/nml_model_set.h"
#include "main/pad.h"
#include "main/res_get_path.h"
#include "main/se_bank_load.h"
#include "main/xgl_font.h"
#include "main/xgl_render.h"
#include "main/game_data.h"
#include "main/fade_ctrl.h"
#include "main/game_pause_disp.h"
#include "main/xgl_cd_arena.h"
#include "main/pxy_packet_state.h"
#include "x2_step_audit.h"
#include "x2_frame.h"

/* The modes of cfeListSetKeyMode / cfeListSetAngleKeyMode: set the key plain or linear (CFE_TRACK_LINEAR), or
 * plain and mark the list's tail to reset its first, second or both direction pairs (CFE_TRACK_RESET_*). */
#define CFE_KEY_MODE_PLAIN 0
#define CFE_KEY_MODE_LINEAR 1
#define CFE_KEY_MODE_RESET_BOTH 2
#define CFE_KEY_MODE_RESET_FIRST 3
#define CFE_KEY_MODE_RESET_SECOND 4

/* The text "0" of the default cases' assert(0). */

/* Sets key `key` of the value list to `value` in a CFE_KEY_MODE_* mode: plain (cfeListSetValue) or
 * linear (cfeListSetValueLinear), or plain with reset flags on the list's tail, which is then updated
 * (cfeTrackUpdateDirections). */
void x2_cfeListSetKeyMode(CfeTrackNode **list, int mode, int key, float value) {
    CfeTrackNode *tail;

    switch (mode) {
    case CFE_KEY_MODE_PLAIN: x2_cfeListSetValue(list, key, value); break;
    case CFE_KEY_MODE_LINEAR: x2_cfeListSetValueLinear(list, key, value); break;
    case CFE_KEY_MODE_RESET_BOTH:
        x2_cfeListSetValue(list, key, value);
        tail = x2_cfeListTail(*list);
        if (tail != 0) {
            tail->flags |= CFE_TRACK_RESET_FIRST | CFE_TRACK_RESET_SECOND;
            x2_cfeTrackUpdateDirections(*list);
        }
        break;
    case CFE_KEY_MODE_RESET_FIRST:
        x2_cfeListSetValue(list, key, value);
        tail = x2_cfeListTail(*list);
        if (tail != 0) {
            tail->flags |= CFE_TRACK_RESET_FIRST;
            x2_cfeTrackUpdateDirections(*list);
        }
        break;
    case CFE_KEY_MODE_RESET_SECOND:
        x2_cfeListSetValue(list, key, value);
        tail = x2_cfeListTail(*list);
        if (tail != 0) {
            tail->flags |= CFE_TRACK_RESET_SECOND;
            x2_cfeTrackUpdateDirections(*list);
        }
        break;
    default: x2_assertFailed("0", "../cfePlugIn.euc.c", 96); break;
    }
}

/* Sets key `key` of the angle list to `value` in a CFE_KEY_MODE_* mode: plain (cfeListSetAngle) or
 * linear (cfeListSetAngleLinear), or plain with reset flags on the list's tail, which is then updated
 * (cfeTrackUpdateDirections). */
void x2_cfeListSetAngleKeyMode(CfeTrackNode **list, int mode, int key, float value) {
    CfeTrackNode *tail;

    switch (mode) {
    case CFE_KEY_MODE_PLAIN: x2_cfeListSetAngle(list, key, value); break;
    case CFE_KEY_MODE_LINEAR: x2_cfeListSetAngleLinear(list, key, value); break;
    case CFE_KEY_MODE_RESET_BOTH:
        x2_cfeListSetAngle(list, key, value);
        tail = x2_cfeListTail(*list);
        if (tail != 0) {
            tail->flags |= CFE_TRACK_RESET_FIRST | CFE_TRACK_RESET_SECOND;
            x2_cfeTrackUpdateDirections(*list);
        }
        break;
    case CFE_KEY_MODE_RESET_FIRST:
        x2_cfeListSetAngle(list, key, value);
        tail = x2_cfeListTail(*list);
        if (tail != 0) {
            tail->flags |= CFE_TRACK_RESET_FIRST;
            x2_cfeTrackUpdateDirections(*list);
        }
        break;
    case CFE_KEY_MODE_RESET_SECOND:
        x2_cfeListSetAngle(list, key, value);
        tail = x2_cfeListTail(*list);
        if (tail != 0) {
            tail->flags |= CFE_TRACK_RESET_SECOND;
            x2_cfeTrackUpdateDirections(*list);
        }
        break;
    default: x2_assertFailed("0", "../cfePlugIn.euc.c", 140); break;
    }
}

const AlignedVector4 x2_cfeForwardVector = {0.0f, 0.0f, 1.0f, 1.0f};

/* The vector cfeForwardVector rotated by angles[0] about X and angles[1] about Y. */
void x2_cfeDirectionFromAngles(float *result, const float *angles) {
    Matrix4 matrix;
    AlignedVector4 vector = x2_cfeForwardVector;

    x2_xglMatrixStackUnit();
    x2_xglMatrixStackRotX(angles[0]);
    x2_xglMatrixStackRotY(angles[1]);
    x2_xglMatrixStackSave(matrix);
    x2_xglVectorMulMat(&vector, matrix, &vector);
    QuadwordCopy(result, &vector);
}

/* Number of characters of `text` equal to `character`; 0 for no text. */
int x2_cfeStrCountChar(const char *text, char character) {
    int count = 0;

    if (text == 0) {
        return 0;
    }
    while (*text != 0) {
        if (*text == character) {
            count++;
        }
        text++;
    }
    return count;
}

const char x2_cfeMesEmpty[8] = {0};
const char x2_cfeMesFontSettings[48] = "$bg3;$prop1;$han1;$xx0,22;$xx1,8;$xx2,0;";
static const char jpCfeMesFontSettings[] = "$bg3;$prop1;$han1;$xx0,36;$xx1,8;$xx2,0;";

static const char *cfeMesFontSettings(void) {
    return x2_release_is_japanese() ? jpCfeMesFontSettings : x2_cfeMesFontSettings;
}

/* The size of the line buffer and of the laid-out text. */
#define CFE_MES_BUFFER_SIZE 0x400
/* Where each line is laid out before it is appended (the original used the scratchpad). */
static char cfeMesLine[CFE_MES_BUFFER_SIZE];
#define CFE_MES_SCRATCHPAD cfeMesLine
/* A leading '@' indents the first line by one space. */
#define CFE_MES_INDENT '@'
/* Where the font settings string is printed and its colour. */
#define CFE_MES_SETUP_Y 390
#define CFE_MES_SETUP_COLOR 0xFFFFFF

/* Lays the message text out line by line: each line gets a header byte of 1 and an x offset of
 * minus half its width (0 becomes 1) in front of it, built on the scratchpad and appended to a local
 * buffer, which then replaces the text. */
void x2_cfeMesLayoutText(char *text) {
    char result[CFE_MES_BUFFER_SIZE];
    char *start;
    int indent = 0;
    char *line;
    char *destination;
    int width;
    int last;

    start = text;
    result[0] = x2_cfeMesEmpty[0];
    memset(result + 1, 0, sizeof(result) - 1);
    x2_xglFontGetStringWidth(cfeMesFontSettings());
    if (*start == CFE_MES_INDENT) {
        indent = 1;
        text = start + 1;
    }
    do {
        destination = CFE_MES_SCRATCHPAD;
        memset(CFE_MES_SCRATCHPAD, 0, CFE_MES_BUFFER_SIZE);
        if (indent) {
            CFE_MES_SCRATCHPAD[0] = ' ';
            destination = CFE_MES_SCRATCHPAD + 1;
            indent = 0;
        }
        line = destination;
        destination = line + 2;
        for (;;) {
            *destination++ = *text++;
            if (*text == '\n' || *text == 0) {
                *destination = *text;
                break;
            }
        }
        x2_xglFontPrint(0, CFE_MES_SETUP_Y, CFE_MES_SETUP_COLOR, cfeMesFontSettings());
        line[0] = 1;
        width = x2_xglFontGetStringWidth(line);
        line[1] = -1 - width / 2;
        if (line[1] == 0) {
            line[1] = 1;
        }
        strcat(result, CFE_MES_SCRATCHPAD);
        last = *text++;
    } while (last != 0);
    strcpy(start, result);
}

/* Copies a message, turning each "\\n" into a newline; another escaped character is dropped (its place
 * is skipped). */
void x2_cfeMesUnescape(char *destination, const char *source) {
    while (*source != 0) {
        if (*source == '\\') {
            if (source[1] == 'n') {
                *destination = '\n';
            }
            source += 2;
            destination++;
        } else {
            *destination++ = *source++;
        }
    }
    *destination = 0;
}

/* The resource block the cfe object loaders read. */

/* Loads resource `id` (waiting for the CD first), creates an actor for it with the block's pack and
 * texture and sets the pack as the culling map. */
XenoActor *x2_cfeLoadResourceObject(int id) {
    void *data;
    CdFileSetHeader *resource;
    XenoActor *actor;

    data = 0;
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    if (x2_GameResLoadID(id, &data, 0, 0) == -1) {
        x2_assertFailed("GameResLoadID(Number, &Adrs, NULL, NULL) != -1", "../cfePlugIn.euc.c", 283);
    }
    resource = data;
    actor = x2_XenoActorAlloc();
    actor->kind = id;
    actor->rsrc[XAct_Rsrc_MDL] = resource->pxy;
    actor->rsrc[XAct_Rsrc_TEX] = resource->txy;
    if (resource->pxy != 0) {
        x2_xglCullingMapSet((const PxyHeader *)resource->pxy);
    }
    return actor;
}


/* Starts the records of every part of the group from the part's matrix: the position (w = 1), the Euler
 * angles (x from the pitch row, y from the heading of the third row, z the roll, reflected across pi when the
 * up row points down) and unit scale; both are kept as the initial values. */
void x2_cfeMapInitRecords(CfeMap *group) {
    float *matrix;
    int i;

    if (group->parts == 0) {
        return;
    }
    for (i = 0; i < group->parts->geometryCount; i++) {
        matrix = &group->matrices[i][0][0];
        group->records[i].evaluated[0].vector.x = matrix[12];
        group->records[i].evaluated[0].vector.y = matrix[13];
        group->records[i].evaluated[0].vector.z = matrix[14];
        group->records[i].evaluated[0].vector.w = 1.0f;
        group->records[i].evaluated[1].vector.x = zgs_console_asin(matrix[9]);
        group->records[i].evaluated[1].vector.y = atan2f(matrix[8], matrix[10]);
        if (matrix[5] >= 0.0f) {
            double sine = matrix[1];
            float cosineSquared = 1.0f - matrix[9] * matrix[9];

            group->records[i].evaluated[1].vector.z = zgs_console_asin(ZGS_DOUBLE_TO_FLOAT(sine / sqrt(cosineSquared)));
        } else {
            double sine = matrix[1];
            float cosineSquared = 1.0f - matrix[9] * matrix[9];

            group->records[i].evaluated[1].vector.z =
                3.1415927f - zgs_console_asin(ZGS_DOUBLE_TO_FLOAT(sine / sqrt(cosineSquared)));
        }
        group->records[i].evaluated[1].vector.w = 1.0f;
        group->records[i].evaluated[2].vector.x = 1.0f;
        group->records[i].evaluated[2].vector.y = 1.0f;
        group->records[i].evaluated[2].vector.z = 1.0f;
        group->records[i].evaluated[2].vector.w = 1.0f;
        QuadwordCopy(&group->records[i].initial[0], &group->records[i].evaluated[0]);
        QuadwordCopy(&group->records[i].initial[1], &group->records[i].evaluated[1]);
    }
}

/* The shared resource a hierarchy with skip joints loads (0x30041). */
#define CFE_SHARED_RESOURCE_ID 0x30041

/* Loads resource `id` as a full actor: pack, texture, hierarchy, slot table and look link from the
 * block (draw mode 6). A hierarchy that needs it also gets the shared resource. The matrices are
 * built and both channels start at 0. */
XenoActor *x2_cfeLoadActorObject(int id) {
    void *data;
    CdFileSetHeader *resource;
    XenoActor *actor;
    char *pack;

    data = 0;
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    if (x2_GameResLoadID(id, &data, 0, 0) == -1) {
        x2_assertFailed("GameResLoadID(Number, &Adrs, NULL, NULL) != -1", "../cfePlugIn.euc.c", 346);
    }
    resource = data;
    actor = x2_XenoActorAlloc();
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    pack = resource->pxy;
    actor->shadowType = 6;
    actor->rsrc[XAct_Rsrc_MDL] = pack;
    actor->kind = id;
    actor->rsrc[XAct_Rsrc_TEX] = resource->txy;
    actor->rsrc[XAct_Rsrc_XHR] = resource->xhr;
    actor->rsrc[XAct_Rsrc_XAP] = resource->xap;
    actor->rsrc[XAct_Rsrc_EntryTableC] = resource->epf;
    if (actor->rsrc[XAct_Rsrc_XHR] != 0 && ((XenoHrc *)actor->rsrc[XAct_Rsrc_XHR])->skipCount != 0) {
        do {
        } while (x2_xglCdServiceIfPending() != 0);
        x2_GameResLoadID(CFE_SHARED_RESOURCE_ID, &data, 0, 0);
        actor->rsrc[XAct_Rsrc_SlotTableB] = data;
        x2_XenoActorSetBlendFramesB(actor, 0.0f);
        x2_XenoActorSetSelector(actor, 0);
    }
    x2_XenoActorAllocMatrices(actor);
    x2_XenoActorSetBlendFrames(actor, 0.0f);
    x2_XenoActorSetBlendFramesB(actor, 0.0f);
    x2_XenoActorSetModeInSlot(actor, 0, 0);
    return actor;
}

/* Script command `cfe.ldAt` (1 argument): loads actor argument 1 into the next entry of cfeActors, copies the play
 * range of its first motion state, sets draw mode 6 and allocates a cleared record block of two words per
 * pack geometry. */
int x2_cfeCmdLoadActor(SbThread *handle) {
    XenoActor *actor;
    PxyHeader *pack;
    void *block;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 1) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 1", "../cfePlugIn.euc.c", 394);
    }
    x2_cfeActors[x2_cfeEntryCount].actor = x2_cfeLoadActorObject(x2_vmArgGet(handle, 1));
    if (x2_cfeActors[x2_cfeEntryCount].actor == 0) {
        x2_assertFailed("actor[numActor].pAct", "../cfePlugIn.euc.c", 398);
    }
    actor = x2_cfeActors[x2_cfeEntryCount].actor;
    pack = actor->rsrc[XAct_Rsrc_MDL];
    x2_cfeActors[x2_cfeEntryCount].playStart = actor->motion[0].range[0];
    x2_cfeActors[x2_cfeEntryCount].playEnd = actor->motion[0].range[1];
    x2_cfeActors[x2_cfeEntryCount].drawMode = 6;
    if (pack != 0 && pack->geometryCount != 0) {
        block = x2_GameResBufferAlloc(pack->geometryCount * sizeof(CfeFlagRecord));
        x2_cfeActors[x2_cfeEntryCount].records = block;
        memset(block, 0, pack->geometryCount * sizeof(CfeFlagRecord));
    } else {
        x2_cfeActors[x2_cfeEntryCount].records = 0;
    }
    x2_cfeEntryCount++;
    return 1;
}

int x2_cfeCmdLoadMotion(SbThread *handle) {
    char buffer[0x80];
    void *data;
    int slot;
    int index;
    int kind;
    struct XenoActor **slotActor;
    struct XenoActor *actor;

    data = 0;
    if (x2_VM_PLUGIN_CNT_GET(handle) != 3) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 3", "../cfePlugIn.euc.c", 430);
    }
    slot = x2_vmArgGet(handle, 1);
    index = x2_vmArgGet(handle, 2);
    kind = x2_vmArgGet(handle, 3);
    strcpy(buffer, x2_vmKeyedEntryGet(handle, kind));
    x2_GameResLoadName(buffer, &data, 0, 0);
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    if (data != 0) {
        slotActor = &x2_cfeActors[slot].actor;
        actor = *slotActor;
        actor->rsrc[XAct_Rsrc_XAP + index] = data;
        if (index == 0) {
            x2_XenoActorSetModeInSlot(actor, 0, 0);
            x2_XenoActorSetSelector(*slotActor, 0);
        }
    }
    return 1;
}

/* The initial scale of a command (1, 1, 1). */
const AlignedVector4 x2_cfeUnitScale = {1.0f, 1.0f, 1.0f, 1.0f};

/* Script command `cfe.ldEf` (2 or 3 arguments): starts the effect of the next command of cfeEffects (page index
 * and offset; the 3-argument form also gives the bank flag) and sets the command's position and
 * rotation to the origin and its scale to cfeUnitScale. */
int x2_cfeCmdLoadEffect(SbThread *handle) {
    AlignedVector4 position;
    AlignedVector4 rotation;
    AlignedVector4 scale;
    CfeEffect *command;

    memset(&position, 0, sizeof(position));
    position.w = 1.0f;
    memset(&rotation, 0, sizeof(rotation));
    rotation.w = 1.0f;
    scale = x2_cfeUnitScale;
    command = &x2_cfeEffects[x2_cfeCommandCount];
    if (x2_VM_PLUGIN_CNT_GET(handle) == 2) {
        command->page_index = x2_vmArgGet(handle, 1);
        command->page_offset = x2_vmArgGet(handle, 2);
        x2_sefStartEffectKeyDefault(0, (command->page_index << CFE_PAGE_SHIFT) | command->page_offset | CFE_BANK_PLAIN);
    } else if (x2_VM_PLUGIN_CNT_GET(handle) == 3) {
        command->flag = x2_vmArgGet(handle, 1);
        command->page_index = x2_vmArgGet(handle, 2);
        command->page_offset = x2_vmArgGet(handle, 3);
        if (command->flag != 0) {
            x2_sefStartEffectKeyDefault(0,
                                     (command->page_index << CFE_PAGE_SHIFT) | command->page_offset | CFE_BANK_FLAGGED);
        } else {
            x2_sefStartEffectKeyDefault(0,
                                     (command->page_index << CFE_PAGE_SHIFT) | command->page_offset | CFE_BANK_PLAIN);
        }
    }
    QuadwordCopy(&command->position, &position);
    QuadwordCopy(&command->rotation, &rotation);
    QuadwordCopy(command->scale, &scale);
    x2_cfeCommandCount++;
    return 1;
}

/* Script command `cfe.ldMp` (1 argument): loads resource argument 1 as the object of the next group; when its
 * pack has a part pack, the group gets it, its matrices and one cleared record per geometry. */
int x2_cfeCmdLoadMap(SbThread *handle) {
    CfeMap *group;
    XenoActor *object;
    PxyHeader *pack;
    PxyHeader *parts;
    int offset;
    CfeEvalRecord *records;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 1) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 1", "../cfePlugIn.euc.c", 502);
    }
    object = x2_cfeLoadResourceObject(x2_vmArgGet(handle, 1));
    pack = object->rsrc[XAct_Rsrc_MDL];
    offset = pack->subPackOffset;
    group = &x2_cfeMaps[x2_cfeGroupCount];
    group->object = object;
    /* subPackOffset is a byte offset from the pack. */
    parts = (PxyHeader *)((unsigned char *)pack + offset);
    if (offset != 0) {
        group->parts = parts;
        /* entryMatrixOffset is a byte offset from the part pack. */
        group->matrices = (Matrix4 *)((unsigned char *)parts + parts->entryMatrixOffset);
        records = x2_GameResBufferAlloc(parts->geometryCount * sizeof(CfeEvalRecord));
        group = &x2_cfeMaps[x2_cfeGroupCount];
        group->records = records;
        memset(records, 0, group->parts->geometryCount * sizeof(CfeEvalRecord));
    } else {
        group->parts = 0;
        group->matrices = 0;
        group->records = 0;
    }
    x2_cfeMapInitRecords(&x2_cfeMaps[x2_cfeGroupCount]);
    x2_cfeGroupCount++;
    return 1;
}


int x2_cfeCmdLoadMapCollision(SbThread *handle) {
    char buffer[0x40];
    void *data;
    int slot;
    char *text;

    data = 0;
    slot = x2_vmArgGet(handle, 1);
    text = x2_vmKeyedEntryGet(handle, x2_vmArgGet(handle, 2));
    sprintf(buffer, "motion/cfevent/%s", text);
    x2_GameResLoadName(buffer, &data, 0, 0);
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    x2_cfeMaps[slot].collision = data;
    return 1;
}

const char x2_cfeMovieOpenFailedText[24] = "failed movie open\n";

/* Script command `cfe.ldMnt` (1 argument): opens the movie named by argument 1 in the next entry of
 * cfeMonitors: reads the file into a new block (walking the block table when the allocation
 * fails), opens it and allocates its two frame buffers. */
int x2_cfeCmdLoadMonitor(SbThread *handle) {
    CfeMonitor *entry = &x2_cfeMonitors[x2_cfeEvalEntryCount];
    unsigned int slot;

    strcpy(entry->name, x2_vmKeyedEntryGet(handle, x2_vmArgGet(handle, 1)));
    x2_xglMovieInfoInit(&entry->movie);
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    entry->movie.sourceSize = x2_xglCdGetFileSize(entry->name);
    entry->movie.source = x2_GameResBufferAlloc(entry->movie.sourceSize);
    if (entry->movie.source == 0) {
        /* An empty walk to the first unused slot; the result is not used. */
        for (slot = 1; slot < GAME_RES_BLOCK_COUNT - 1 && x2_gameResBlockTable[slot + 1].owner != -1; slot++) {
        }
    }
    do {
    } while (x2_xglCdServiceIfPending() != 0);
    x2_xglCdReadFile(entry->name, entry->movie.source, 0, CD_NOTIFY_DUMMY);
    entry->movie.loop = 1;
    /* assert(!"failed movie open
") inside `if (xglMovieOpen(...) != 0)`: the string is the assert's own
     * condition, so the test of cfeMovieOpenFailedText is the assert. */
    if (x2_xglMovieOpen(&entry->movie, 0) != 0 && x2_cfeMovieOpenFailedText != 0) {
        x2_assertFailed("!\"failed movie open\\n\"", "../cfePlugIn.euc.c", 604);
    }
    entry->movie.imageAddress[0] = x2_GameResBufferAlloc(entry->movie.imageQwords * 16 + 0x20);
    entry->movie.imageAddress[1] = x2_GameResBufferAlloc(entry->movie.imageQwords * 16 + 0x20);
    x2_cfeEvalEntryCount++;
    return 1;
}

int x2_cfeCmdLoadDev(void) {
    return 1;
}

int x2_cfeCmdLoadSound(SbThread *handle) {
    int count;
    CfeSndRecord *record;
    char *text;

    text = x2_vmKeyedEntryGet(handle, x2_vmArgGet(handle, 1));
    strcpy(x2_cfeSndRecords[x2_cfeSndRecordCount].name, text);
    count = x2_cfeSndRecordCount;
    record = &x2_cfeSndRecords[count];
    count = count + 1;
    x2_cfeSndRecordCount = count;
    x2_seBgmNameSet(record->name);
    return 1;
}

extern int x2_cfePaused;
extern int x2_cfeStartDelay;

/* The position the parked record actors are moved to before they are released. */
const AlignedVector4 x2_cfeParkedPosition = {99999.0f, 99999.0f, 99999.0f, 1.0f};

/* The uwamonoRecords entries and the two flags this command sets on every used record. */
#define CFE_RECORD_COUNT MAP_RECORD_COUNT
#define CFE_RECORD_FLAG_400000 0x400000
#define CFE_RECORD_FLAG_800000 0x800000

/* Script command `cfe.init`: ends the map scene for a cut scene. Waits for the CD, resets the messages, the
 * font, the path slot and the sound levels, restarts the cut-scene state, releases the actors of the
 * player and part records (moved to cfeParkedPosition first) and marks every used record, then frees all
 * actors and resets the camera and the fade. */
int x2_cfeCmdInit(SbThread *handle) {
    AlignedVector4 parked;
    int i;

    do {
    } while (x2_xglCdServiceIfPending() != 0);
    x2_msgResetAll();
    x2_xglFontLoad(0, CD_NOTIFY_CURRENT);
    x2_resPlayerSlotUpdate(-3);
    x2_xglMovieInit();
    x2_cfePaused = 0;
    x2_cfeStartDelay = 0;
    x2_soundSlotSetPause(0, 0);
    x2_soundSlotSetPause(1, 0);
    x2_cfeInit();
    x2_cfeEntryCount = 0;
    x2_tiGlobalCollClearHandle();
    x2_pxyTickScaleDouble = 0;
    x2_studioSceneFlagSet();
    x2_gameWork.control |= CONTROL_CFE_NO_FADE | CONTROL_CFE_SCENE;
    for (i = 0; i < CFE_RECORD_COUNT; i++) {
        switch (x2_uwamonoRecords[i].kind) {
        case 0: break;
        case 4:
        case 5:
            parked = x2_cfeParkedPosition;
            QuadwordCopy(&x2_uwamonoRecords[i].body.actor->position, &parked);
            QuadwordCopy(&x2_uwamonoRecords[i].position, &parked);
            QuadwordCopy(&x2_uwamonoRecords[i].moveFrom, &parked);
            QuadwordCopy(&x2_uwamonoRecords[i].moveTo, &parked);
            x2_XenoActorRelease(x2_uwamonoRecords[i].body.actor);
            x2_uwamonoRecords[i].body.actor = 0;
            /* fall through */
        case 1:
        case 2:
        case 3:
        case 6:
        default:
            x2_uwamonoRecords[i].flags |= CFE_RECORD_FLAG_400000;
            x2_uwamonoRecords[i].flags |= CFE_RECORD_FLAG_800000;
            break;
        }
    }
    x2_XenoActorReleaseAll();
    x2_XenoActorPoolInitDefault();
    x2_xglStudioGetCamera2(0)->state = 1;
    x2_fadeClear();
    return 1;
}

/* Script command `cfe.stKyAt` (5 arguments): sets key `key` of track `sub` (CFE_ACTOR_TRACK_*) of actor `index` to
 * the 8.8 value. Lists 3 to 5 hold angles (cfeListSetAngleLinear / cfeListSetAngle), the others plain values
 * (cfeListSetValueLinear / cfeListSetValue); the linear forms are used when `linear` is set. */
int x2_cfeCmdSetActorKey(SbThread *handle) {
    int index;
    int sub;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 5) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 5", "../cfePlugIn.euc.c", 756);
    }
    index = x2_vmArgGet(handle, 1);
    sub = x2_vmArgGet(handle, 2);
    key = x2_vmArgGet(handle, 3);
    linear = x2_vmArgGet(handle, 4);
    value = x2_vmArgGet(handle, 5);
    if (sub >= 3 && sub < 6) {
        if (linear != 0) {
            x2_cfeListSetAngleLinear(&x2_cfeActors[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        } else {
            x2_cfeListSetAngle(&x2_cfeActors[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        }
    } else {
        if (linear != 0) {
            x2_cfeListSetValueLinear(&x2_cfeActors[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        } else {
            x2_cfeListSetValue(&x2_cfeActors[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        }
    }
    return 1;
}

/* Script command `cfe.stKyAtHd` (5 arguments): sets key `key` of head track `sub` of actor `index`
 * (CFE_ACTOR_HEAD_*) to the 8.8 value, with flag
 * linear (cfeListSetValueLinear) when `linear` is set. */
int x2_cfeCmdSetActorHeadKey(SbThread *handle) {
    int index;
    int sub;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 5) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 5", "../cfePlugIn.euc.c", 795);
    }
    index = x2_vmArgGet(handle, 1);
    sub = x2_vmArgGet(handle, 2);
    key = x2_vmArgGet(handle, 3);
    linear = x2_vmArgGet(handle, 4);
    value = x2_vmArgGet(handle, 5);
    if (linear != 0) {
        x2_cfeListSetValueLinear(&x2_cfeActors[index].headTrack[sub], key, CFE_FIXED_TO_FLOAT(value));
    } else {
        x2_cfeListSetValue(&x2_cfeActors[index].headTrack[sub], key, CFE_FIXED_TO_FLOAT(value));
    }
    return 1;
}

/* Script command `cfe.stKyAtPrts` (6 arguments): sets key `key` of track `column` of flag record `row` of entry `entry`
 * to the 8.8 value (linear through cfeListSetValueLinear when `linear` is set), then walks that track to its
 * end. */
int x2_cfeCmdSetActorPartKey(SbThread *handle) {
    int entry;
    int row;
    int column;
    int key;
    int linear;
    int value;
    CfeTrackNode *node;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 6) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 6", "../cfePlugIn.euc.c", 821);
    }
    entry = x2_vmArgGet(handle, 1);
    row = x2_vmArgGet(handle, 2);
    column = x2_vmArgGet(handle, 3);
    key = x2_vmArgGet(handle, 4);
    linear = x2_vmArgGet(handle, 5);
    value = x2_vmArgGet(handle, 6);
    if (linear != 0) {
        x2_cfeListSetValueLinear(&x2_cfeActors[entry].records[row].track[column], key, CFE_FIXED_TO_FLOAT(value));
    } else {
        x2_cfeListSetValue(&x2_cfeActors[entry].records[row].track[column], key, CFE_FIXED_TO_FLOAT(value));
    }
    for (node = x2_cfeActors[entry].records[row].track[column]; node != 0; node = node->next) {
    }
    return 1;
}

/* Script command `cfe.stKyCm` (4 arguments): fetches the studio camera and sets key `key` of camera track `index`
 * (CFE_CAMERA_TRACK_*) to the 8.8 value in `mode`; lists 3 to 5 go through cfeListSetAngleKeyMode, the others
 * through cfeListSetKeyMode. */
int x2_cfeCmdSetCameraKey(SbThread *handle) {
    int index;
    int mode;
    int key;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 4) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 4", "../cfePlugIn.euc.c", 856);
    }
    index = x2_vmArgGet(handle, 1);
    key = x2_vmArgGet(handle, 2);
    mode = x2_vmArgGet(handle, 3);
    value = x2_vmArgGet(handle, 4);
    x2_xglStudioGetCamera(&x2_cfeCamera.eval.camera, 0);
    if (index >= 3 && index < 6) {
        x2_cfeListSetAngleKeyMode(&x2_cfeCamera.eval.track[index], mode, key, CFE_FIXED_TO_FLOAT(value));
    } else {
        x2_cfeListSetKeyMode(&x2_cfeCamera.eval.track[index], mode, key, CFE_FIXED_TO_FLOAT(value));
    }
    return 1;
}

/* Script command `cfe.stKyEf` (5 arguments): sets key `key` of track `sub` (CFE_COMMAND_TRACK_*) of command `index`
 * to the 8.8 value. Lists 3 to 5 hold angles (cfeListSetAngleLinear / cfeListSetAngle), the others plain values
 * (cfeListSetValueLinear / cfeListSetValue); the linear forms are used when `linear` is set. */
int x2_cfeCmdSetEffectKey(SbThread *handle) {
    int index;
    int sub;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 5) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 5", "../cfePlugIn.euc.c", 896);
    }
    index = x2_vmArgGet(handle, 1);
    sub = x2_vmArgGet(handle, 2);
    key = x2_vmArgGet(handle, 3);
    linear = x2_vmArgGet(handle, 4);
    value = x2_vmArgGet(handle, 5);
    if (sub >= 3 && sub < 6) {
        if (linear != 0) {
            x2_cfeListSetAngleLinear(&x2_cfeEffects[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        } else {
            x2_cfeListSetAngle(&x2_cfeEffects[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        }
    } else {
        if (linear != 0) {
            x2_cfeListSetValueLinear(&x2_cfeEffects[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        } else {
            x2_cfeListSetValue(&x2_cfeEffects[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        }
    }
    return 1;
}

/* Script command `cfe.stKyLgt` (5 arguments): sets key `key` of track `sub` (CFE_LIGHT_TRACK_*) of light `index` to
 * the 8.8 value. Lists 3 to 5 hold angles (cfeListSetAngleLinear / cfeListSetAngle), the others plain values
 * (cfeListSetValueLinear / cfeListSetValue); the linear forms are used when `linear` is set. */
int x2_cfeCmdSetLightKey(SbThread *handle) {
    int index;
    int sub;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 5) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 5", "../cfePlugIn.euc.c", 933);
    }
    index = x2_vmArgGet(handle, 1);
    sub = x2_vmArgGet(handle, 2);
    key = x2_vmArgGet(handle, 3);
    linear = x2_vmArgGet(handle, 4);
    value = x2_vmArgGet(handle, 5);
    if (sub >= 3 && sub < 6) {
        if (linear != 0) {
            x2_cfeListSetAngleLinear(&x2_cfeLights[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        } else {
            x2_cfeListSetAngle(&x2_cfeLights[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        }
    } else {
        if (linear != 0) {
            x2_cfeListSetValueLinear(&x2_cfeLights[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        } else {
            x2_cfeListSetValue(&x2_cfeLights[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
        }
    }
    return 1;
}

/* Script command `cfe.stKyMp` (6 or 5 arguments): sets key `key` of a list of group `group` to the 8.8 value. With
 * 6 arguments the list is source `sub` of the record of part `part` (sources 3 to 5 hold angles),
 * with 5 the group's own list `sub`; the linear forms are used when `linear` is set. */
int x2_cfeCmdSetMapKey(SbThread *handle) {
    int group;
    int part;
    int sub;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) == 6) {
        group = x2_vmArgGet(handle, 1);
        part = x2_vmArgGet(handle, 2);
        sub = x2_vmArgGet(handle, 3);
        key = x2_vmArgGet(handle, 4);
        linear = x2_vmArgGet(handle, 5);
        value = x2_vmArgGet(handle, 6);
        if (sub >= 3 && sub < 6) {
            if (linear != 0) {
                x2_cfeListSetAngleLinear(&x2_cfeMaps[group].records[part].source[sub], key, CFE_FIXED_TO_FLOAT(value));
            } else {
                x2_cfeListSetAngle(&x2_cfeMaps[group].records[part].source[sub], key, CFE_FIXED_TO_FLOAT(value));
            }
        } else {
            if (linear != 0) {
                x2_cfeListSetValueLinear(&x2_cfeMaps[group].records[part].source[sub], key, CFE_FIXED_TO_FLOAT(value));
            } else {
                x2_cfeListSetValue(&x2_cfeMaps[group].records[part].source[sub], key, CFE_FIXED_TO_FLOAT(value));
            }
        }
    } else {
        group = x2_vmArgGet(handle, 1);
        sub = x2_vmArgGet(handle, 2);
        key = x2_vmArgGet(handle, 3);
        linear = x2_vmArgGet(handle, 4);
        value = x2_vmArgGet(handle, 5);
        if (linear != 0) {
            x2_cfeListSetValueLinear(&x2_cfeMaps[group].tracks[sub], key, CFE_FIXED_TO_FLOAT(value));
        } else {
            x2_cfeListSetValue(&x2_cfeMaps[group].tracks[sub], key, CFE_FIXED_TO_FLOAT(value));
        }
    }
    return 1;
}

/* Script command `cfe.stKyFog` (4 arguments): sets key `key` of fog track `index` (cfeFog.source) to the 8.8
 * value, linear (cfeListSetValueLinear) when `linear` is set. */
int x2_cfeCmdSetFogKey(SbThread *handle) {
    int index;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 4) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 4", "../cfePlugIn.euc.c", 1021);
    }
    index = x2_vmArgGet(handle, 1);
    key = x2_vmArgGet(handle, 2);
    linear = x2_vmArgGet(handle, 3);
    value = x2_vmArgGet(handle, 4);
    if (linear != 0) {
        x2_cfeListSetValueLinear(&x2_cfeFog.source[index], key, CFE_FIXED_TO_FLOAT(value));
    } else {
        x2_cfeListSetValue(&x2_cfeFog.source[index], key, CFE_FIXED_TO_FLOAT(value));
    }
    return 1;
}

/* Script command `cfe.stKyMnt` (5 arguments): sets key `key` of track `sub` of monitor `index` (cfeMonitors)
 * (140 per row) to the 8.8 value, linear (cfeListSetValueLinear) when
 * `linear` is set. */
int x2_cfeCmdSetMonitorKey(SbThread *handle) {
    int index;
    int sub;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 5) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 5", "../cfePlugIn.euc.c", 1047);
    }
    index = x2_vmArgGet(handle, 1);
    sub = x2_vmArgGet(handle, 2);
    key = x2_vmArgGet(handle, 3);
    linear = x2_vmArgGet(handle, 4);
    value = x2_vmArgGet(handle, 5);
    if (linear != 0) {
        x2_cfeListSetValueLinear(&x2_cfeMonitors[index].source[sub], key, CFE_FIXED_TO_FLOAT(value));
    } else {
        x2_cfeListSetValue(&x2_cfeMonitors[index].source[sub], key, CFE_FIXED_TO_FLOAT(value));
    }
    return 1;
}

/* Script command `cfe.stKyScrEff` (5 arguments): sets key `key` of track `sub` (CFE_SLOT_SOURCE_*) of screen effect
 * `index` (6 per row) to the 8.8 value, linear (cfeListSetValueLinear) when `linear` is set. */
int x2_cfeCmdSetScreenEffectKey(SbThread *handle) {
    int index;
    int sub;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 5) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 5", "../cfePlugIn.euc.c", 1073);
    }
    index = x2_vmArgGet(handle, 1);
    sub = x2_vmArgGet(handle, 2);
    key = x2_vmArgGet(handle, 3);
    linear = x2_vmArgGet(handle, 4);
    value = x2_vmArgGet(handle, 5);
    if (linear != 0) {
        x2_cfeListSetValueLinear(&x2_cfeScreenEffects[index].source[sub], key, CFE_FIXED_TO_FLOAT(value));
    } else {
        x2_cfeListSetValue(&x2_cfeScreenEffects[index].source[sub], key, CFE_FIXED_TO_FLOAT(value));
    }
    return 1;
}

/* Script command `cfe.stKySnd` (5 arguments): sets key `key` of track `sub` (CFE_SND_TRACK_*) of sound `index`
 * (20 per row) to the 8.8 value, linear (cfeListSetValueLinear) when
 * `linear` is set. */
int x2_cfeCmdSetSoundKey(SbThread *handle) {
    int index;
    int sub;
    int key;
    int linear;
    int value;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 5) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 5", "../cfePlugIn.euc.c", 1099);
    }
    index = x2_vmArgGet(handle, 1);
    sub = x2_vmArgGet(handle, 2);
    key = x2_vmArgGet(handle, 3);
    linear = x2_vmArgGet(handle, 4);
    value = x2_vmArgGet(handle, 5);
    if (linear != 0) {
        x2_cfeListSetValueLinear(&x2_cfeSndRecords[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
    } else {
        x2_cfeListSetValue(&x2_cfeSndRecords[index].track[sub], key, CFE_FIXED_TO_FLOAT(value));
    }
    return 1;
}

/* One 0x44C-byte message record of cfeMessages (cfeCmdAllocMessages allocates them). */
typedef struct CfeMessageRecord {
    int firstFrame;   /* +0x000: script argument 2, the first frame the text is shown */
    int endFrame;     /* +0x004: script argument 3, the frame it is gone again */
    int soundSlot;    /* +0x008: script argument 5 (5-argument form only), the sound slot */
    char text[0x400]; /* +0x00C */
    char name[0x40];  /* +0x40C: script argument 4 (5-argument form), else empty */
} CfeMessageRecord;

extern CfeMessageRecord *x2_cfeMessages;

/* Script command `cfe.allocMes` (1 argument): allocates and clears argument 1 message records for cfeMessages. */
int x2_cfeCmdAllocMessages(SbThread *handle) {
    int count;
    int size;

    if (x2_VM_PLUGIN_CNT_GET(handle) != 1) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 1", "../cfePlugIn.euc.c", 1124);
    }
    count = x2_vmArgGet(handle, 1);
    size = count * sizeof(CfeMessageRecord);
    if (count <= 0) {
        return 1;
    }
    x2_cfeMessages = x2_GameResBufferAlloc(size);
    if (x2_cfeMessages == 0) {
        x2_assertFailed("message", "../cfePlugIn.euc.c", 1131);
    }
    memset(x2_cfeMessages, 0, size);
    return 1;
}

extern int x2_cfeMessageCount;
extern const char x2_cfeEmptyName[];

/* Script command `cfe.setMes` (3 or 5 arguments): fills the next message record with the unescaped, laid-out text
 * of argument 1 and arguments 2 and 3; the 5-argument form also sets the name (argument 4) and the
 * sound slot (argument 5). */
int x2_cfeCmdSetMessage(SbThread *handle) {
    CfeMessageRecord *record = &x2_cfeMessages[x2_cfeMessageCount];

    if (x2_VM_PLUGIN_CNT_GET(handle) == 3) {
        memset(record->text, 0, sizeof(record->text));
        x2_cfeMesUnescape(record->text, x2_vmKeyedEntryGet(handle, x2_vmArgGet(handle, 1)));
        x2_cfeMesLayoutText(record->text);
        record->firstFrame = x2_vmArgGet(handle, 2);
        record->endFrame = x2_vmArgGet(handle, 3);
        /* The empty name: the original copies the one byte of the empty string cfeEmptyName (an inlined
         * strcpy). */
        record->name[0] = x2_cfeEmptyName[0];
        x2_cfeMessageCount++;
    } else if (x2_VM_PLUGIN_CNT_GET(handle) == 5) {
        memset(record->text, 0, sizeof(record->text));
        x2_cfeMesUnescape(record->text, x2_vmKeyedEntryGet(handle, x2_vmArgGet(handle, 1)));
        x2_cfeMesLayoutText(record->text);
        record->firstFrame = x2_vmArgGet(handle, 2);
        record->endFrame = x2_vmArgGet(handle, 3);
        x2_cfeMesUnescape(record->name, x2_vmKeyedEntryGet(handle, x2_vmArgGet(handle, 4)));
        record->soundSlot = x2_vmArgGet(handle, 5);
        x2_cfeMessageCount++;
    }
    return 1;
}

int x2_cfeCmdSetMessageScr(void) {
    return 1;
}

int x2_cfeCmdSetStartFrame(SbThread *handle) {
    int value;
    if (x2_VM_PLUGIN_CNT_GET(handle) != 1) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 1", "../cfePlugIn.euc.c", 1201);
    }
    value = x2_vmArgGet(handle, 1);
    x2_cfeRangeSetMin(value);
    return 1;
}

int x2_cfeCmdSetEndFrame(SbThread *handle) {
    int value;
    if (x2_VM_PLUGIN_CNT_GET(handle) != 1) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 1", "../cfePlugIn.euc.c", 1217);
    }
    value = x2_vmArgGet(handle, 1);
    x2_cfeRangeSetMax(value);
    return 1;
}

void x2_cfeSoundSlotStartWait(const char *file, int id) {
    int status;

    x2_soundSlotSetPause(id, 1);
    x2_soundSlotSetVolume(id, -1, 0);
    x2_adxSetSlotFile(id, file);
    /* PORT: wait only while priming (DECINFO=1 / PREP=2) so a missing or refused ADX stream
     * (ERROR=6 / STOP=0 / -1) cannot deadlock the cutscene. */
    while ((status = x2_soundSlotStatus(id)) == 1 || status == 2) {
        x2_xglSleep();
    }
}

/* The running fade (nonzero while a fade is under way). */

extern const char x2_cfeMesFontSettings[];

/* Frames after the start of the cut scene before start can pause it, and the sound of pausing. */
#define CFE_PAUSE_DELAY 31
#define CFE_PAUSE_SOUND 0x2000011
/* Triangle while paused jumps this many frames ahead (past the end of any cut scene). */
#define CFE_SKIP_FRAMES 30000
/* The subtitle line: one line low on the screen, two or more lines higher up. */
#define CFE_SUBTITLE_Y 370
#define CFE_SUBTITLE_Y2 348
#define CFE_SUBTITLE_COLOR 0xFFFFFF
/* The slot value scale for effectRequestToCommand; kinds 0x22 and 0x23 take 0.03 of it as kinds 0x1A and 0x1B. */
#define CFE_SLOT_SCALE 16777215.0f
#define CFE_SLOT_SHORT 0.03f

/* Script command `cfe.stFrm` (1 argument): one frame of the cut scene at the time in argument 1. Start pauses and
 * resumes (triangle while paused skips 30000 frames ahead), the cut scene is evaluated (camera, directions, nodes,
 * groups, commands, entries, slots, sound) and drawn with its subtitles, and the time to continue with is returned:
 * one frame later unless paused. */
/* A sample as the word the effect command takes: the original converted the float with its
 * processor's instruction, which gives the nearest end of the integer range for a value outside it. */
static unsigned int cfeSampleWord(float sample) {
    return (unsigned int)zgs_vec_to_fixed(sample, 0);
}

/*
 * PORT: the event scene between two logic frames. The scene runs a frame of its tracks once per logic
 * frame (cfeCmdStepFrame), at the time that the script gives it, one tick later on each logic frame
 * while it plays. A picture that shows the part r below 1 of a logic frame shows what only the draw
 * reads of the scene as its tracks give it at the time r of the way from the scene's frame of the
 * logic frame before to this one, as Episode I samples the curves of its event camera between two
 * logic frames: the light rows, the fog, the colour scale and the part matrices of the scene's maps
 * and the place of its monitors, and the curve of the camera between the poses of the two logic
 * frames (x2_cfeStepCameraCurve). Values without a track, and the values that the tracks give by
 * steps (switches, modes, counts), keep the logic frame's. The shown values go into the draw only
 * (x2_cfeStepShowPut, before the draws and before the render step) and the logic frame's come back
 * after the render step (x2_cfeStepShowTake), each only while it still holds the value put in, so
 * the game's code only ever sees the logic frame's values. A scene frame that does not follow the
 * one of the logic frame before by one tick (the first frame, a pause, the skip to the end) shows
 * the logic frame's values. The scene's actors and effects are shown between two logic frames by
 * their own systems, its monitors are drawn again by every picture of the logic frame.
 */
static uint64_t cfeStepFrameLogic = ~(uint64_t)0;
/* The time of the scene's frame of cfeStepFrameLogic, and whether it follows the frame of the logic
 * frame before by one tick. */
static int cfeStepTime;
static int cfeStepPaired;
/* The camera's tracks were evaluated by the scene's frame, and by the frame before it. */
static int cfeStepCamera;
static int cfeStepCameraBefore;
/* The monitors wait for the render step of the picture (cfeStepMonitorsDraw). */
static int cfeStepMonitorsDue;

static XglLightSet cfeStepLightLogic;
static XglLightSet cfeStepLightShown;
static int cfeStepLightPut;
static Vector4 cfeStepFogLogic[2];
static Vector4 cfeStepFogShown[2];
static int cfeStepFogPut;
static Vector4 cfeStepColorLogic;
static Vector4 cfeStepColorShown;
static int cfeStepColorPut;
#define CFE_STEP_PARTS 256
static struct {
    Matrix4 *at;
    Matrix4 logic;
    Matrix4 shown;
} cfeStepParts[CFE_STEP_PARTS];
static int cfeStepPartCount;

/* The camera's tracks cut at the time: their move in the tick to it is far larger than in the tick
 * before (x2_xglStudioStepCuts). A logic frame in which the scene cuts shows all of it at once. */
static int cfeStepCameraCuts(int time) {
    float values[3][7];
    int i;
    int k;

    for (i = 0; i < 3; i++) {
        for (k = 0; k < 7; k++) {
            values[i][k] = x2_cfeCamera.eval.track[k] != 0
                               ? x2_cfeTrackSampleAt(x2_cfeCamera.eval.track[k], (float)(time - 2 + i))
                               : 0.0f;
        }
    }
    return x2_xglStudioStepCuts(values[0], values[1], values[2]);
}

/* The request of a screen-effect slot: the kind, the word and the strength that the effect command
 * takes (x2_effectRequestToCommand), and the logic frame whose scene frame made it. */
typedef struct CfeSlotRequest {
    unsigned int kind;
    unsigned int arg;
    unsigned int value;
    uint64_t logic;
} CfeSlotRequest;

static CfeSlotRequest cfeStepSlots[3] = {{0, 0, 0, ~(uint64_t)0}, {0, 0, 0, ~(uint64_t)0}, {0, 0, 0, ~(uint64_t)0}};

static void cfeSlotRequestOf(const CfeScreenEffect *slot, CfeSlotRequest *request) {
    if (slot->effectKind == 0x22) {
        request->kind = 0x1A;
        request->arg = cfeSampleWord(slot->sample_float * CFE_SLOT_SCALE * CFE_SLOT_SHORT);
    } else if (slot->effectKind == 0x23) {
        request->kind = 0x1B;
        request->arg = cfeSampleWord(slot->sample_float * CFE_SLOT_SCALE * CFE_SLOT_SHORT);
    } else {
        request->kind = (unsigned int)slot->effectKind;
        request->arg = cfeSampleWord(slot->sample_float * CFE_SLOT_SCALE);
    }
    request->value = (unsigned int)slot->sample_int;
}

/* The request of slot i as its tracks give it at the time: the kind stays the logic frame's, and a
 * slot whose kind changed in the tick to the scene's frame has no way between the two and gives 0. */
static int cfeSlotRequestAt(int i, float time, CfeSlotRequest *request) {
    CfeScreenEffect shown = x2_cfeScreenEffects[i];
    CfeTrackNode *kind = shown.source[CFE_SLOT_SOURCE_RESULT_INT];

    if (kind != 0 && (int)x2_cfeTrackSampleStep(kind, cfeStepTime - 1) != shown.effectKind) {
        return 0;
    }
    if (shown.source[CFE_SLOT_SOURCE_SAMPLE_FLOAT] != 0) {
        shown.sample_float = x2_cfeTrackSampleAt(shown.source[CFE_SLOT_SOURCE_SAMPLE_FLOAT], time);
    }
    if (shown.source[CFE_SLOT_SOURCE_SAMPLE_INT] != 0) {
        shown.sample_int = (int)x2_cfeTrackSampleAt(shown.source[CFE_SLOT_SOURCE_SAMPLE_INT], time);
    }
    cfeSlotRequestOf(&shown, request);
    return 1;
}

/* The time that a picture at the part r of the logic frame `logic` shows the scene at; 0 when it
 * shows the logic frame's values. */
static int cfeStepShownTime(uint64_t logic, float r, float *time) {
    if (!cfeStepPaired || logic != cfeStepFrameLogic || !(r < 1.0f)) {
        return 0;
    }
    *time = (float)(cfeStepTime - 1) + r;
    return 1;
}

/* The light set at the time: the logic frame's set with the colours and directions of the light
 * rows from their tracks. */
static void cfeStepLightAt(XglLightSet *light, float time) {
    int i;
    int k;

    *light = x2_cfeLightSet;
    for (i = 0; i < 4; i++) {
        CfeLight *row = &x2_cfeLights[i];
        float angles[3];
        int turned = 0;

        if (row->color != 0) {
            float *color = (float *)((char *)light + ((char *)row->color - (char *)&x2_cfeLightSet));

            for (k = 0; k < 3; k++) {
                if (row->track[CFE_LIGHT_TRACK_COLOR + k] != 0) {
                    color[k] = x2_cfeTrackSampleAt(row->track[CFE_LIGHT_TRACK_COLOR + k], time);
                }
            }
        }
        for (k = 0; k < 3; k++) {
            angles[k] = row->angles[k];
            if (row->track[CFE_LIGHT_TRACK_ANGLE + k] != 0) {
                angles[k] = x2_cfeTrackSampleAt(row->track[CFE_LIGHT_TRACK_ANGLE + k], time);
                turned = 1;
            }
        }
        if (turned && row->direction != 0) {
            x2_cfeDirectionFromAngles((float *)((char *)light + ((char *)row->direction - (char *)&x2_cfeLightSet)),
                                      angles);
        }
    }
}

/* The fog's colour and distances at the time (cfeGlobalEvaluate's float tracks). */
static void cfeStepFogAt(Vector4 fog[2], float time) {
    int k;

    fog[0] = x2_cfeFog.evaluated[0];
    fog[1] = x2_cfeFog.evaluated[1];
    for (k = 0; k < 7; k++) {
        if (x2_cfeFog.source[k] != 0) {
            float value = x2_cfeTrackSampleAt(x2_cfeFog.source[k], time);

            if (k < 3) {
                (&fog[0].x)[k] = value;
            } else {
                (&fog[1].x)[k - 3] = value;
            }
        }
    }
}

/* The matrix of a part of a scene's map at the time: its record's tracks sampled into a copy of it.
 * Parts toggled on/off via scale (< 0.05 on either tick) snap to the logic frame instead of shrinking/growing. */
static int cfeStepPartAt(const CfeEvalRecord *record, float time, Matrix4 matrix) {
    CfeEvalRecord shown = *record;
    int moved = 0;
    int k;

    for (k = 6; k < 9; k++) {
        float curScale = record->evaluated[2].component[k - 6];
        float prevScale = record->source[k] != 0
                              ? x2_cfeTrackSampleAt(record->source[k], (float)(cfeStepTime - 1))
                              : curScale;
        if (__builtin_fabsf(curScale) < 0.05f || __builtin_fabsf(prevScale) < 0.05f) {
            return 0;
        }
    }
    for (k = 0; k < 9; k++) {
        if (record->source[k] != 0) {
            shown.evaluated[k / 3].component[k % 3] = x2_cfeTrackSampleAt(record->source[k], time);
            moved = 1;
        }
    }
    if (moved) {
        x2_cfeRecordBuildMatrix(&shown, matrix);
    }
    return moved;
}

/* The colour scale that the scene's frame gave the model library (the last shown map in
 * cfeGroupTableEvaluate's order), with the map's index; -1 for none. */
static int cfeStepColorMap(void) {
    int map = -1;
    int i;

    for (i = 0; i < x2_cfeGroupCount; i++) {
        if (x2_cfeMaps[i].tracks[3] != 0 && !(x2_cfeMaps[i].object->drawFlags & 0x4)) {
            map = i;
        }
    }
    return map;
}

void x2_cfeStepShowPut(void) {
    float time;
    int i;
    int j;

    if (!cfeStepShownTime(x2_xglStepLogicFrame(), x2_StepShown, &time)) {
        return;
    }
    if (!cfeStepLightPut) {
        cfeStepLightLogic = *x2_pxyDefaultLight();
        cfeStepLightAt(&cfeStepLightShown, time);
        x2_pxySetDefaultLight(&cfeStepLightShown);
        cfeStepLightPut = 1;
    }
    if (x2_cfeFog.fogEnabled != 0 && !cfeStepFogPut &&
        (x2_cfeFog.source[7] == 0 || (int)x2_cfeTrackSampleStep(x2_cfeFog.source[7], cfeStepTime - 1) != 0)) {
        x2_nmlModelGlobalFogGet(&cfeStepFogLogic[0], &cfeStepFogLogic[1]);
        cfeStepFogAt(cfeStepFogShown, time);
        x2_nmlModelSetGlobalFogDist(cfeStepFogShown[1].x, cfeStepFogShown[1].y, cfeStepFogShown[1].z,
                                    cfeStepFogShown[1].w);
        x2_nmlModelSetGlobalFogCol(&cfeStepFogShown[0]);
        x2_nmlModelGlobalFogGet(&cfeStepFogShown[0], &cfeStepFogShown[1]);
        cfeStepFogPut = 1;
    }
    if (cfeStepPartCount == 0) {
        for (i = 0; i < x2_cfeGroupCount; i++) {
            if (x2_cfeMaps[i].parts == 0) {
                continue;
            }
            if (x2_cfeMaps[i].tracks[3] != 0 &&
                (int)x2_cfeTrackSampleStep(x2_cfeMaps[i].tracks[3], cfeStepTime - 1) != 0) {
                continue;
            }
            for (j = 0; j < x2_cfeMaps[i].parts->geometryCount && cfeStepPartCount < CFE_STEP_PARTS; j++) {
                Matrix4 *at = &x2_cfeMaps[i].matrices[j];

                if (!cfeStepPartAt(&x2_cfeMaps[i].records[j], time, cfeStepParts[cfeStepPartCount].shown)) {
                    continue;
                }
                cfeStepParts[cfeStepPartCount].at = at;
                memcpy(cfeStepParts[cfeStepPartCount].logic, *at, sizeof(Matrix4));
                memcpy(*at, cfeStepParts[cfeStepPartCount].shown, sizeof(Matrix4));
                cfeStepPartCount++;
            }
        }
    }
}

/* The monitors of the scene at the place that the picture shows them: drawn by every picture of the
 * logic frame, after the cameras of the picture have moved. Rewinding and playing stay with the
 * scene's frame. */
static void cfeStepMonitorsDraw(uint64_t logic) {
    float time;
    int shown;
    int i;

    shown = cfeStepShownTime(logic, x2_StepShown, &time);
    for (i = 0; i < x2_cfeEvalEntryCount; i++) {
        CfeMonitor *entry = &x2_cfeMonitors[i];
        Vector4Elements logicValues[3];
        int k;

        if (__builtin_fabsf(entry->evaluated[2].vector.x) < 0.05f || __builtin_fabsf(entry->evaluated[2].vector.y) < 0.05f ||
            __builtin_fabsf(entry->evaluated[2].vector.z) < 0.05f) {
            continue;
        }
        memcpy(logicValues, entry->evaluated, sizeof(logicValues));
        if (shown) {
            /* Do not interpolate a monitor in from hidden (scale < 0.05 at the previous tick):
             * cutscenes swap between alternate monitor clips (e.g. talking vs idle) by toggling
             * scale from 0 to full size in one tick, so interpolating from 0 causes a 1-tick
             * shrink/fade glitch at frame rates above 30 FPS. */
            int wasVisible = 1;
            for (k = 6; k < 9; k++) {
                float prevScale = entry->source[k] != 0
                                      ? x2_cfeTrackSampleAt(entry->source[k], (float)(cfeStepTime - 1))
                                      : entry->evaluated[2].component[k - 6];
                if (__builtin_fabsf(prevScale) < 0.05f) {
                    wasVisible = 0;
                    break;
                }
            }
            if (wasVisible) {
                for (k = 0; k < 9; k++) {
                    if (entry->source[k] != 0) {
                        entry->evaluated[k / 3].component[k % 3] = x2_cfeTrackSampleAt(entry->source[k], time);
                    }
                }
            }
        }
        x2_cfeEntryDrawMovie(entry);
        memcpy(entry->evaluated, logicValues, sizeof(logicValues));
    }
}

int x2_cfeStepMonitorsLater(void) {
    if (x2_StepShown < 1.0f && zstep_active()) {
        cfeStepMonitorsDue = 1;
        return 1;
    }
    return 0;
}

void x2_cfeStepShowRender(void) {
    const uint64_t logic = x2_xglStepPictureLogicFrame();
    float time;
    int map;


    if (cfeStepMonitorsDue && logic == cfeStepFrameLogic && (x2_gameWork.control & CONTROL_CFE_SCENE)) {
        cfeStepMonitorsDraw(logic);
    }
    cfeStepMonitorsDue = 0;
    if (!cfeStepShownTime(logic, x2_StepShown, &time) || cfeStepColorPut) {
        return;
    }
    map = cfeStepColorMap();
    if (map < 0 || memcmp(&x2_pxyGlobalColor, &x2_cfeMaps[map].colorScale, sizeof(Vector4)) != 0 ||
        (x2_cfeMaps[map].tracks[3] != 0 &&
         (int)x2_cfeTrackSampleStep(x2_cfeMaps[map].tracks[3], cfeStepTime - 1) != 0)) {
        return;
    }
    cfeStepColorLogic = x2_pxyGlobalColor;
    cfeStepColorShown = cfeStepColorLogic;
    for (int k = 0; k < 3; k++) {
        if (x2_cfeMaps[map].tracks[k] != 0) {
            (&cfeStepColorShown.x)[k] = x2_cfeTrackSampleAt(x2_cfeMaps[map].tracks[k], time);
        }
    }
    x2_pxyGlobalColor = cfeStepColorShown;
    cfeStepColorPut = 1;
}

void x2_cfeStepShowTake(void) {
    int i;

    if (cfeStepLightPut && memcmp(x2_pxyDefaultLight(), &cfeStepLightShown, sizeof(XglLightSet)) == 0) {
        x2_pxySetDefaultLight(&cfeStepLightLogic);
    }
    cfeStepLightPut = 0;
    if (cfeStepFogPut) {
        Vector4 fog[2];

        x2_nmlModelGlobalFogGet(&fog[0], &fog[1]);
        if (memcmp(fog, cfeStepFogShown, sizeof(fog)) == 0) {
            x2_nmlModelGlobalFogPut(&cfeStepFogLogic[0], &cfeStepFogLogic[1]);
        }
    }
    cfeStepFogPut = 0;
    if (cfeStepColorPut && memcmp(&x2_pxyGlobalColor, &cfeStepColorShown, sizeof(Vector4)) == 0) {
        x2_pxyGlobalColor = cfeStepColorLogic;
    }
    cfeStepColorPut = 0;
    for (i = 0; i < cfeStepPartCount; i++) {
        if (memcmp(*cfeStepParts[i].at, cfeStepParts[i].shown, sizeof(Matrix4)) == 0) {
            memcpy(*cfeStepParts[i].at, cfeStepParts[i].logic, sizeof(Matrix4));
        }
    }
    cfeStepPartCount = 0;
}

void x2_cfeStepShowSlots(void) {
    const uint64_t logic = x2_xglStepPictureLogicFrame();
    CfeSlotRequest shown;
    float time;
    int i;

    if (!(x2_gameWork.control & CONTROL_CFE_SCENE) || !cfeStepShownTime(logic, x2_StepShown, &time)) {
        return;
    }
    for (i = 0; i < 3; i++) {
        const CfeSlotRequest *request = &cfeStepSlots[i];

        if (request->logic != logic || request->kind == 0 || !cfeSlotRequestAt(i, time, &shown)) {
            continue;
        }
        if (shown.arg == request->arg && shown.value == request->value) {
            continue;
        }
        /* Only records that still hold what the request of the logic frame wrote. */
        if (x2_recordShowBankIntact(i)) {
            x2_effectRequestToCommand(i, shown.kind, shown.arg, shown.value);
        }
    }
}

static float cfeWrapAngle(float angle) {
    const float pi = 3.14159265f;
    const float twoPi = 6.28318531f;

    while (angle > pi) {
        angle -= twoPi;
    }
    while (angle < -pi) {
        angle += twoPi;
    }
    return angle;
}

void x2_cfeStepCameraCurve(const XglCamera *camera, float r, float position[3], float rotation[3], float *fov) {
    float time;
    int k;

    if (camera != x2_cfeCamera.eval.camera || !cfeStepCamera || !cfeStepCameraBefore ||
        !cfeStepShownTime(x2_xglStepLogicFrame(), r, &time)) {
        return;
    }
    for (k = 0; k < 7; k++) {
        CfeTrackNode *track = x2_cfeCamera.eval.track[k];
        float before;
        float now;
        float bend;

        if (track == 0) {
            continue;
        }
        before = x2_cfeTrackSampleAt(track, (float)(cfeStepTime - 1));
        now = x2_cfeTrackSampleAt(track, (float)cfeStepTime);
        if (k < 3) {
            bend = x2_cfeTrackSampleAt(track, time) - (before * (1.0f - r) + now * r);
            position[k] += bend;
        } else if (k < 6) {
            const float sample = x2_cfeTrackSampleAt(track, time);
            const float step = cfeWrapAngle(now - before);
            const float delta = cfeWrapAngle(sample - before);

            bend = cfeWrapAngle(delta - step * r);
            rotation[k - 3] += bend;
        } else {
            bend = x2_cfeTrackSampleAt(track, time) - (before * (1.0f - r) + now * r);
            *fov += bend;
        }
    }
}

/* PORT: the pose check (X2_STEP_POSE): the values that the scene's tracks give at the part that the
 * pieces reached at the boundary of the logic frame must be the scene's values of the logic frame
 * before. */
static unsigned int cfeStepChecks;

void x2_cfeStepAudit(unsigned long long logic, float reached) {
    XglLightSet light;
    Vector4 fog[2];
    float time;
    int i;
    int j;

    if (!cfeStepPaired || cfeStepFrameLogic + 1 != logic || !(x2_gameWork.control & CONTROL_CFE_SCENE)) {
        return;
    }
    time = (float)(cfeStepTime - 1) + reached;
    cfeStepLightAt(&light, time);
    if (memcmp(&light, &x2_cfeLightSet, sizeof(light)) != 0) {
        x2_step_pose_mismatch(X2_STEP_POSE_EVENT, 0, cfeStepFrameLogic, reached, 0.0f, 0.0f);
    }
    cfeStepFogAt(fog, time);
    if (memcmp(fog, x2_cfeFog.evaluated, sizeof(fog)) != 0) {
        x2_step_pose_mismatch(X2_STEP_POSE_EVENT, 1, cfeStepFrameLogic, reached, 0.0f, 0.0f);
    }
    for (i = 0; i < x2_cfeGroupCount; i++) {
        for (j = 0; x2_cfeMaps[i].parts != 0 && j < x2_cfeMaps[i].parts->geometryCount; j++) {
            Matrix4 matrix;

            if (cfeStepPartAt(&x2_cfeMaps[i].records[j], time, matrix) &&
                memcmp(matrix, x2_cfeMaps[i].matrices[j], sizeof(Matrix4)) != 0) {
                x2_step_pose_mismatch(X2_STEP_POSE_EVENT, 2 + i, cfeStepFrameLogic, reached, 0.0f, 0.0f);
            }
        }
    }
    /* The requests of the screen-effect slots at the end of the logic frame are the scene frame's. */
    for (i = 0; i < 3; i++) {
        CfeSlotRequest shown;

        if (cfeStepSlots[i].logic == cfeStepFrameLogic && cfeStepSlots[i].kind != 0 &&
            cfeSlotRequestAt(i, time, &shown) &&
            (shown.arg != cfeStepSlots[i].arg || shown.value != cfeStepSlots[i].value)) {
            x2_step_pose_mismatch(X2_STEP_POSE_EVENT, 7 + i, cfeStepFrameLogic, reached,
                                  (float)shown.value - (float)cfeStepSlots[i].value, 0.0f);
        }
    }
    /* The camera's curve adds nothing at the end of the logic frame. */
    for (i = 0; cfeStepCamera && cfeStepCameraBefore && i < 7; i++) {
        CfeTrackNode *track = x2_cfeCamera.eval.track[i];

        if (track != 0 && x2_cfeTrackSampleAt(track, time) != x2_cfeTrackSampleAt(track, (float)cfeStepTime)) {
            x2_step_pose_mismatch(X2_STEP_POSE_EVENT, 6, cfeStepFrameLogic, reached, 0.0f, 0.0f);
        }
    }
    x2_step_pose_count(X2_STEP_POSE_EVENT, ++cfeStepChecks);
}

int x2_cfeStepIsCut(void) {
    return (x2_gameWork.control & CONTROL_CFE_SCENE) != 0 &&
           cfeStepFrameLogic == x2_xglStepLogicFrame() && !cfeStepPaired;
}

int x2_cfeDrawAgain(void) {
    if (cfeStepFrameLogic != x2_xglStepLogicFrame()) {
        return 0;
    }
    if (!cfeStepPaired) {
        x2_StepShown = 1.0f;
    }
    x2_pxySetDefaultLight(&x2_cfeLightSet);
    if (x2_cfeFog.fogEnabled != 0) {
        x2_nmlModelSetGlobalFogDist(x2_cfeFog.evaluated[1].x, x2_cfeFog.evaluated[1].y, x2_cfeFog.evaluated[1].z,
                                 x2_cfeFog.evaluated[1].w);
        x2_nmlModelSetGlobalFogCol(&x2_cfeFog.evaluated[0]);
    }
    /* PORT: the scene at the part of the logic frame that the picture shows, and its monitors. */
    x2_cfeStepShowPut();
    if (x2_cfeEvalEntryCount != 0) {
        cfeStepMonitorsDue = 1;
    }
    x2_XenoActorDisp();
    if (x2_cfePaused == 0) {
        x2_sefExecEffect();
    }
    return 1;
}

int x2_cfeCmdStepFrame(SbThread *handle) {
    CfeActor *entry;
    int time;
    int i;
    int y;
    /* PORT: the scene's frame of the logic frame before (x2_cfeStepShowPut). */
    const uint64_t logicBefore = cfeStepFrameLogic;
    const int timeBefore = cfeStepTime;

    cfeStepFrameLogic = x2_xglStepLogicFrame();

    if (x2_VM_PLUGIN_CNT_GET(handle) != 1) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 1", "../cfePlugIn.euc.c", 1250);
    }
    while (x2_xglCdServiceIfPending() != 0) {
    }
    time = x2_vmArgGet(handle, 1);
    cfeStepTime = time;
    cfeStepPaired = logicBefore + 1 == cfeStepFrameLogic && timeBefore + 1 == time;
    cfeStepCameraBefore = cfeStepPaired && cfeStepCamera;
    cfeStepCamera = 0;
    x2_cfeRangeSetValue(time);
    if (x2_cfeStartDelay != 0) {
        x2_cfeStartDelay--;
    }
    if (x2_cfeRangeGetValue() - x2_cfeRangeGetMin() >= CFE_PAUSE_DELAY && x2_sRender.fade_update_callback == 0 &&
        (x2_PadData[0].pressed & PAD_START)) {
        x2_cfeStartDelay = 2;
        x2_cfePaused = x2_cfePaused == 0;
        x2_seVoiceStartDefault(CFE_PAUSE_SOUND);
        if (x2_cfePaused != 0) {
            x2_xglClockSampleDayTime();
        }
    }
    if (x2_cfeMessageCount > 0 && time == x2_cfeRangeGetMin() && strcmp(x2_cfeMessages->name, x2_cfeEmptyName) != 0) {
        x2_cfeSoundSlotStartWait(x2_cfeMessages->name, x2_cfeMessages->soundSlot);
    }

    x2_freecam_restore(); /* PORT: the game's pose over the field's free camera (x2_freecam.h) */
    if (x2_cfePaused == 0) {
        x2_cfeCameraEvaluate(time, 0);
        cfeStepCamera = !(x2_cfeCamera.eval.flags & CFE_CAMERA_HELD);
        if (cfeStepCamera && cfeStepCameraBefore && cfeStepCameraCuts(time)) {
            cfeStepPaired = 0;
        }
    }
    x2_cfeLightTableEvaluate(time);
    x2_cfeGlobalEvaluate(time);
    x2_cfeActorTableEvaluate(time);
    x2_cfeGroupTableEvaluate(time);
    x2_cfeCommandTableEvaluate(time);
    x2_cfeGlobalEvaluate(time);
    x2_cfeEntryTableEvaluate(time);
    x2_cfeSlotTableEvaluate(time);
    x2_cfeSndTableEvaluate(time);
    x2_pxySetDefaultLight(&x2_cfeLightSet);
    if (x2_cfeFog.fogEnabled != 0) {
        x2_nmlModelSetGlobalFogDist(x2_cfeFog.evaluated[1].x, x2_cfeFog.evaluated[1].y, x2_cfeFog.evaluated[1].z,
                                 x2_cfeFog.evaluated[1].w);
        x2_nmlModelSetGlobalFogCol(&x2_cfeFog.evaluated[0]);
    }
    for (i = 0; i < x2_cfeEntryCount; i++) {
        entry = &x2_cfeActors[i];
        if (entry->flags & CFE_ACTOR_LOOK_ENABLED) {
            x2_XenoActorSetFocusTarget(entry->actor, &entry->lookTarget);
        }
        x2_cfeDampDirOffset(entry->actor, entry->dampOffset);
    }
    if (time == x2_cfeRangeGetMin()) {
        x2_fadeReset();
        x2_fadeStartIn(30);
    }
    for (i = 0; i < x2_cfeMessageCount; i++) {
        if (x2_cfeMessages[i].firstFrame <= time && time < x2_cfeMessages[i].endFrame && x2_cfeMessages[i].firstFrame == time &&
            strcmp(x2_cfeMessages[i].name, x2_cfeEmptyName) != 0 && x2_cfePaused == 0) {
            x2_soundSlotSetPause(x2_cfeMessages[i].soundSlot, 0);
        }
    }
    for (i = 0; i < x2_cfeMessageCount; i++) {
        if (x2_cfeMessages[i].firstFrame <= time && time < x2_cfeMessages[i].endFrame &&
            (x2_SaveData.caption_all != 0 || (!x2_release_is_japanese() && x2_cfeMessages[i].text[0] == ' '))) {
            if (x2_release_is_japanese()) {
                y = 390 - 36 * x2_cfeStrCountChar(x2_cfeMessages[i].text, '\n');
            } else {
                y = CFE_SUBTITLE_Y;
                if (x2_cfeStrCountChar(x2_cfeMessages[i].text, '\n') >= 2) {
                    y = CFE_SUBTITLE_Y2;
                }
            }
            x2_xglFontPrint(0, y, CFE_SUBTITLE_COLOR, cfeMesFontSettings());
            x2_xglFontPrintDirect(x2_cfeMessages[i].text);
        }
    }
    if (x2_cfePaused != 0) {
        x2_xglClockAccumulate();
        x2_recordUpdatesHold();
        x2_XenoActorSetHoldFlag();
        x2_soundSlotSetPause(0, 1);
        x2_soundSlotSetPause(1, 1);
        x2_seSetMuted(1, 1);
        if ((x2_PadData[0].pressed & PAD_TRIANGLE) && x2_cfeStartDelay == 0) {
            x2_PadData[0].pressed &= ~PAD_TRIANGLE;
            x2_cfePaused = 0;
            x2_XenoActorClearHoldFlag();
            cfeStepFrameLogic = ~(uint64_t)0;
            time += CFE_SKIP_FRAMES;
            x2_soundSlotStop(0);
            x2_soundSlotStop(1);
            x2_soundSlotSetPause(0, 0);
            x2_soundSlotSetPause(1, 0);
            x2_seSetMuted(1, 0);
            x2_seVolumeSet(0, 0);
            x2_seVoiceStartDefault(CFE_PAUSE_SOUND);
            x2_sefKillEffect(-1);
            return time;
        }
        x2_pauseDrawScreen();
    } else {
        if (x2_PadData[0].pressed & PAD_START) {
            x2_soundSlotSetPause(0, 0);
            x2_soundSlotSetPause(1, 0);
            x2_seSetMuted(1, 0);
            x2_XenoActorClearHoldFlag();
        }
        time++;
    }
    if (x2_PadData[0].pressed & PAD_START) {
        if ((x2_PadData[0].held & PAD_SOFT_RESET_HELD) == PAD_SOFT_RESET_HELD) {
            x2_gameWork.control |= CONTROL_SOFT_RESET;
        }
    }
    for (i = 0; i < 3; i++) {
        CfeSlotRequest *request = &cfeStepSlots[i];

        if ((unsigned int)(x2_cfeScreenEffects[i].effectKind - 1) < 2 && x2_cfeScreenEffects[i].sample_int > 0) {
            x2_fadeClear();
        }
        cfeSlotRequestOf(&x2_cfeScreenEffects[i], request);
        x2_effectRequestToCommand(i, request->kind, request->arg, request->value);
        /* PORT: the request and the records it wrote, for the pictures between two logic frames. */
        request->logic = cfeStepFrameLogic;
        x2_recordShowKeepBank(i);
    }
    x2_cfeEntryTableUpdate(x2_cfePaused);
    x2_XenoActorDoit();
    /* PORT: keep the logic frame's cameras before XenoActorDisp so model/map culling uses the
     * exact picture camera that pxyFlush draws with, and snap camera and actors on CFE cuts. */
    x2_xglStudioStepKeep(cfeStepFrameLogic);
    if (!cfeStepPaired || x2_xglStudioStepCut(0)) {
        cfeStepPaired = 0;
        x2_frame_camera_cut();
        x2_StepShown = 1.0f;
    }
    /* PORT: the scene at the part of the logic frame that the picture shows. */
    x2_cfeStepShowPut();
    x2_xglStudioStepShow(x2_StepShown);
    x2_XenoActorDisp();
    /* PORT: restore the logic camera before x2_sefExecEffect and returning to the script VM / field
     * loop; game_data.c re-applies the picture camera right before x2_xglSleepFrame. */
    x2_xglStudioStepRestore();
    if (x2_cfePaused == 0) {
        x2_sefExecEffect();
    }
    return time;
}

/* Script command `cfe.stFdIn`: starts no fade; it only kills every running sound effect (sefKillEffect(-1)). */
int x2_cfeCmdKillEffects(SbThread *handle) {
    if (x2_VM_PLUGIN_CNT_GET(handle) != 1) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 1", "../cfePlugIn.euc.c", 1456);
    }
    x2_sefKillEffect(-1);
    return 1;
}

int x2_cfeCmdFadeOut(SbThread *handle) {
    int value;
    if (x2_VM_PLUGIN_CNT_GET(handle) != 1) {
        x2_assertFailed("VM_PLUGIN_CNT_GET() == 1", "../cfePlugIn.euc.c", 1475);
    }
    value = x2_vmArgGet(handle, 1);
    x2_fadeStartOut(value);
    return 1;
}

/* The record flag the cut-scene end clears on the current record. */
#define CFE_RECORD_FLAG_2 0x2

/* Script command `cfe.destroy`: ends a cut scene. Stops both sound slots and the owned effects, copies the shown
 * frame to the drawn one, clears the scene control bits and the current record's flag 0x2, frees the
 * message records, the group and entry buffers, the collision, wind, actors and resource slots, and
 * gives the player and part records new actors. */
/* PORT: the frame that the end of a cut scene hands over, held as a frozen copy for each picture
 * of the rest of its logic frame (x2_xglSleepFinish). Do not re-submit 3D models on top of SHOWN,
 * because effects have already been killed and post-processing glow is not re-run. */
static void cfeDestroyDrawAgain(void) {
    x2_xglRenderClearDepth();
    x2_xglRenderCopyDisp2Draw();
}

int x2_cfeCmdDestroy(SbThread *handle) {
    int i;
    int current;

    x2_soundSlotStop(0);
    x2_soundSlotStop(1);
    x2_sefKillEffect(-1);
    x2_xglRenderClearDepth();
    /* The original waited here for the graphics transfers to finish. */
    x2_xglRenderCopyDisp2Draw();
    /* PORT: the cut scene's last picture shows its whole logic frame. */
    x2_pxyFrameSettingsKeep();
    x2_xglSleepFinish(cfeDestroyDrawAgain);
    x2_xglSleep();
    x2_xglRenderCopyDisp2Draw();
    current = x2_uwamonoCurrentIndex;
    x2_gameWork.control &= ~CONTROL_CFE_SCENE;
    x2_uwamonoRecords[current].flags &= ~CFE_RECORD_FLAG_2;
    x2_gameWork.control &= ~CONTROL_CFE_NO_FADE;
    if (x2_cfeMessages != 0) {
        x2_GameResBlockFreeByBuffer(x2_cfeMessages);
        x2_cfeMessages = 0;
    }
    for (i = 0; i < x2_cfeGroupCount; i++) {
        if (x2_cfeMaps[i].records != 0) {
            x2_GameResBlockFreeByBuffer(x2_cfeMaps[i].records);
        }
        x2_GameResBlockFreeByOwner(x2_cfeMaps[i].object->kind);
    }
    x2_cfeGroupCount = 0;
    for (i = 0; i < x2_cfeEvalEntryCount; i++) {
        if (x2_cfeMonitors[i].movie.source != 0) {
            x2_GameResBlockFreeByBuffer(x2_cfeMonitors[i].movie.source);
        }
        if (x2_cfeMonitors[i].movie.imageAddress[0] != 0) {
            x2_GameResBlockFreeByBuffer(x2_cfeMonitors[i].movie.imageAddress[0]);
        }
        if (x2_cfeMonitors[i].movie.imageAddress[1] != 0) {
            x2_GameResBlockFreeByBuffer(x2_cfeMonitors[i].movie.imageAddress[1]);
        }
    }
    x2_cfeEvalEntryCount = 0;
    x2_tiGlobalCollClearHandle();
    x2_tiWindDisableAll();
    x2_XenoActorReleaseAll();
    x2_GameResourceReset();
    x2_resPlayerSlotsReset();
    for (i = 0; i < CFE_RECORD_COUNT; i++) {
        switch (x2_uwamonoRecords[i].kind) {
        case 4:
        case 5: x2_uwamonoRecords[i].body.actor = x2_XenoActorAlloc(); break;
        }
    }
    x2_xglFontLoad(1, CD_NOTIFY_CURRENT);
    x2_pxyResetLightToDefault();
    return 1;
}

const char x2_cfeNativeNameDestroy[8] = "destroy";
const char x2_cfeNativeNameStEndFrm[16] = "stEndFrm";
const char x2_cfeNativeNameStStrtFrm[16] = "stStrtFrm";
const char x2_cfeNativeNameSetMesScr[16] = "setMesScr";
const char x2_cfeNativeNameSetMes[8] = "setMes";
const char x2_cfeNativeNameAllocMes[16] = "allocMes";
const char x2_cfeNativeNameStKySnd[8] = "stKySnd";
const char x2_cfeNativeNameStKyScrEff[16] = "stKyScrEff";
const char x2_cfeNativeNameStKyMnt[8] = "stKyMnt";
const char x2_cfeNativeNameStKyFog[8] = "stKyFog";
const char x2_cfeNativeNameStKyMp[8] = "stKyMp";
const char x2_cfeNativeNameStKyLgt[8] = "stKyLgt";
const char x2_cfeNativeNameStKyEf[8] = "stKyEf";
const char x2_cfeNativeNameStKyCm[8] = "stKyCm";
const char x2_cfeNativeNameStKyAtPrts[16] = "stKyAtPrts";
const char x2_cfeNativeNameStKyAtHd[16] = "stKyAtHd";
const char x2_cfeNativeNameStKyAt[8] = "stKyAt";
const char x2_cfeNativeNameStFrm[8] = "stFrm";
const char x2_cfeNativeNameStFdOut[8] = "stFdOut";
const char x2_cfeNativeNameStFdIn[8] = "stFdIn";
const char x2_cfeNativeNameLdSnd[8] = "ldSnd";
const char x2_cfeNativeNameLdDev[8] = "ldDev";
const char x2_cfeNativeNameLdMnt[8] = "ldMnt";
const char x2_cfeNativeNameLdMpDev[8] = "ldMpDev";
const char x2_cfeNativeNameLdMp[8] = "ldMp";
const char x2_cfeNativeNameLdEf[8] = "ldEf";
const char x2_cfeNativeNameLdMt[8] = "ldMt";
const char x2_cfeNativeNameLdAt[8] = "ldAt";
const char x2_cfeNativeNameInit[8] = "init";

int x2_cfePaused = 0;
int x2_cfeStartDelay = 0;
int x2_cfeMessageCount = 0;
CfeMessageRecord *x2_cfeMessages = 0;
const char x2_cfePlugInName[16] = "cfe";

SbNativeMethod x2_cfePlugInTable[30] = {
    {x2_cfeNativeNameInit, x2_cfeCmdInit},
    {x2_cfeNativeNameLdAt, x2_cfeCmdLoadActor},
    {x2_cfeNativeNameLdMt, x2_cfeCmdLoadMotion},
    {x2_cfeNativeNameLdEf, x2_cfeCmdLoadEffect},
    {x2_cfeNativeNameLdMp, x2_cfeCmdLoadMap},
    {x2_cfeNativeNameLdMpDev, x2_cfeCmdLoadMapCollision},
    {x2_cfeNativeNameLdMnt, x2_cfeCmdLoadMonitor},
    {x2_cfeNativeNameLdDev, x2_cfeCmdLoadDev},
    {x2_cfeNativeNameLdSnd, x2_cfeCmdLoadSound},
    {x2_cfeNativeNameStFdIn, x2_cfeCmdKillEffects},
    {x2_cfeNativeNameStFdOut, x2_cfeCmdFadeOut},
    {x2_cfeNativeNameStFrm, x2_cfeCmdStepFrame},
    {x2_cfeNativeNameStKyAt, x2_cfeCmdSetActorKey},
    {x2_cfeNativeNameStKyAtHd, x2_cfeCmdSetActorHeadKey},
    {x2_cfeNativeNameStKyAtPrts, x2_cfeCmdSetActorPartKey},
    {x2_cfeNativeNameStKyCm, x2_cfeCmdSetCameraKey},
    {x2_cfeNativeNameStKyEf, x2_cfeCmdSetEffectKey},
    {x2_cfeNativeNameStKyLgt, x2_cfeCmdSetLightKey},
    {x2_cfeNativeNameStKyMp, x2_cfeCmdSetMapKey},
    {x2_cfeNativeNameStKyFog, x2_cfeCmdSetFogKey},
    {x2_cfeNativeNameStKyMnt, x2_cfeCmdSetMonitorKey},
    {x2_cfeNativeNameStKyScrEff, x2_cfeCmdSetScreenEffectKey},
    {x2_cfeNativeNameStKySnd, x2_cfeCmdSetSoundKey},
    {x2_cfeNativeNameAllocMes, x2_cfeCmdAllocMessages},
    {x2_cfeNativeNameSetMes, x2_cfeCmdSetMessage},
    {x2_cfeNativeNameSetMesScr, x2_cfeCmdSetMessageScr},
    {x2_cfeNativeNameStStrtFrm, x2_cfeCmdSetStartFrame},
    {x2_cfeNativeNameStEndFrm, x2_cfeCmdSetEndFrame},
    {x2_cfeNativeNameDestroy, x2_cfeCmdDestroy},
    {0, 0},
};

void x2_cfeRegisterPlugIn(void) {
    x2_sbNativeOwnerAdd(x2_cfePlugInName, x2_cfePlugInTable);
}

const char x2_cfeEmptyName[8] = {0};
