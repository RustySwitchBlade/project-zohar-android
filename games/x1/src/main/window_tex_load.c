#include "main/menu_pages_draw.h"
#include "main/step_loop.h"
#include "common.h"
#include "shared.h"
#include "main/window_tex_load.h"
#include "window_tex_load.h"
#include "main/file.h"
#include "main/party.h"
#include "main/xgl_camera.h"
#include "x1_autosave.h"
#include "x1_boot.h"
#include "x1_nml.h"
#include "x1_overlay.h"
#include "x1_picture.h"
#include "x1_resource.h"

#define GAME_LOOP_FLAG_UMN GAME_FLAG_UMN /* the menu is open */

#define MENU_WORK_SIZE 0x500000       /* GameResourceWorkAlloc request */
#define MENU_MODEL_WORK_SIZE 0x480000 /* leading part given to the model pool */
#define MENU_WORK_END_SIZE 0x10000U
#define MENU_UMN_DATABASE_SIZE 0xd00
#define MENU_TEX_ASYNC_FLAG 0x10000 /* WindowTexLoad request: load asynchronously */
#define MENU_TEX_SLOT_MASK 0xffff

/* The background colour as the four bytes endBackTexDraw reads (red, green,
 * blue, alpha) and as the named channels MenuBgTaskMain writes. */
typedef union {
    struct {
        unsigned char r;
        unsigned char g;
        unsigned char b;
        unsigned char a;
    };
    unsigned char rgba[4];
} MenuBgColor;

typedef struct {
    unsigned char unmodeled_00[0x34];
    short hp; /* +0x34 */
    short ep; /* +0x36 */
} UnitOrgHpEp;

typedef struct {
    short maxHp; /* +0x00 */
    short maxEp; /* +0x02 */
} UnitMaxHpEp;

/* MainMenu copies the whole light setup as aligned doublewords (ld/sd), so the
 * record carries eight-byte alignment. */
typedef union {
    struct {
        float ambient[4];
        float parallel[3][4];
        float direction[3][4];
    } light;
    unsigned long long words[14];
} MenuLightConfig;

extern MenuWorkState x1_MenuWork;
extern unsigned char x1_MenuKeepSelect[0x64];
extern MenuBgColor x1_MenuBgRgba;
extern XglTaskScheduler *x1_MenuBgTask;
extern int x1_UmnSimulationNo;
extern int x1_MenuScenarioNo;
extern unsigned char *x1_MenuModelWorkTop;
extern UmnGunoRecord *x1_UmnGunoDataBaseTop;
extern short x1_UmnKosmosSpecialBox[4];
extern XglTaskScheduler *x1_MenuTask_XMX;
extern unsigned char *x1_MainMenuWorkEnd;
extern int x1_MenuLoadCount;
extern unsigned char x1_MenuBibrationCount;
extern unsigned char x1_MenuBibrationAct;
extern unsigned char x1_MenuBibrationSpeed;
extern unsigned char x1_MenuBibrationPad;
extern const MenuLightConfig x1_mainMenuLighting;
extern const char x1_mainMenuLabel[];
extern unsigned char x1_defaultCharacterBuffer[4];
extern int x1_MenuDrillCall;
extern int x1_mini_game_no;
extern unsigned char *x1_MenuTairetuModelXtxAddr;
extern unsigned char *x1_MenuTairetuModelLexAddr;
extern unsigned char *x1_MenuTairetuModelPointerXtxAddr;
extern unsigned char *x1_MenuTairetuModelPointerLexAddr;
extern XglTaskScheduler *x1_MenuTask;
extern unsigned char *x1_MenuWinAddr;
extern MenuBgTaskParameters *x1_MenuBgParam;
extern int x1_MenuBgCameraId;
extern StudioCamera *x1_MenuBgKeepCamera;
extern const MenuModelPath x1_tairetuTexturePath;
extern int x1_MenuHddCheck;
extern int x1_debug_flag;
extern const char x1_OpenCloseCfwinPath[32];
extern const char x1_OpenCloseMenu01Path[24];
extern const char x1_OpenCloseMenu02Path[24];
extern XglRenderFadeCallback x1_MenuCfTaiki[8];
extern unsigned char x1_MenuTask_BG[4];
extern unsigned char x1_model_work[4];
extern unsigned char x1_MenuBackRgba[4];

extern void x1_MenuModelDirectSendZClear(void);
/*
 * The second argument here is not a real parameter of dataUnitOrgGet (which
 * takes only the character index): it is whatever value the loop-continue
 * flag below leaves in $a1, which the original compiler passed on for free
 * because the register already held it.
 */
extern void *x1_dataUnitOrgGet(int chrNo);

/* calcTotalParaMenu returns the overlay's parameter record, read here as UnitMaxHpEp. */
extern struct CalcCharParaData *x1_calcTotalParaMenu(int chrNo, int *attack, int *defense);
extern void x1_UmnMain2(int menuId);
extern void x1_UmnkosmosSpecialSet(void);
extern void x1_endPrintDirectFrameCopy(XglPacket *packet, int width, int height);
extern void x1_xglCdLoadOverlay(int overlayId);
extern void *x1_GameResourceGetFreeAddr(void);
extern const char *x1_RES_GetEnemySeName(int index);
extern void x1_xglSoundLoadEffect(const char *name, void *segment, int bank);

static const char *file_name_0[3];

static const char *file_name_0[3] = {x1_OpenCloseCfwinPath, x1_OpenCloseMenu01Path, x1_OpenCloseMenu02Path};

MenuWorkState x1_MenuWork = {0};

/* Twelve consecutive five-byte saved menu-selection records. */
unsigned char x1_MenuKeepSelect[0x64] = {0};

MenuModelUnit *x1_MenuModelOut[4] = {0};

XglRenderFadeCallback x1_MenuCfTaiki[8] = {0, 0, 0, 0, 0, 0, 0, 0};

static unsigned char Menu02Tex[0x40800];

/* MenuWorkEndGet clears and returns this entire 64 KiB work region. */
static _Alignas(16) unsigned char MenuWorkEndTop[MENU_WORK_END_SIZE];

static int original_font_no_1;

/*
 * Loads the window texture for the slot in the low 16 bits of request; bit 16
 * selects an asynchronous load. A non-null buffer becomes the window texture
 * buffer first. Returns the read result for synchronous slot 0 and 1 loads.
 *
 * Slot 0 is the window texture of the field (cfwin), slot 1 the one of the main menu
 * (menu01), both read to the window texture buffer, and slot 2 the second menu texture
 * (menu02) in a buffer of its own. The original uploaded rectangles of the buffer into
 * texture memory before drawing. The port also opens the set's twin for the buffer
 * (x1_picture.h), from which the drawing code takes the pictures.
 */
int x1_WindowTexLoad(unsigned char *buffer, unsigned int request) {
    int texture_slot = request & MENU_TEX_SLOT_MASK;
    unsigned int asynchronous = request >> 16;
    int result = 0;

    if (buffer) {
        x1_MenuWinAddr = buffer;
        x1_endPrintInit();
    }
    switch (texture_slot) {
    case 0:
        result = x1_xglCdReadFile(file_name_0[0], x1_MenuWinAddr, 0, 1);
        x1_picture_set_load(x1_MenuWinAddr, file_name_0[0]);
        break;
    case 1:
        if (!asynchronous)
            result = x1_xglCdReadFile(file_name_0[1], x1_MenuWinAddr, 0, 1);
        else
            x1_MenuLoadFile(file_name_0[1], x1_MenuWinAddr);
        x1_picture_set_load(x1_MenuWinAddr, file_name_0[1]);
        break;
    case 2:
        if (!asynchronous)
            x1_xglCdReadFile(file_name_0[2], Menu02Tex, 0, 1);
        else
            x1_MenuLoadFile(file_name_0[2], Menu02Tex);
        x1_picture_set_load(Menu02Tex, file_name_0[2]);
        break;
    }
    return result;
}

unsigned char *x1_WindowTexAddrGet(int texture_slot) {
    switch (texture_slot) {
    case 0:
    case 1: return x1_MenuWinAddr;
    case 2: return Menu02Tex;
    default: return 0;
    }
}

void *x1_MenuWorkEndGet(void) {
    memset(MenuWorkEndTop, 0, MENU_WORK_END_SIZE);
    return MenuWorkEndTop;
}

/* Empty, and takes nothing. Some menus of the original still passed it the end of the work they had laid out. */
void x1_MenuWorkEndCheck(void) {}

/* Sets the top menu level, clears the other menu_state entries and reset_work[0..6]. */
void x1_ChangeTopLevel(int top_level) {
    int remaining = 6;
    int slot = 0;

    x1_MenuWork.menu_state[1] = top_level;
    x1_MenuWork.menu_state[3] = 0;
    x1_MenuWork.menu_state[0] = 0;
    x1_MenuWork.menu_state[2] = 0;
    do {
        remaining--;
        x1_MenuWork.reset_work[slot] = 0;
        slot++;
    } while (remaining >= 0);
}

void x1_MenuKeepSelectReset(void) {
    int i;

    for (i = 0; i < 12; i++)
        memset(&x1_MenuKeepSelect[i * 5], 0, 5U);
}

/*
 * Moves a vertical menu selection by one on a repeated up or down press and
 * returns the new index. The selection wraps at both ends; a cursor sound
 * plays on a move.
 */
int x1_MenuSelectMove(int selection, int count, int wrap) {
    int movement = 0;

    if (count < 2)
        return selection;

    if (x1_PadData[0].direction_repeated == PAD_UP) {
        if (selection != 0 || wrap || x1_PadData[0].direction_pressed == x1_PadData[0].direction_repeated) {
            movement = -1;
        }
    }
    if (x1_PadData[0].direction_repeated == PAD_DOWN) {
        if (selection != count - 1 || wrap || x1_PadData[0].direction_pressed == x1_PadData[0].direction_repeated)
            movement = 1;
    }
    if (movement) {
        selection += movement;
        if (selection < 0)
            selection = count - 1;
        if (selection > count - 1)
            selection = 0;
        x1_xglSoundEffectNormalID(SE_CURSOR, 0);
    }
    return selection;
}

/*
 * Moves a selection on a four-way repeated press (up -2, left -1, down +2,
 * right +1) and returns the new index. The selection wraps at both ends; a
 * cursor sound plays on a move.
 */
int x1_MenuSelectMove2(int selection, int count) {
    int movement = 0;

    if (count < 2)
        return selection;

    switch (x1_PadData[0].direction_repeated) {
    case PAD_UP: movement = -2; break;
    case PAD_LEFT: movement = -1; break;
    case PAD_DOWN: movement = 2; break;
    case PAD_RIGHT: movement = 1; break;
    }
    if (movement) {
        selection += movement;
        if (selection < 0)
            selection = count - 1;
        if (selection > count - 1)
            selection = 0;
        x1_xglSoundEffectNormalID(SE_CURSOR, 0);
    }
    return selection;
}

/* Moves *current toward *target by about the distance divided by rate, and snaps to the target when that step is zero.
 */
/*
 * In a loop that draws between passes (main/step_loop.h) the pass moves the field and it shows
 * the part of the step that the picture has reached, and a draw run shows that part again
 * without moving it.
 */
void x1_MoveSlide(short *current, short *target, float rate) {
    short current_position;
    short target_position = *target;
    short from;
    float step;
    int movement;

    if (x1_StepDrawRun) {
        x1_StepShownAgain(current);
        return;
    }
    current_position = x1_StepShownLogical(current);
    from = current_position;
    if (current_position == target_position)
        return;

    if (target_position < current_position) {
        step = zgs_console_div((float)(current_position - target_position), rate);
        movement = (int)ZGS_DOUBLE(step + 1.5);
        if (movement < 0)
            movement = 0;
    } else {
        step = zgs_console_div((float)(current_position - target_position), rate);
        movement = (int)ZGS_DOUBLE(step - 1.5);
        if (movement > 0)
            movement = 0;
    }

    switch (movement) {
    case 0: current_position = target_position; break;
    default: current_position = current_position - movement; break;
    }

    *current = current_position;
    *target = target_position;
    x1_StepShownMove(current, from, current_position);
}

/* Moves *current toward *target by step, without passing the target. */
void x1_MoveSlide2(short *current, short *target, short step) {
    short current_position;
    short target_position = *target;
    short from;

    if (x1_StepDrawRun) {
        x1_StepShownAgain(current);
        return;
    }
    current_position = x1_StepShownLogical(current);
    from = current_position;
    if (current_position == target_position)
        return;

    if (target_position < current_position) {
        current_position = current_position - step;
        if (current_position < target_position)
            current_position = target_position;
    } else {
        current_position = current_position + step;
        if (target_position < current_position)
            current_position = target_position;
    }

    *current = current_position;
    *target = target_position;
    x1_StepShownMove(current, from, current_position);
}

/* Load-event callback: event 1 and 4 adjust MenuLoadCount, -1 and -2 set it to the error value. */
static void menuCallback(int event, int value) {
    (void)value;
    switch (event) {
    case 1: ++x1_MenuLoadCount; return;
    case 4: --x1_MenuLoadCount; return;
    case -1: x1_MenuLoadCount = -1; return;
    case -2: x1_MenuLoadCount = -2; break;
    case 0:
    case 2:
    case 3: return;
    default: return;
    }
}

/*
 * Loads font 1 when original_font is set and remembers its number; otherwise
 * loads the remembered font again. An asynchronous load reports to menuCallback, so
 * MenuLoadSync waits for the font and for the reads queued behind it: each read that
 * ends starts the next one in the same turn of the read thread, and the count stays
 * above zero until the queue is empty. The menu's loop draws the formation models only
 * after that wait, so their files are complete before the first draw.
 */
void x1_MenuFontLoad(int original_font, int asynchronous) {
    CdCompletionCallback *notify = 0;

    if (asynchronous)
        notify = menuCallback;
    if (original_font) {
        original_font_no_1 = x1_xglFontLoadCallback(1, notify);
    } else {
        x1_xglFontLoadCallback(original_font_no_1, notify);
        return;
    }
}

/* Reads name into buffer with menuCallback tracking the load count. */
void x1_MenuLoadFile(const char *name, void *buffer) {
    x1_xglCdReadFileCallback(name, buffer, 1, menuCallback);
}

int x1_MenuLoadSync(void) {
    return x1_MenuLoadCount;
}

void x1_MenuLoadInit(void) {
    x1_MenuLoadCount = 0;
}

void x1_MenuLoadEnd(void) {}

/* Cancels a pending read and resets the load count, when one is pending. */
void x1_MenuLoadCancel(void) {
    if (x1_MenuLoadSync() != 0) {
        x1_MenuLoadCount = 0;
        x1_xglCdReadCancel();
    }
}

void x1_MenuBibrationSet(unsigned char pad, unsigned char act, unsigned char speed, unsigned char count) {
    x1_MenuBibrationCount = count;
    x1_MenuBibrationAct = act;
    x1_MenuBibrationSpeed = speed;
    x1_MenuBibrationPad = pad;
}

void x1_MenuBibrationInit(void) {
    x1_MenuBibrationSet(0, 0, 0, 0);
}

void x1_MenuBibrationMain(void) {
    if (x1_MenuBibrationCount) {
        x1_MenuBibrationCount = x1_MenuBibrationCount + 255;
        x1_PadData[x1_MenuBibrationPad].actuator[x1_MenuBibrationAct] = x1_MenuBibrationSpeed;
    }
}

/* Saves the eight final-packet render callbacks into MenuCfTaiki and clears them. */
void x1_MenuCfTaikiPush(void) {
    int index;

    for (index = 0; index < 8; ++index) {
        XglRenderFadeCallback task = x1_sRender.final_packet_callback[index];
        x1_sRender.final_packet_callback[index] = 0;
        x1_MenuCfTaiki[index] = task;
    }
}

/* Restores the eight render callbacks saved by MenuCfTaikiPush. */
void x1_MenuCfTaikiPop(void) {
    int index;

    for (index = 0; index < 8; ++index)
        x1_sRender.final_packet_callback[index] = x1_MenuCfTaiki[index];
}

/*
 * Sets up the menu background task in work, with a copy of the camera it
 * uses. Returns the address just past the saved camera.
 */
unsigned char *x1_MenuBgTaskInit(unsigned char *work, int camera_id) {
    float camera_rotation_x;
    float camera_rotation_z;
    float camera_position_z;
    StudioCamera *saved_end;
    StudioCamera *camera;
    StudioCamera *live_camera;
    StudioCamera *saved_camera;
    MenuBgTaskParameters *param_base;
    unsigned char *color;
    int color_value;
    int color_index;

    x1_MenuBgTask = (XglTaskScheduler *)__builtin_align_up(work, 16);
    work = x1_xglTaskInitial(x1_MenuBgTask, 16, 0);
    param_base = (MenuBgTaskParameters *)__builtin_align_up(work, 128);
    x1_MenuBgParam = param_base;
    live_camera = x1_xglStudioGetCamera2(camera_id);
    /* The copy of the camera is the last member of the parameters (at +0x840 in the
     * original, which computed it from the block's address). */
    x1_MenuBgKeepCamera = &param_base->saved_camera;
    saved_camera = x1_MenuBgKeepCamera;
    saved_end = saved_camera + 1;
    *saved_camera = *live_camera;
    x1_MenuBgCameraId = camera_id;
    camera = x1_xglStudioGetCamera2(camera_id);
    x1_xglCameraInit(camera);
    if (x1_xglStudioGetActiveCamera() == 0)
        camera->active = 1;

    x1_MenuBgParam->camera_id = camera_id;
    x1_MenuBgParam->initialization_values[0] = 0x1b;
    x1_MenuBgParam->initialization_values[1] = 0x1b;
    x1_MenuBgParam->initialization_values[2] = 0x19;
    x1_MenuBgParam->initialization_values[3] = 0x80;
    camera_rotation_x = MENU_BG_CAMERA_ROTATION_X;
    camera_rotation_z = MENU_BG_CAMERA_ROTATION_Z;
    camera_position_z = MENU_BG_CAMERA_POSITION_Z;
    x1_MenuBgParam->rotation_x = camera_rotation_x;
    x1_MenuBgParam->rotation_z = camera_rotation_z;
    x1_MenuBgParam->camera_position_z = camera_position_z;
    x1_MenuBgParam->reset_value = 0;
    x1_tyaMenuBgEntry(x1_MenuBgTask, x1_MenuBgParam);

    color_value = -128;
    color = x1_MenuBgRgba.rgba;
    for (color_index = 2; color_index >= 0; --color_index)
        color[color_index] = color_value;
    return (unsigned char *)saved_end;
}

/* The background's level before the last step: the picture shows the step from it to the level
 * after (main/step_loop.h). */
static unsigned char menuBgLevelFrom;

/* Steps the background colour, draws it and runs the background task. A draw run draws the
 * colour of the last step where the picture has reached and runs the task to draw only. */
void x1_MenuBgTaskMain(void) {
    int level = x1_MenuBgRgba.r + 0xF8;
    unsigned char shown[4];

    if (!x1_StepDrawRun) {
        menuBgLevelFrom = x1_MenuBgRgba.r;
        if (x1_MenuBgRgba.r != 0) {
            x1_MenuBgRgba.r = level;
            x1_MenuBgRgba.g = level;
            x1_MenuBgRgba.b = level;
        }
    }
    if (x1_StepDrawReached >= 1.0f) {
        x1_endBackTexDraw(x1_MenuBgRgba.rgba);
    } else {
        shown[0] = shown[1] = shown[2] =
            (unsigned char)x1_StepBetween(menuBgLevelFrom, x1_MenuBgRgba.r, x1_StepDrawReached);
        shown[3] = x1_MenuBgRgba.rgba[3];
        x1_endBackTexDraw(shown);
    }
    x1_xglTaskExecute(x1_MenuBgTask);
    x1_MenuModelDirectSendZClear();
}

/* Stops the background task and restores the live camera from the saved copy. */
void x1_MenuBgTaskBreak(void) {
    StudioCamera *saved_camera;
    StudioCamera *live_camera;

    x1_MenuBgParam->tasks_finished = -1;
    x1_MenuBgTaskMain();
    live_camera = x1_xglStudioGetCamera2(x1_MenuBgCameraId);
    saved_camera = x1_MenuBgKeepCamera;
    *live_camera = *saved_camera;
    x1_xglCameraSyncPictureWidth(live_camera);
}

/*
 * Loads the tairetu model texture, pointer and lex files into consecutive
 * buffers starting at buffer. Returns the address after the loaded lex data.
 */
/*
 * The four files of the formation display: the scene renderer draws the floor cell
 * (tai00.lex with tai00.xtx) and the member's marker (tai01.lex with tai01.xtx) through the
 * twins registered for the places the files are read to. The twins are registered once no
 * read is left (MenuTairetuTwinsRegister), because the registration reads the model, and the
 * menu's load count can be zero while a read without the menu's callback is ahead of them.
 */
#define MENU_TAIRETU_FILES 4
static struct {
    MenuModelPath name;
    const void *data;
} menuTairetuFiles[MENU_TAIRETU_FILES];
static int menuTairetuFileCount;

/* Starts the read of one formation file and keeps its name and place for its twin. */
static void MenuTairetuLoadFile(const MenuModelPath *filename, unsigned char *buffer) {
    if (menuTairetuFileCount < MENU_TAIRETU_FILES) {
        menuTairetuFiles[menuTairetuFileCount].name = *filename;
        menuTairetuFiles[menuTairetuFileCount].data = buffer;
        menuTairetuFileCount++;
    }
    x1_MenuLoadFile(filename->path, buffer);
}

/* Registers the twins of the formation files whose reads MenuTairetuLoad started, once
 * every read has ended. */
static void MenuTairetuTwinsRegister(void) {
    int i;

    if (menuTairetuFileCount == 0 || x1_xglCdSync() != 0) {
        return;
    }
    for (i = 0; i < menuTairetuFileCount; i++) {
        x1_nml_twin_register_file(menuTairetuFiles[i].name.path, menuTairetuFiles[i].data);
    }
    menuTairetuFileCount = 0;
}

unsigned char *x1_MenuTairetuLoad(unsigned char *buffer, int load_flags) {
    MenuModelPath filename;
    unsigned char *destination;

    (void)load_flags;
    menuTairetuFileCount = 0;
    x1_MenuTairetuModelXtxAddr = __builtin_align_up(buffer, 128);
    filename = x1_tairetuTexturePath;
    filename.path[20] = '0';
    filename.path[22] = 'x';
    filename.path[23] = 't';

    MenuTairetuLoadFile(&filename, x1_MenuTairetuModelXtxAddr);

    destination = x1_MenuTairetuModelXtxAddr + 0x3000;
    filename.path[20] = '1';
    x1_MenuTairetuModelPointerXtxAddr = destination;
    MenuTairetuLoadFile(&filename, destination);

    destination = x1_MenuTairetuModelPointerXtxAddr + 0x800;
    filename.path[22] = 'l';
    filename.path[23] = 'e';
    x1_MenuTairetuModelPointerLexAddr = destination;
    MenuTairetuLoadFile(&filename, destination);

    destination = x1_MenuTairetuModelPointerLexAddr + 0x1000;
    filename.path[20] = '0';
    x1_MenuTairetuModelLexAddr = destination;
    MenuTairetuLoadFile(&filename, destination);

    return x1_MenuTairetuModelLexAddr + 0x800;
}

static int MenuWaitLoads(void) {
    return x1_MenuLoadSync();
}

static int MenuWaitCd(void) {
    return x1_xglCdSync();
}

/*
 * Runs the background while wait() says a read is pending, one pass per logic frame. The
 * background's fade is drawn at the part of the logic frame reached on the frames between
 * passes (a draw run), where the wait is not asked again and nothing else changes.
 */
static void MenuBgWait(int (*wait)(void)) {
    X1StepPass waitPass = X1_STEP_PASS_INIT;

    for (;;) {
        int run = x1_StepPassBegin(&waitPass);

        x1_StepPassDrawable(&waitPass, 1);
        if (!run && !x1_StepDrawRun) {
            x1_StepPassEnd(&waitPass);
            continue;
        }
        if (run && !wait()) {
            break;
        }
        x1_MenuBgTaskMain();
        x1_StepPassEnd(&waitPass);
    }
    x1_StepPassLeave(&waitPass);
}

/*
 * The pages of the main menu that draw without their logic (main/step_loop.h): the page and
 * whatever runs with it can be drawn on a frame without a pass. The formation models of the
 * background tasks draw so. The menu models draw so when none of them ends or closes a sub
 * window (x1_MenuTasksDrawable), and a page's own tasks do not: while one of them runs, or
 * while a page says it cannot draw, the frames between passes show the picture of the last
 * pass.
 */
static int MenuPageDrawable(void) {
    /* A menu entered without its task lists (the terminal's own start) has nothing to check. */
    if (x1_MenuTask == 0 || x1_MenuModelTask == 0) {
        return 0;
    }
    if ((x1_MenuTask->active_head != 0 || x1_MenuModelTask->active_head != 0) && !x1_MenuTasksDrawable()) {
        return 0;
    }
    switch (x1_MenuWork.menu_state[1]) {
    case MENU_LEVEL_TOP: return x1_TopMenuDrawable();
    case MENU_LEVEL_ITEM: return x1_MenuItemDrawable();
    case MENU_LEVEL_ETHER: return x1_MenuEtherDrawable();
    case MENU_LEVEL_CHARACTER: return x1_MenuCharactorDrawable(0);
    case MENU_LEVEL_FORMATION: return x1_MenuCharactorDrawable(1);
    case MENU_LEVEL_TEC: return x1_MenuTecDrawable();
    case MENU_LEVEL_SKILL: return x1_MenuSkillDrawable();
    case MENU_LEVEL_AGWS: return x1_MenuAgwsDrawable();
    case MENU_LEVEL_SYSTEM: return x1_MenuSystemDrawable();
    default: return 0;
    }
}

/* A frame without a pass: the page and the background drawn as the last pass left them, the
 * steps of that pass where the picture has reached. */
static void MenuDrawRun(void) {
    switch (x1_MenuWork.menu_state[1]) {
    case MENU_LEVEL_TOP: x1_TopMenu(); break;
    case MENU_LEVEL_ITEM: (void)x1_MenuItem(); break;
    case MENU_LEVEL_ETHER: x1_MenuEther(); break;
    case MENU_LEVEL_CHARACTER: x1_MenuCharactor(0); break;
    case MENU_LEVEL_FORMATION: x1_MenuCharactor(1); break;
    case MENU_LEVEL_TEC: x1_MenuTec(); break;
    case MENU_LEVEL_SKILL: x1_MenuSkill(); break;
    case MENU_LEVEL_AGWS: x1_MenuAgws(); break;
    case MENU_LEVEL_SYSTEM: x1_MenuSystem(); break;
    default: break;
    }
    x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
    x1_MenuBgTaskMain();
    x1_nmlModelFlush();
    x1_xglTaskExecute(x1_MenuTask_XMX);
    /* The menu models enter their actors again with the pose of the last pass. Their
     * loader, which a pass runs with them, has no part in a draw run. */
    x1_xglTaskExecute(x1_MenuModelTask);
    x1_xglFontDebugPrintf(0, 0, x1_mainMenuLabel);
    x1_xglFontDebugHex(0, 0x10, x1_MenuWork.menu_state[1], 2);
    x1_xglFontDebugHex(0, 0x18, x1_MenuWork.item_selection, 2);
    x1_xglFontDebugHex(0, 0x20, x1_MenuWork.sub_selection, 2);
    x1_xglFontDebugHex(0, 0x28, x1_MenuWork.menu_state[3], 2);
}

/*
 * Runs the main menu: loads its resources, runs the menu loop until quit, then
 * starts the chosen mini-game or reloads the game data.
 */
void x1_MainMenu(void) {
    X1StepPass menuPass = X1_STEP_PASS_INIT;
    MenuLightConfig lighting;
    void *light;
    MenuModelUnit **out;
    int index;
    int left_inside_frame = 0;

    /* PORT: capture the clean field framebuffer before the menu draws over it only when
     * saves.save_anywhere is enabled and the top menu will be shown, so opening the pause
     * menu or U.M.N. terminal avoids unnecessary synchronous GPU readbacks. */
    if (x1_save_anywhere_on() && !x1_boot_terminal_running())
        x1_FilePreCaptureFieldSnapshot();
    x1_endPrintDirectFrameCopy(0, x1_sRender.width << 5, x1_sRender.height << 5);
    x1_GameLoopState.flags |= GAME_LOOP_FLAG_UMN;
    x1_xglSleep();
    x1_mini_game_no = 0;
    x1_UmnSimulationNo = 0;
    x1_MenuDrillCall = 0;
    x1_endPrintDirectFrameCopy(0, x1_sRender.height << 5, x1_sRender.flip_base << 5);
    x1_GameLoopState.flags |= GAME_LOOP_FLAG_UMN;
    x1_MenuGameDataPush();
    x1_GameCFSoundMenuPurge(0);
    x1_MenuLoadInit();
    x1_MenuBibrationInit();
    x1_xglStudioChange(0);
    light = x1_xglStudioGetLight2();
    lighting = x1_mainMenuLighting;
    x1_xglLightIntensityAmbient(light, lighting.light.ambient);
    x1_xglLightIntensityParallel(light, 0, lighting.light.parallel[0]);
    x1_xglLightDirection(light, 0, lighting.light.direction[0]);
    x1_xglLightIntensityParallel(light, 1, lighting.light.parallel[1]);
    x1_xglLightDirection(light, 1, lighting.light.direction[1]);
    x1_xglLightIntensityParallel(light, 2, lighting.light.parallel[2]);
    x1_xglLightDirection(light, 2, lighting.light.direction[2]);
    /* Model pool, then the background, scene and window resources. */
    x1_MenuModelWorkTop = x1_GameResourceWorkAlloc(MENU_WORK_SIZE);
    x1_MainMenuWorkEnd = x1_MenuModelWorkTop + MENU_MODEL_WORK_SIZE;
    x1_MainMenuWorkEnd = x1_MenuModelInit(x1_MainMenuWorkEnd);
    x1_MenuModelMemoryInit(x1_MenuModelWorkTop, MENU_MODEL_WORK_SIZE);
    x1_MenuModelMemorySet(10);
    out = x1_MenuModelOut;
    index = 3;
    out += index;
    do {
        --index;
        *out = 0;
        --out;
    } while (index >= 0);
    x1_MenuCfTaikiPush();
    x1_MainMenuWorkEnd = x1_MenuBgTaskInit(x1_MainMenuWorkEnd, 3);
    x1_MenuTask = (XglTaskScheduler *)x1_MainMenuWorkEnd;
    x1_MainMenuWorkEnd = x1_xglTaskInitial(x1_MainMenuWorkEnd, 0x20, 0);
    x1_MenuTask_XMX = (XglTaskScheduler *)x1_MainMenuWorkEnd;
    x1_UmnGunoDataBaseTop = x1_xglTaskInitial(x1_MainMenuWorkEnd, 0x10, 0);
    x1_MainMenuWorkEnd = (unsigned char *)x1_UmnGunoDataBaseTop + MENU_UMN_DATABASE_SIZE;
    x1_MainMenuWorkEnd = x1_MenuBackModelSet(x1_MainMenuWorkEnd);
    memset(&x1_MenuWork, 0, 0x80);
    x1_endBackTexDraw((unsigned char *)-1);
    x1_xglSleep();
    x1_MainMenuWorkEnd = x1_MenuMapExTextLoad(x1_MainMenuWorkEnd, 1);
    x1_MenuFontLoad(1, 1);
    x1_WindowTexLoad(0, MENU_TEX_ASYNC_FLAG | 1);
    x1_WindowTexLoad(0, MENU_TEX_ASYNC_FLAG | 2);
    x1_MainMenuWorkEnd = x1_MenuTairetuLoad(x1_MainMenuWorkEnd, 1);
    x1_xglSoundEffectNormalID(1, 0);
    /* Wait for the asynchronous loads to finish, keeping the background running. */
    MenuBgWait(MenuWaitLoads);
    MenuTairetuTwinsRegister();
    x1_MenuScenarioNo = x1_MenuScenarioNoGet();
    x1_MenuEquipStealMaskCheck();
    /* The port's terminal entry (--game-arg terminal=1, x1_boot.h) starts on the U.M.N. level,
     * where the top menu's U.M.N. command leads. It first lets the menu's reads end, which
     * the frames of the top menu give them before a player can choose the command. */
    if (x1_boot_terminal_running()) {
        MenuBgWait(MenuWaitCd);
        x1_ChangeTopLevel(MENU_LEVEL_UMN);
    }
    /* Menu loop: dispatch the current level until it becomes MENU_LEVEL_QUIT. One pass per
     * logic frame, run at once for a press (main/step_loop.h). */
    while (x1_MenuWork.menu_state[1] != MENU_LEVEL_QUIT) {
        int run = x1_StepPassBegin(&menuPass);

        /* A page that draws without its logic draws on the frames between passes too. */
        x1_StepPassDrawable(&menuPass, MenuPageDrawable());
        if (!run && !x1_StepDrawRun) {
            x1_StepPassEnd(&menuPass);
            continue;
        }
        if (!run) {
            MenuDrawRun();
            x1_StepPassEnd(&menuPass);
            continue;
        }
        x1_GameSnapShotCheck();
        switch (x1_MenuWork.menu_state[1]) {
        case MENU_LEVEL_TOP: x1_TopMenu(); break;
        case MENU_LEVEL_ITEM:
            x1_mini_game_no = x1_MenuItem();
            if (x1_mini_game_no)
                x1_ChangeTopLevel(MENU_LEVEL_QUIT);
            break;
        case MENU_LEVEL_ETHER: x1_MenuEther(); break;
        case MENU_LEVEL_CHARACTER: x1_MenuCharactor(0); break;
        case MENU_LEVEL_TEC: x1_MenuTec(); break;
        case MENU_LEVEL_SKILL: x1_MenuSkill(); break;
        case MENU_LEVEL_AGWS: x1_MenuAgws(); break;
        case MENU_LEVEL_FORMATION: x1_MenuCharactor(1); break;
        case MENU_LEVEL_UMN:
            x1_UmnInterface();
            /* The terminal entry leaves the menu with the terminal. */
            if (x1_boot_terminal_running()) {
                x1_boot_terminal_set_running(0);
                x1_ChangeTopLevel(MENU_LEVEL_QUIT);
            } else {
                x1_ChangeTopLevel(MENU_LEVEL_TOP);
            }
            break;
        case MENU_LEVEL_SYSTEM: x1_MenuSystem(); break;
        case MENU_LEVEL_EXIT_REQUEST: x1_ChangeTopLevel(MENU_LEVEL_QUIT); break;
        default: x1_ChangeTopLevel(MENU_LEVEL_TOP); break;
        }
        if (x1_UmnSimulationNo) {
            x1_ChangeTopLevel(MENU_LEVEL_QUIT);
            left_inside_frame = 1;
            break;
        }
        x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
        MenuTairetuTwinsRegister();
        x1_MenuBgTaskMain();
        x1_nmlModelFlush();
        x1_xglTaskExecute(x1_MenuTask_XMX);
        x1_xglTaskExecute(x1_MenuTask);
        x1_MenuModelMain();
        x1_MenuBibrationMain();
        x1_xglFontDebugPrintf(0, 0, x1_mainMenuLabel);
        x1_xglFontDebugHex(0, 0x10, x1_MenuWork.menu_state[1], 2);
        x1_xglFontDebugHex(0, 0x18, x1_MenuWork.item_selection, 2);
        x1_xglFontDebugHex(0, 0x20, x1_MenuWork.sub_selection, 2);
        x1_xglFontDebugHex(0, 0x28, x1_MenuWork.menu_state[3], 2);
        x1_StepPassEnd(&menuPass);
    }
    /* A pass that ran ahead for a press took a logic frame that had not begun, and the frame
     * that ended it was a part of the one before. At the original rate the closing pass sleeps
     * its own whole logic frame, so the field resumes after the logic frame that the pass
     * stood for. The frames up to the start of that logic frame go by with the last picture
     * shown again, and the field then resumes with the same logic frame as at 30. */
    while (!left_inside_frame && menuPass.owed < 0 && zstep_active()) {
        ZstepPiece pieces[2];
        int count = x1_xglStepPieces(pieces);

        if (pieces[count - 1].tick) {
            menuPass.owed++;
        }
        x1_StepDrawTick = pieces[count - 1].tick;
        x1_xglRenderRepeat = 1;
        x1_xglSleepFrame();
    }
    x1_StepPassLeave(&menuPass);
    /* Tear down the menu tasks and textures. */
    x1_MenuLoadCancel();
    x1_MenuBgTaskBreak();
    x1_xglTaskExecute(x1_MenuTask_XMX);
    x1_xglTaskExecute(x1_MenuTask);
    x1_MenuModelAllBreak();
    /* The menu's block goes back to the field: the twins and texture sets registered for
     * the models and pictures read into it (the menu models, the U.M.N.'s cube and
     * textures) are taken back. The original's data there was simply overwritten. */
    x1_nml_twin_release_range(x1_MenuModelWorkTop, MENU_WORK_SIZE);
    x1_picture_set_release_range(x1_MenuModelWorkTop, MENU_WORK_SIZE);
    x1_xglPadSetRepeat(0, 0xf00c, 8, 1);
    x1_MenuCfTaikiPop();
    x1_MenuFontLoad(0, 0);
    x1_WindowTexLoad(0, 0);
    /* Start the chosen mini-game overlay, or reload the game data. */
    if (x1_mini_game_no != 0 && x1_mini_game_no != 15) {
        x1_xglCullingIgnoreOff();
        x1_nmlModelSendMenuEnd();
        x1_GameStateRestoreCameraLight();
        x1_Game_Data_Push();
        x1_ACT_init();
        x1_MenuCfTaikiPush();
        switch (x1_mini_game_no) {
        case 12:
            x1_xglCdLoadOverlay(12);
            X1_OVERLAY_CALL(12, x1_RobotGameMain)();
            break;
        case 13:
            x1_xglCdLoadOverlay(10);
            X1_OVERLAY_CALL(10, x1_CardGameRoot)();
            break;
        case 14:
            x1_xglCdLoadOverlay(11);
            X1_OVERLAY_CALL(11, x1_TanakaTest)();
            break;
        default: break;
        }
        x1_MenuCfTaikiPop();
        x1_xglRenderClearDepth();
        x1_nmlModelInit();
        x1_xglCdLoadOverlay(1);
        x1_ACT_init();
        x1_Game_Data_Pop();
    } else {
        if (x1_mini_game_no == 15)
            x1_MenuDrillCall = 1;
        if (!x1_MenuDrillCall || !x1_UmnSimulationNo) {
            x1_GameLoopState.flags |= 0x40;
            x1_GameResourceWorkReload();
            if (x1_resource_options.reload_after_borrow == 0) {
                /* PORT: x1_GameCFSoundMenuPurge(0) at entry purged Enemy/NPC SE banks 4..7
                 * (slots 8..11). With reload_after_borrow == 0, x1_GameResourceWorkReload()
                 * skips reloading the scene, so restore those enemy SE banks here without
                 * touching bank 3 or GameCFSoundMenuPurgeFlag. */
                void *free_address = x1_GameResourceGetFreeAddr();
                int enemy_index;

                for (enemy_index = 4; enemy_index < 8; enemy_index++) {
                    const char *enemy_name = x1_RES_GetEnemySeName(enemy_index);
                    if (enemy_name == 0 || enemy_name[0] == 0) {
                        break;
                    }
                    x1_xglSoundLoadEffect(enemy_name, free_address, enemy_index + 4);
                }
            }
            x1_GameCfPlayerLoadResource(1);
            x1_MenuGameDataPop();
            x1_GameLoopState.flags &= ~0x40;
        }
    }
    x1_GameLoopState.flags &= ~GAME_LOOP_FLAG_UMN;
    if (!x1_MenuTopSaveChosen) {
        x1_FileDiscardPreCapture();
    }
}

/* Resets HP and EP of characters 1 to 11 to their recalculated maximums. */
void x1_CharactorAllRecovery(void) {
    int continueFlag;
    int attack[4];
    int defense[4];
    int chrNo;
    UnitMaxHpEp *recalculated;
    unsigned short hp;
    UnitOrgHpEp *org;

    chrNo = 1;
    do {
        org = X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(chrNo);
        recalculated = (UnitMaxHpEp *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(chrNo, &attack[0], &defense[0]);
        hp = recalculated->maxHp;
        chrNo += 1;
        continueFlag = chrNo < 0xC;
        org->hp = (short)hp;
        org->ep = recalculated->maxEp;
    } while (continueFlag != 0);
}

/* Resets HP and EP of characters 0x11 to 0x20 to their recalculated maximums. */
void x1_AgwsAllRecovery(void) {
    int continueFlag;
    int attack[4];
    int defense[4];
    int chrNo;
    UnitMaxHpEp *recalculated;
    unsigned short hp;
    UnitOrgHpEp *org;

    chrNo = 0x11;
    do {
        org = X1_OVERLAY_CALL(1, x1_dataUnitOrgGet)(chrNo);
        recalculated = (UnitMaxHpEp *)X1_OVERLAY_CALL(1, x1_calcTotalParaMenu)(chrNo, &attack[0], &defense[0]);
        hp = recalculated->maxHp;
        chrNo += 1;
        continueFlag = chrNo < 0x21;
        org->hp = (short)hp;
        org->ep = recalculated->maxEp;
    } while (continueFlag != 0);
}

void x1_UmnkosmosSpecialInit(void) {
    memset(x1_UmnKosmosSpecialBox, 0, sizeof(x1_UmnKosmosSpecialBox));
}

/* Applies the non-zero entries of UmnKosmosSpecialBox through func_A19750, up to four, stopping at the first zero. */
void x1_UmnkosmosSpecialSet(void) {
    int index = 0;
    short *special = x1_UmnKosmosSpecialBox;

    for (;;) {
        short item;

        if (index >= 4)
            return;
        ++index;
        item = *special++;
        if (item == 0)
            return;
        X1_OVERLAY_CALL(1, x1_dataSpecLearnSet)(2, item);
    }
}

/*
 * Fills the UMN records for units 0x22 to 0x3e from the unit tables, then runs
 * the UMN overlay and restores the menu memory.
 */
void x1_UmnInterface(void) {
    UmnTextPageMap text_pages;
    UmnGunoRecord *record;
    unsigned char default_character;
    int unit_id;

    x1_endPrintExtFunc(0, END_PRINT_CMD_EXT_BASE + END_PRINT_EXT_FLUSH, 0);
    x1_MenuBgTaskMain();
    x1_nmlModelFlush();
    x1_xglTaskExecute(x1_MenuTask_XMX);
    x1_xglTaskExecute(x1_MenuTask);
    x1_MenuModelMain();
    x1_xglSleep();

    text_pages = x1_menuTextPageTable;
    default_character = x1_defaultCharacterBuffer[0];
    record = x1_UmnGunoDataBaseTop;

    /* One record per enemy: HP, weakness, rewards and the names of its drop items. */
    for (unit_id = 0x22; unit_id < 0x3f; ++unit_id, ++record) {
        UmnUnitInitRecord *unit_init;
        UmnGainRecord *gain;
        MenuTextEntry *text;
        short page;
        int text_id;

        memset(record, 0, sizeof(*record));
        unit_init = (UmnUnitInitRecord *)X1_OVERLAY_CALL(1, x1_dataUnitInitGet)(unit_id);
        gain = (UmnGainRecord *)X1_OVERLAY_CALL(1, x1_dataGainGet)(unit_id);

        strcpy(record->unit_name, *X1_OVERLAY_CALL(1, x1_dataEnemyNameGet)(unit_id));
        record->current_hp = unit_init->max_hp;
        record->max_hp = unit_init->max_hp;
        record->weakness_flags = unit_init->weakness_flags;
        record->tech_points = gain->tech_points;
        record->ether_points = gain->ether_points;
        record->skill_points = gain->skill_points;
        record->money = gain->money;
        record->experience = gain->experience;

        if (gain->item_id != 0) {
            page = text_pages.menu_page[gain->item_group];
            text_id = gain->item_id + ((int)page << 16);
            text = x1_MenuTextGet(text_id);
            strcpy(record->item_name, text->name);
        } else {
            record->item_name[0] = default_character;
        }

        if (gain->rare_item_id != 0) {
            page = text_pages.menu_page[gain->rare_item_group];
            text_id = gain->rare_item_id + ((int)page << 16);
            text = x1_MenuTextGet(text_id);
            strcpy(record->rare_item_name, text->name);
        } else {
            record->rare_item_name[0] = default_character;
        }
    }

    x1_UmnkosmosSpecialInit();
    x1_MenuModelAllBreak();
    x1_endPrintDirectFrameCopy(0, x1_sRender.height << 5, x1_sRender.flip_base << 5);
    x1_endBackTexDraw((unsigned char *)-1);
    x1_xglSleep();
    x1_xglSleep();
    /* Run the UMN overlay (overlay 2), then return to overlay 1. PORT: marked as the terminal,
     * so that the debug tools do not call it the title, which shares the overlay (x1_overlay.h). */
    x1_overlay_umn_set_running(1);
    x1_xglCdLoadOverlay(2);
    x1_xglSleep();
    x1_UmnMain();
    x1_xglSleep();
    x1_xglCdLoadOverlay(1);
    x1_overlay_umn_set_running(0);
    x1_xglSleep();
    x1_UmnkosmosSpecialSet();
    x1_MenuModelMemoryInit(x1_MenuModelWorkTop, 0x480000);
}

/* Runs the UMN mail screen for menuId inside overlay 2, then reloads overlay 1. */
void x1_UmnMailMain(int menuId) {
    x1_UmnkosmosSpecialInit();
    x1_endPrintDirectFrameCopy(0, x1_sRender.width << 5, x1_sRender.height << 5);
    x1_GameLoopState.flags |= GAME_LOOP_FLAG_UMN;
    x1_xglSleep();
    /* PORT: marked as the terminal, as in x1_UmnInterface. */
    x1_overlay_umn_set_running(1);
    x1_xglCdLoadOverlay(2);
    x1_xglSleep();
    x1_UmnMain2(menuId);
    x1_xglCdLoadOverlay(1);
    x1_overlay_umn_set_running(0);
    x1_xglSleep();
    x1_UmnkosmosSpecialSet();
}

/* Stores mail_id in the first free slot of the mail box table. A slot holding -1 is free. */
void x1_UmnMailBoxSet(int mail_id) {
    int index;
    unsigned char *mail = &x1_SaveData[SAVE_UMN_MAIL_BOXES];
    unsigned char *entry;

    index = 0;
    if ((signed char)mail[0] == -1) {
        mail[0] = mail_id;
        return;
    }
next_box:
    if (++index >= 0x80)
        return;
    entry = &mail[index];
    if ((signed char)*entry != -1)
        goto next_box;
    *entry = mail_id;
}

unsigned char *x1_UmnMailDataGet(int box_id) {
    return &x1_SaveData[SAVE_UMN_MAIL_DATA + box_id * 2];
}

/* The UMN database's state: its window of the save block. */
static x1_UmnDataBase *UmnDataBaseState(void) {
    return (x1_UmnDataBase *)&x1_SaveData[X1_SAVE_UMN_WORK];
}

/* Marks monster_id as discovered. Ids 0x22 to 0x3e are tracked, one bit each. */
void x1_UmnDataBaseMonsterSet(int monster_id) {
    x1_UmnDataBase *state = UmnDataBaseState();
    int bit_number = monster_id - 0x22;

    if ((unsigned int)bit_number < 0x1d) {
        state->monster_discovered[bit_number / 8] |= (unsigned char)(1 << (bit_number % 8));
    }
}

/* Returns 1 when monster_id is marked as discovered, 0 otherwise. */
int x1_UmnDataBaseMonsterCheck(int monster_id) {
    x1_UmnDataBase *state = UmnDataBaseState();
    int bit_number = monster_id - 0x22;
    int result = 0;

    if ((unsigned int)bit_number < 0x1d) {
        result = ((unsigned int)state->monster_discovered[bit_number / 8] >> (bit_number % 8)) & 1;
    }

    return result;
}

/* Marks monster_id as analysed. Ids 0x22 to 0x3e are tracked, one bit each. */
void x1_UmnDataBaseAnalisisSet(int monster_id) {
    x1_UmnDataBase *state = UmnDataBaseState();
    int bit_number = monster_id - 0x22;

    if ((unsigned int)bit_number < 0x1d) {
        state->monster_analysed[bit_number / 8] |= (unsigned char)(1 << (bit_number % 8));
    }
}

/* Returns 1 when monster_id is marked as analysed, 0 otherwise. */
int x1_UmnDataBaseAnalisisCheck(int monster_id) {
    x1_UmnDataBase *state = UmnDataBaseState();
    int bit_number = monster_id - 0x22;
    int result = 0;

    if ((unsigned int)bit_number < 0x1d) {
        result = ((unsigned int)state->monster_analysed[bit_number / 8] >> (bit_number % 8)) & 1;
    }

    return result;
}

void *x1_hen(void) {
    return x1_MenuModelInit(0);
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const MenuModelPath x1_tairetuTexturePath = {.path = "data\\endou\\poly\\tai00.xtx"};

const MenuLightConfig x1_mainMenuLighting = {
    .light = {.ambient = {0.30000001192092896f, 0.30000001192092896f, 0.30000001192092896f, 1.0f},
              .parallel = {{0.5f, 0.5f, 0.5f, 1.0f}, {0.5f, 0.5f, 0.5f, 1.0f}, {0.5f, 0.5f, 0.5f, 1.0f}},
              .direction = {{1.0f, 1.0f, 0.5f, 1.0f}, {-1.0f, 1.0f, 0.5f, 1.0f}, {0.0f, 1.0f, 0.5f, 1.0f}}}};

const char x1_mainMenuLabel[16] = "mainmenu";

const UmnTextPageMap x1_menuTextPageTable = {.menu_page = {1, 3, 4, 5, 0, 0, 0, 0, 0, 0, 2}};

unsigned char x1_defaultCharacterBuffer[4] = "";

int x1_UmnSimulationNo = 0;

int x1_MenuDrillCall = 0;

/* Original four-byte object; its element type is unresolved. */
unsigned char x1_MenuTask_BG[4] = {0};

int x1_MenuScenarioNo = 0;

unsigned char *x1_MenuModelWorkTop = 0;

int x1_mini_game_no = 0;

int x1_MenuHddCheck = 0;

UmnGunoRecord *x1_UmnGunoDataBaseTop = 0;

short x1_UmnKosmosSpecialBox[4] = {0};

unsigned char *x1_MenuTairetuModelXtxAddr = 0;

unsigned char *x1_MenuTairetuModelLexAddr = 0;

unsigned char *x1_MenuTairetuModelPointerXtxAddr = 0;

unsigned char *x1_MenuTairetuModelPointerLexAddr = 0;

int x1_debug_flag = 0;

XglTaskScheduler *x1_MenuTask = 0;

XglTaskScheduler *x1_MenuTask_XMX = 0;

unsigned char *x1_MainMenuWorkEnd = 0;

/* Original four-byte object; its element type is unresolved. */
unsigned char x1_model_work[4] = {0};

/* Original four-byte object; its element type is unresolved. */
unsigned char x1_MenuBackRgba[4] = {0};

unsigned char *x1_MenuWinAddr = 0;

int x1_MenuLoadCount = 0;

unsigned char x1_MenuBibrationCount = 0;

unsigned char x1_MenuBibrationAct = 0;

unsigned char x1_MenuBibrationSpeed = 0;

unsigned char x1_MenuBibrationPad = 0;

XglTaskScheduler *x1_MenuBgTask = 0;

MenuBgTaskParameters *x1_MenuBgParam = 0;

int x1_MenuBgCameraId = 0;

StudioCamera *x1_MenuBgKeepCamera = 0;

MenuBgColor x1_MenuBgRgba = {0};
