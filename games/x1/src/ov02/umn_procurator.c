/*
 * OV02 original TU 8: 0x00a04170..0x00a05738 (11 functions)
 * The Manzai windows and the procurator model workers.
 */
#include "common.h"
#include "main/step_loop.h"
#include "shared.h"
#include "main/e_message.h"
#include "main/end_print.h"
#include "main/menu_model.h"
#include "main/xgl_2.h"
#include "main/xgl_font.h"
#include "main/xgl_sound.h"
#include "main/xgl_dma.h"
#include "ov02/ov02.h"
#include "ov02/task_umn_top_win.h"
#include "ov02/title_hdd_install.h"
#include "ov02/tsk_umn_object_task_main.h"
#include "ov02/umn_event_text_symbol_check.h"
#include "ov02/umn_procurator.h"
#include "x1_frame.h"

/* Model id of the procurator that MenuModelCreate builds into UmnModelUkn. */
#define UMN_PROCURATOR_MODEL_ID 0x1D

/* UmnManzaiWinTask.phase: the steps of tskUmnManzaiWin. */
#define UMN_MANZAI_WIN_START 0
#define UMN_MANZAI_WIN_WAIT_SHOWN 1
#define UMN_MANZAI_WIN_IDLE 2
#define UMN_MANZAI_WIN_SLIDE_IN_START 10
#define UMN_MANZAI_WIN_SLIDE_IN 11
#define UMN_MANZAI_WIN_SLIDE_OUT_START 20
#define UMN_MANZAI_WIN_SLIDE_OUT 21

/* MenuModelUnit.extFuncFlag of the two Manzai model workers. */
#define UMN_MANZAI_MODEL_INIT 0
#define UMN_MANZAI_MODEL_ENTER 1
#define UMN_MANZAI_MODEL_SUBWINDOW 2
#define UMN_MANZAI_MODEL_SPEAKING 3 /* the sub window grows: this model has the text */
#define UMN_MANZAI_MODEL_WAIT_TEXT 4
#define UMN_MANZAI_MODEL_LISTENING 5 /* the sub window shrinks: the other model has the text */
#define UMN_MANZAI_MODEL_CLOSE 10
#define UMN_MANZAI_MODEL_DONE 11

/*
 * The subwindow record MenuModelUnit.subWindow points at. UmnProcuratorManzai2
 * slides the +4/+6 pair toward the +8/+0xA pair (read unsigned) and
 * UmnProcuratorManzai slides the +8/+0xA pair toward the +4/+6 pair, so each
 * function reads the record through its own view of the same layout.
 */
typedef struct UmnSubWindow {
    unsigned char unmodeled_00[4];
    short x;               /* +0x4 */
    short y;               /* +0x6 */
    unsigned short width;  /* +0x8 */
    unsigned short height; /* +0xA */
    StudioCamera *camera;  /* +0xC */
} UmnSubWindow;

typedef struct UmnSubWindowView {
    unsigned char unmodeled_00[4];
    unsigned short x;     /* +0x4 */
    unsigned short y;     /* +0x6 */
    short width;          /* +0x8 */
    short height;         /* +0xA */
    StudioCamera *camera; /* +0xC */
} UmnSubWindowView;

/* The original table is copied as fourteen doublewords. */
typedef union UmnLightSet {
    Vector4 v[7];
    XglLightQuadword quadword[7];
    u64 words[14];
} UmnLightSet;

/* Defined in main/tu165 (menu_model.c), which takes a MenuModelMotionTarget view of the unit. */
extern void x1_MenuModelMotionSet(MenuModelUnit *unit, unsigned int data_id);
extern const char x1_manzaiFlagDebugFormat[];
extern const char x1_manzaiWindowPhaseDebugFormat[];
extern const char x1_manzaiModelStateDebugFormat[];
extern const UmnLightSet x1_manzaiModelLightTable;
extern const DoublewordAlignedVector4 x1_manzaiSubWindowCameraOffsetVector;
extern const DoublewordAlignedVector4 x1_manzaiSubWindowFaceOffsetVector;

/*
 * Advances the Manzai text when the circle button confirms a page. Returns 0
 * once the text is finished and both windows are hidden, otherwise 1.
 */
int x1_UmnManzaiControl(void) {
    unsigned int flag = x1_UmnManzaiFlag;
    UmnEventTextRecord *next;
    unsigned int cleared;

    if (!(flag & UMN_MANZAI_FINISHED)) {
        if ((flag & UMN_MANZAI_BOTH_SHOWN) == UMN_MANZAI_BOTH_SHOWN) {
            cleared = flag & ~UMN_MANZAI_CONFIRM;
            x1_UmnManzaiFlag = cleared & ~UMN_MANZAI_NEW_TEXT;
            if ((flag & UMN_MANZAI_SLIDING) == 0) {
                if (x1_PadData.half_2a == PAD_CIRCLE) {
                    x1_UmnManzaiFlag |= UMN_MANZAI_CONFIRM;
                    if (x1_eMessageNextPage(&x1_UmnManzaiWin[x1_UmnManzaiText->value - 1].message, 0) == 0) {
                        next = x1_UmnEventTextNextGet(1);
                        x1_xglSoundEffectNormalID(SE_DECIDE, 0);
                        if (next == 0) {
                            x1_UmnManzaiFlag |= UMN_MANZAI_FINISHED;
                        } else {
                            x1_UmnManzaiText = next;
                            x1_UmnManzaiFlag |= UMN_MANZAI_NEW_TEXT;
                        }
                    }
                }
            }
        }
    } else if ((flag & UMN_MANZAI_BOTH_SHOWN) == 0) {
        return 0;
    }
    x1_xglFontDebugPrintf(0x80, 0x40, x1_manzaiFlagDebugFormat, x1_UmnManzaiFlag);
    return 1;
}

/*
 * Builds the text for event_no, creates the two procurator models and the
 * window tasks, and sets the initial Manzai flags. Returns -1 when the event
 * text cannot be made.
 */
int x1_UmnManzaiInit(int event_no) {
    UmnManzaiWinTask *window;
    int index;

    if (x1_UmnEventTextMake(event_no) < 0) {
        return -1;
    }
    x1_UmnManzaiText = x1_UmnEventTextNextGet(0);
    if (x1_UmnModelSon == 0) {
        x1_MenuModelCreate(&x1_UmnModelSon, 3);
    }
    x1_MenuModelExtFuncSet(x1_UmnModelUkn, x1_UmnProcuratorManzai, 0);
    x1_MenuModelExtFuncSet(x1_UmnModelSon, x1_UmnProcuratorManzai2, 0);
    index = 0;
    window = x1_UmnManzaiWin;
    do {
        x1_UmnObjectTaskCreate(x1_tskUmnManzaiWin, window);

        {
            int next_index = index + 1;
            window->task_index = next_index;
            index = next_index;
        }
        window++;
    } while (index < UMN_MANZAI_WINDOW_COUNT);
    x1_UmnManzaiFlag = UMN_MANZAI_UKN_MOVING | UMN_MANZAI_SON_MOVING;
    return 0;
}

/*
 * Moves the slide of a window (row 4) toward its target and takes the other rows along by the
 * step it made. In a loop that draws between passes (main/step_loop.h) the rows show the step
 * reached of the way and keep the values it reached for the logic. Returns where the slide
 * reached.
 */
static short manzaiWinSlide(UmnManzaiWinTask *window, short *target) {
    short *slide = &window->rows[4].x;
    short old_x = x1_StepShownLogical(slide);
    short old_2 = x1_StepShownLogical(&window->rows[2].x);
    short old_3 = x1_StepShownLogical(&window->rows[3].x);
    short old_5 = x1_StepShownLogical(&window->rows[5].x);
    short moved;
    short row_2;

    x1_MoveSlide(slide, target, 3.0f);
    moved = x1_StepShownLogical(slide);
    x1_StepShownAgain(slide);
    row_2 = old_2 + (moved - old_x);
    x1_StepShownMove(&window->rows[5].x, old_5, moved);
    x1_StepShownMove(&window->rows[2].x, old_2, row_2);
    x1_StepShownMove(&window->rows[3].x, old_3, row_2);
    return moved;
}

/* Window worker: the title-window step machine, run once per window record. */
void x1_tskUmnManzaiWin(UmnObjectTask *task, void *data) {
    UmnManzaiWinTask *window = data;
    unsigned char mode = x1_UmnWork.mode;
    int i;
    /* A draw run (main/step_loop.h) draws a running window and starts and ends none. */
    if (x1_StepDrawRun) {
        if (task->state != UMN_TASK_RUN)
            return;
    } else if (mode != UMN_MODE_MAIL) {
        task->state = -1;
        return;
    }
    if (task->state == 0) {
        window->phase = UMN_MANZAI_WIN_START;
        if (window->task_index == mode) {
            window->x = 0;
            window->y = 16;
        } else {
            window->x = 48;
            window->y = 352;
        }
        for (i = 0; i < UMN_MANZAI_ROW_COUNT; i++) {
            window->rows[i].word = 0x00fffff0;
            window->rows[i].c = 0;
            window->rows[i].b = 0;
            window->rows[i].a = 0;
        }
        window->rows[1].d = 32;
        window->rows[3].d = 0x80;
        window->rows[0].d = 32;
        window->rows[2].d = 0x80;
        window->rows[5].d = 0xff;
        window->rows[4].d = 0xff;
        window->unmodeled_58 = 0;
        x1_eMessageSet(&window->message, 0);
        window->message.page_available = 2;
        window->ready = 0;
        window->text = x1_UmnManzaiText;
        window->message.draw_parameter = 0x00fffff2;
        return;
    }

    /* The window's slide where the last pass's step has reached. */
    if (x1_StepDrawRun) {
        for (i = 2; i < UMN_MANZAI_ROW_COUNT; i++)
            x1_StepShownAgain(&window->rows[i].x);
    }
    /* Steps the window through its slide-in, idle and slide-out phases. */
    switch (x1_StepDrawRun ? -1 : window->phase) {
    case UMN_MANZAI_WIN_START:
        window->phase = UMN_MANZAI_WIN_WAIT_SHOWN;
        /* fall through */
    case UMN_MANZAI_WIN_WAIT_SHOWN:
        if ((x1_UmnManzaiFlag & UMN_MANZAI_BOTH_SHOWN) == UMN_MANZAI_BOTH_SHOWN) {
            if (window->text->value == window->task_index) {
                window->phase = UMN_MANZAI_WIN_SLIDE_IN_START;
            } else {
                window->phase = UMN_MANZAI_WIN_IDLE;
            }
        }
        /* fall through */
    case UMN_MANZAI_WIN_IDLE: {
        unsigned int flags = x1_UmnManzaiFlag;

        x1_UmnManzaiFlag = flags & ~UMN_MANZAI_TEXT_TAKEN;
        if (flags & UMN_MANZAI_NEW_TEXT) {
            if (x1_UmnManzaiText->value == window->task_index) {
                window->text = x1_UmnManzaiText;
                window->phase = UMN_MANZAI_WIN_SLIDE_IN_START;
            } else {
                window->phase = UMN_MANZAI_WIN_SLIDE_OUT_START;
            }
            x1_UmnManzaiFlag |= UMN_MANZAI_TEXT_TAKEN;
        }
        if (x1_UmnManzaiFlag & UMN_MANZAI_FINISHED) {
            window->phase = UMN_MANZAI_WIN_SLIDE_OUT_START;
        }
        break;
    }
    case UMN_MANZAI_WIN_SLIDE_IN_START:
        if (window->ready == 0) {
            for (i = 0; i < UMN_MANZAI_ROW_COUNT; i++) {
                if (window->task_index == 1) {
                    window->rows[i].x = 0;
                } else {
                    window->rows[i].x = OV02_SCREEN_WIDTH;
                }
                if (i & 1) {
                    window->rows[i].y = window->y + 80;
                } else {
                    window->rows[i].y = window->y;
                }
            }
        }
        window->phase = UMN_MANZAI_WIN_SLIDE_IN;
        window->ready = 1;
        /* fall through */
    case UMN_MANZAI_WIN_SLIDE_IN: {
        short targets[UMN_MANZAI_WINDOW_COUNT] = {464, 48};
        short moved = manzaiWinSlide(window, &targets[window->task_index - 1]);

        if (moved == targets[window->task_index - 1]) {
            window->phase = UMN_MANZAI_WIN_IDLE;
            x1_eMessageTextChange(&window->message, window->text->text);
            x1_eMessageModeChange(&window->message, E_MODE_OPEN_START);
        }
        break;
    }
    case UMN_MANZAI_WIN_SLIDE_OUT_START:
        window->phase = UMN_MANZAI_WIN_SLIDE_OUT;
        x1_eMessageModeChange(&window->message, E_MODE_HIDE_START);
        /* fall through */
    case UMN_MANZAI_WIN_SLIDE_OUT: {
        short targets[UMN_MANZAI_WINDOW_COUNT] = {0, OV02_SCREEN_WIDTH};
        short moved = manzaiWinSlide(window, &targets[window->task_index - 1]);

        if (moved == targets[window->task_index - 1]) {
            if (x1_UmnManzaiFlag & UMN_MANZAI_FINISHED) {
                task->state = -1;
                return;
            }
            window->ready = 0;
            window->phase = UMN_MANZAI_WIN_IDLE;
        }
        break;
    }
    default: break;
    }

    /* Draws the ribbon, the message box and the debug phase once the window is ready. */
    if (window->ready != 0) {
        /* The first window's band hangs from the left edge and the second one's from the right
         * edge, each with its text. */
        x1_frame_anchor_set(window->task_index == 1 ? ZR_ANCHOR_LEFT : ZR_ANCHOR_RIGHT);
        x1_endPrintExtFunc(0, END_PRINT_CMD_RIBBON, window->rows);
        if (window->task_index == 1) {
            window->message.x = window->x + 22;
        } else {
            window->message.x = window->x + 2;
        }
        window->message.y = window->y + 4;
        x1_eMessageMain(&window->message);
        x1_frame_anchor_set(ZR_ANCHOR_CENTRE);
    }
    x1_xglFontDebugPrintf(0x80, (window->task_index << 3) + 32, x1_manzaiWindowPhaseDebugFormat, window->phase);
}

static void LocalLightSet(void *model, int unused) {
    UmnLightSet lights = x1_manzaiModelLightTable;
    Actor *x1_actor = model;
    StudioLight *light = &x1_actor->light;

    x1_xglLightIntensityAmbient(light, &lights.quadword[0]);
    x1_xglLightIntensityParallel(light, 0, &lights.quadword[1]);
    x1_xglLightDirection(light, 0, &lights.v[4]);
    x1_xglLightIntensityParallel(light, 1, &lights.quadword[2]);
    x1_xglLightDirection(light, 1, &lights.v[5]);
    x1_xglLightIntensityParallel(light, 2, &lights.quadword[3]);
    x1_xglLightDirection(light, 2, &lights.v[6]);
    x1_actor->flags |= 0x8000;
}

/*
 * Model worker for UmnModelSon: it enters, opens the sub window and slides it
 * to the speaking or listening size, depending on whether the text's speaker
 * is UMN_EVENT_SPEAKER_SHION.
 */
void x1_UmnProcuratorManzai2(MenuModelUnit *task, void *argument) {
    Actor *x1_actor;
    Actor *uknActor;
    ActorMenuControl *menu;
    ActorMenuControl *uknMenu;
    AlignedVector4 *uknRotation;
    AlignedVector4 *rotation;
    AlignedVector4 *scale;
    UmnSubWindow *sub;
    short target_x;
    short target_y;

    /* A draw run (main/step_loop.h) changes no state; keep any active subwindow slide smooth. */
    if (x1_StepDrawRun) {
        if (task->active != 0 && task->subWindow != 0) {
            sub = (UmnSubWindow *)task->subWindow;
            x1_StepShownAgain(&sub->x);
            x1_StepShownAgain(&sub->y);
        }
        return;
    }

    if (task->active == 0)
        return;

    x1_actor = task->x1_actor;
    menu = &x1_actor->menu;
    rotation = &x1_actor->menu.rotation;
    scale = &x1_actor->menu.scale;
    uknActor = x1_UmnModelUkn->x1_actor;
    uknMenu = &uknActor->menu;
    uknRotation = &uknActor->menu.rotation;
    if (x1_UmnModelUkn->extFuncFlag < 2) {
        menu->transparency = 0.0f;
        return;
    }

    if (task->extFuncFlag < UMN_MANZAI_MODEL_DONE && (x1_UmnManzaiFlag & UMN_MANZAI_FINISHED))
        task->extFuncFlag = UMN_MANZAI_MODEL_CLOSE;

    switch (task->extFuncFlag) {
    case UMN_MANZAI_MODEL_INIT:
        if (x1_UmnModelUkn->extFuncFlag < 2)
            break;
        {
            float matrix[4][4];
            DoublewordAlignedVector4 position;
            DoublewordAlignedVector4 scale_src;

            position = (DoublewordAlignedVector4){0.0f, 0.0f, 2.5f, 1.0f};
            scale_src = (DoublewordAlignedVector4){0.5f, 0.5f, 0.5f, 1.0f};
            *scale = scale_src;
            menu->offset.x = uknMenu->offset.x;
            menu->offset.y = uknMenu->offset.y;
            menu->offset.z = uknMenu->offset.z;
            rotation->x = uknRotation->x;
            rotation->y = 1.5707964f - uknRotation->y;
            rotation->z = uknRotation->z;
            rotation->w = uknRotation->w;

            x1_xglMatrixStackUnit();
            x1_xglMatrixStackRotZ(uknRotation->z);
            x1_xglMatrixStackRotY(uknRotation->y);
            x1_xglMatrixStackRotX(uknRotation->x);
            x1_xglMatrixStackTrans(&position.x);
            x1_xglMatrixStackSave(matrix);

            menu->offset.x += matrix[3][0];
            menu->offset.y += matrix[3][1];
            menu->offset.z += matrix[3][2];
            LocalLightSet(x1_actor, 1);
            menu->transparency = 0.0f;
            task->extFuncFlag = UMN_MANZAI_MODEL_ENTER;
        }
        /* fall through */
    case UMN_MANZAI_MODEL_ENTER:
        if (x1_UmnModelUkn->extFuncFlag < 2)
            break;
        menu->transparency += 0.2f;
        if (menu->transparency >= 1.0f) {
            menu->transparency = 1.0f;
            task->extFuncFlag = UMN_MANZAI_MODEL_SUBWINDOW;
            x1_UmnManzaiFlag |= UMN_MANZAI_SON_VISIBLE;
        }
        break;
    /* Opens the sub window and aims the camera at the model. */
    case UMN_MANZAI_MODEL_SUBWINDOW: {
        DoublewordAlignedVector4 local = x1_manzaiSubWindowCameraOffsetVector;
        float matrix[4][4];
        StudioCamera *camera;
        Vector4 *cameraRotation;
        Vector4 *cameraPosition;

        x1_MenuModelSubWindowSet(task, 2, 2);
        sub = (UmnSubWindow *)task->subWindow;
        camera = sub->camera;
        cameraRotation = &camera->rotation.vector;
        cameraPosition = &camera->position.vector;
        cameraRotation->x = x1_actor->rotation.x;
        cameraRotation->y = x1_actor->rotation.y;
        cameraRotation->z = x1_actor->rotation.z;
        cameraPosition->x = x1_actor->position.x;
        cameraPosition->y = x1_actor->position.y;
        cameraPosition->z = x1_actor->position.z;

        x1_xglMatrixStackUnit();
        x1_xglMatrixStackRotZ(cameraRotation->z);
        x1_xglMatrixStackRotY(cameraRotation->y);
        x1_xglMatrixStackRotX(cameraRotation->x);
        x1_xglMatrixStackTrans(&local.x);
        x1_xglMatrixStackSave(matrix);

        cameraPosition->x += matrix[3][0];
        cameraPosition->y += matrix[3][1];
        cameraPosition->z += matrix[3][2];
        cameraRotation->x -= 0.3f;
        sub->width = 432;
        sub->x = 432;
        sub->height = 368;
        sub->y = 368;
        if (x1_UmnManzaiText->value == UMN_EVENT_SPEAKER_SHION) {
            task->extFuncFlag = UMN_MANZAI_MODEL_SPEAKING;
        } else {
            task->extFuncFlag = UMN_MANZAI_MODEL_LISTENING;
        }
    }
        /* fall through */
    case UMN_MANZAI_MODEL_SPEAKING:
    case UMN_MANZAI_MODEL_LISTENING:
    case UMN_MANZAI_MODEL_CLOSE:
        sub = (UmnSubWindow *)task->subWindow;
        switch (task->extFuncFlag) {
        case UMN_MANZAI_MODEL_SPEAKING: {
            int width = sub->width;
            int height = sub->height;
            target_x = width - 224;
            target_y = height - 240;
        } break;
        case UMN_MANZAI_MODEL_LISTENING: {
            int width = sub->width;
            int height = sub->height;
            target_x = width - 128;
            target_y = height - 144;
        } break;
        case UMN_MANZAI_MODEL_CLOSE:
            target_x = (short)sub->width;
            target_y = (short)sub->height;
            break;
        }
        if (x1_StepShownLogical(&sub->x) == target_x && x1_StepShownLogical(&sub->y) == target_y) {
            if (task->extFuncFlag == UMN_MANZAI_MODEL_CLOSE) {
                x1_UmnManzaiFlag &= ~UMN_MANZAI_SON_SHOWN;
                task->extFuncFlag = UMN_MANZAI_MODEL_DONE;
            } else {
                x1_UmnManzaiFlag |= UMN_MANZAI_SON_SHOWN;
                task->extFuncFlag = UMN_MANZAI_MODEL_WAIT_TEXT;
            }
            x1_UmnManzaiFlag &= ~UMN_MANZAI_SON_MOVING;
        } else {
            x1_MoveSlide(&sub->x, &target_x, 3.0f);
            x1_MoveSlide(&sub->y, &target_y, 3.0f);
        }
        break;
    case UMN_MANZAI_MODEL_WAIT_TEXT:
        if (x1_UmnManzaiFlag & UMN_MANZAI_NEW_TEXT) {
            if (x1_UmnManzaiText->value == UMN_EVENT_SPEAKER_SHION) {
                x1_MenuModelMotionSet(task, x1_UmnManzaiText->number);
                task->extFuncFlag = UMN_MANZAI_MODEL_SPEAKING;
            } else {
                task->extFuncFlag = UMN_MANZAI_MODEL_LISTENING;
            }
            x1_UmnManzaiFlag |= UMN_MANZAI_SON_MOVING;
        }
        break;
    case UMN_MANZAI_MODEL_DONE:
        x1_MenuModelSubWindowBreak(task);
        task->taskPhase = -1;
        break;
    }

    x1_xglFontDebugPrintf(0x80, 0x20, x1_manzaiModelStateDebugFormat, task->extFuncFlag);
}

static void Rotation(float *out, float *position, float *base, float *rotation) {
    float matrix[4][4];

    x1_xglMatrixStackUnit();
    x1_xglMatrixStackRotZ(rotation[2]);
    x1_xglMatrixStackRotY(rotation[1]);
    x1_xglMatrixStackRotX(rotation[0]);
    x1_xglMatrixStackTrans(position);
    x1_xglMatrixStackSave(matrix);

    out[0] = base[0] + matrix[3][0];
    out[1] = base[1] + matrix[3][1];
    out[2] = base[2] + matrix[3][2];
}

/*
 * Model worker for the other Manzai model (UmnModelUkn): it enters, opens its
 * sub window and closes it again when the text is finished.
 */
void x1_UmnProcuratorManzai(MenuModelUnit *task, void *argument) {
    Actor *x1_actor;
    AlignedVector4 *offset;
    AlignedVector4 *rotation;
    AlignedVector4 *scale;
    UmnSubWindowView *window;
    StudioCamera *camera;
    int done;
    int state;
    short x;
    short y;

    /* A draw run (main/step_loop.h) changes no state; keep any active subwindow slide smooth. */
    if (x1_StepDrawRun) {
        if (task->active != 0 && task->subWindow != 0) {
            window = (UmnSubWindowView *)task->subWindow;
            x1_StepShownAgain(&window->width);
            x1_StepShownAgain(&window->height);
        }
        return;
    }

    if (task->active == 0)
        return;

    x1_actor = task->x1_actor;
    offset = &x1_actor->menu.offset;
    rotation = &x1_actor->menu.rotation;
    scale = &x1_actor->menu.scale;

    if (task->extFuncFlag != UMN_MANZAI_MODEL_DONE) {
        if (x1_UmnManzaiFlag & UMN_MANZAI_FINISHED)
            task->extFuncFlag = UMN_MANZAI_MODEL_CLOSE;
    }

    state = task->extFuncFlag;
    switch (state) {
    case UMN_MANZAI_MODEL_INIT:
        task->extFuncFlag = UMN_MANZAI_MODEL_ENTER;
        LocalLightSet(x1_actor, 0);
        {
            StudioCamera *case_camera = x1_xglStudioGetCamera2(0);
            DoublewordAlignedVector4 rotation_copy = {-0.13090007f, -2.12645435f, -0.0558503568f, 1.0f};
            DoublewordAlignedVector4 position_copy = {-1.16537404f, 1.18399096f, 0.223813906f, 1.0f};

            case_camera->position.vector = position_copy;
            case_camera->rotation.vector = rotation_copy;
        }
        /* fall through */
    case UMN_MANZAI_MODEL_ENTER:
        done = 0;
        offset->x += 0.02f;
        if (offset->x >= 1.5f) {
            offset->x = 1.5f;
            done++;
        }
        offset->y += 0.01f;
        if (offset->y >= 0.0f) {
            offset->y = 0.0f;
            done++;
        }
        rotation->x += 0.01f;
        if (rotation->x >= 0.0f) {
            rotation->x = 0.0f;
            done++;
        }
        rotation->y -= 0.01f;
        if (rotation->y <= -0.7853982f) {
            rotation->y = -0.7853982f;
            done++;
        }
        scale->x -= 0.01f;
        if (scale->x <= 0.5f) {
            scale->x = 0.5f;
            done++;
        }
        scale->z = scale->x;
        scale->y = scale->x;
        if (done == 5)
            task->extFuncFlag = UMN_MANZAI_MODEL_SUBWINDOW;
        break;
    case UMN_MANZAI_MODEL_SUBWINDOW:
        if (!(x1_UmnManzaiFlag & UMN_MANZAI_SON_VISIBLE))
            break;
        {
            Vector4 *camera_rotation;
            DoublewordAlignedVector4 sub_position = x1_manzaiSubWindowFaceOffsetVector;

            x1_MenuModelSubWindowSet(task, 1, 2);
            window = (UmnSubWindowView *)task->subWindow;
            camera = window->camera;
            camera_rotation = &camera->rotation.vector;
            camera_rotation->x = rotation->x;
            camera_rotation->y = rotation->y;
            camera_rotation->z = rotation->z;
            Rotation(&camera->position.vector.x, &sub_position.x, &offset->x, &camera_rotation->x);
            window->width = 80;
            window->x = 80;
            window->height = 64;
            window->y = 64;
            if (x1_UmnManzaiText->value == UMN_EVENT_SPEAKER_UKUN)
                task->extFuncFlag = UMN_MANZAI_MODEL_SPEAKING;
            else
                task->extFuncFlag = UMN_MANZAI_MODEL_LISTENING;
        }
        /* fall through */
    case UMN_MANZAI_MODEL_SPEAKING:
    case UMN_MANZAI_MODEL_LISTENING:
    case UMN_MANZAI_MODEL_CLOSE:
        window = (UmnSubWindowView *)task->subWindow;
        switch (task->extFuncFlag) {
        case UMN_MANZAI_MODEL_SPEAKING:
            x = window->x + 0xE0;
            y = window->y + 0x110;
            break;
        case UMN_MANZAI_MODEL_LISTENING:
            x = window->x + 0x80;
            y = window->y + 0x90;
            break;
        case UMN_MANZAI_MODEL_CLOSE:
            x = window->x;
            y = window->y;
            break;
        }
        if (x1_StepShownLogical(&window->width) == x && x1_StepShownLogical(&window->height) == y) {
            if (task->extFuncFlag == UMN_MANZAI_MODEL_CLOSE) {
                x1_UmnManzaiFlag &= ~UMN_MANZAI_UKN_SHOWN;
                task->extFuncFlag = UMN_MANZAI_MODEL_DONE;
            } else {
                x1_UmnManzaiFlag |= UMN_MANZAI_UKN_SHOWN;
                task->extFuncFlag = UMN_MANZAI_MODEL_WAIT_TEXT;
            }
            x1_UmnManzaiFlag &= ~UMN_MANZAI_UKN_MOVING;
        } else {
            x1_MoveSlide(&window->width, &x, 3.0f);
            x1_MoveSlide(&window->height, &y, 3.0f);
        }
        break;
    case UMN_MANZAI_MODEL_WAIT_TEXT:
        if (x1_UmnManzaiFlag & UMN_MANZAI_NEW_TEXT) {
            if (x1_UmnManzaiText->value == UMN_EVENT_SPEAKER_UKUN)
                task->extFuncFlag = UMN_MANZAI_MODEL_SPEAKING;
            else
                task->extFuncFlag = UMN_MANZAI_MODEL_LISTENING;
            x1_UmnManzaiFlag |= UMN_MANZAI_UKN_MOVING;
        }
        break;
    case UMN_MANZAI_MODEL_DONE:
        x1_MenuModelSubWindowBreak(task);
        x1_MenuModelExtFuncSet(x1_UmnModelUkn, x1_UmnProcuratorMail, 0);
        break;
    default: break;
    }
    x1_xglFontDebugPrintf(0x80, 0x18, x1_manzaiModelStateDebugFormat, task->extFuncFlag);
}

/*
 * Model worker for the mail procurator: on its first call it sets the camera
 * and opens the model, then eases scale, offset and rotation into place.
 */
void x1_UmnProcuratorMail(MenuModelUnit *task, void *argument) {
    AlignedVector4 *offset;
    AlignedVector4 *rotation;
    AlignedVector4 *scale;
    int done;
    int state;

    /* A draw run (main/step_loop.h) moves nothing of the model. */
    if (x1_StepDrawRun)
        return;
    if (task->active == 0)
        return;

    offset = &task->x1_actor->menu.offset;
    rotation = &task->x1_actor->menu.rotation;
    scale = &task->x1_actor->menu.scale;

    state = task->extFuncFlag;
    if (state != 1) {
        if (state > 1)
            return;
        if (state != 0)
            return;
        {
            StudioCamera *camera;
            DoublewordAlignedVector4 camera_rotation;
            DoublewordAlignedVector4 position;

            task->extFuncFlag = 1;
            LocalLightSet(task->x1_actor, 0);
            camera = x1_xglStudioGetCamera2(0);
            memset(&camera_rotation, 0, sizeof(camera_rotation));
            camera_rotation.w = 1.0f;
            position = (DoublewordAlignedVector4){0.0f, 0.0f, 4.0f, 1.0f};
            camera->position.vector = position;
            camera->rotation.vector = camera_rotation;
            x1_MenuModelUnitOpen(task, 2);
        }
    }
    done = 0;
    scale->x += 0.01f;
    if (scale->x >= 1.0f) {
        scale->x = 1.0f;
        done++;
    }
    scale->y = scale->x;
    scale->z = scale->x;
    offset->x += 0.02f;
    if (offset->x >= 1.0f) {
        offset->x = 1.0f;
        done++;
    }
    offset->y -= 0.01f;
    if (offset->y <= -0.3f) {
        offset->y = -0.3f;
        done++;
    }
    rotation->x += 0.01f;
    if (rotation->x >= 0.0f) {
        rotation->x = 0.0f;
        done++;
    }
    rotation->y -= 0.01f;
    if (rotation->y <= -0.7853982f) {
        rotation->y = -0.7853982f;
        done++;
    }
    if (done == 5)
        task->extFuncFlag = 2;
}

/* Model worker for the top menu procurator: sets its resting pose and keeps it open. */
void x1_UmnProcuratorTop(MenuModelUnit *task, void *argument) {
    AlignedVector4 *offset;
    AlignedVector4 *rotation;
    int state;
    Actor *x1_actor;

    /* A draw run (main/step_loop.h) moves nothing of the model. */
    if (x1_StepDrawRun)
        return;
    if (task->active == 0)
        return;

    x1_actor = task->x1_actor;
    offset = &x1_actor->menu.offset;
    rotation = &x1_actor->menu.rotation;

    state = task->extFuncFlag;
    if (state != 1) {
        if (state > 1)
            return;
        if (state != 0)
            return;
        offset->x = 1.0f;
        offset->y = -0.3f;
        rotation->x = 0.0f;
        rotation->y = -0.7853982f;
        LocalLightSet(x1_actor, 0);
        task->extFuncFlag = 1;
    }
    x1_MenuModelUnitOpen(task, 2);
    task->extFuncFlag = 2;
}

/* Model worker that moves the procurator away and ends its task once its transparency is 0. */
void x1_UmnProcuratorGoodBy(MenuModelUnit *task, void *argument) {
    ActorMenuControl *menu;
    AlignedVector4 *rotation;

    /* A draw run (main/step_loop.h) moves nothing of the model. */
    if (x1_StepDrawRun)
        return;
    if (task->active == 0)
        return;

    menu = &task->x1_actor->menu;
    rotation = &task->x1_actor->menu.rotation;

    switch (task->extFuncFlag) {
    case 0:
        task->extFuncFlag = 1;
        LocalLightSet(task->x1_actor, 0);
        x1_MenuModelUnitOpen(task, 3);
    case 1:
        menu->offset.x += 0.4f;
        rotation->y += 0.4f;
        if (menu->transparency == 0.0f)
            task->taskPhase = -1;
        break;
    }
}

/* Selects the procurator model worker for the current mode, creating the model on first use. */
void x1_UmnProcuratorSet(void) {
    switch (x1_UmnWork.mode) {
    case UMN_MODE_TOP_MENU:
        if (x1_UmnModelUkn == 0)
            x1_MenuModelCreate(&x1_UmnModelUkn, UMN_PROCURATOR_MODEL_ID);
        x1_MenuModelExtFuncSet(x1_UmnModelUkn, x1_UmnProcuratorTop, 0);
        break;
    case UMN_MODE_MAIL:
        if (x1_UmnModelUkn == 0)
            x1_MenuModelCreate(&x1_UmnModelUkn, UMN_PROCURATOR_MODEL_ID);
        x1_MenuModelExtFuncSet(x1_UmnModelUkn, x1_UmnProcuratorMail, 0);
        break;
    default: do { x1_MenuModelExtFuncSet(x1_UmnModelUkn, x1_UmnProcuratorGoodBy, 0);
        } while (0);
        break;
    }
}

const char x1_manzaiFlagDebugFormat[16] = "flag %4x";

const char x1_manzaiWindowPhaseDebugFormat[16] = "man_win %2d";

const UmnLightSet x1_manzaiModelLightTable = {{{0.3f, 0.3f, 0.3f, 1.0f},
                                            {0.55f, 0.55f, 0.55f, 1.0f},
                                            {0.35f, 0.35f, 0.35f, 1.0f},
                                            {0.55f, 0.55f, 0.55f, 1.0f},
                                            {0.171f, 0.023f, -0.985f, 1.0f},
                                            {0.688f, 0.643f, 0.336f, 1.0f},
                                            {-0.156f, 0.022f, 0.988f, 1.0f}}};

const DoublewordAlignedVector4 x1_manzaiSubWindowCameraOffsetVector = {0.0f, 0.88f, 0.5f, 1.0f};

const char x1_manzaiModelStateDebugFormat[16] = "%2d";

const DoublewordAlignedVector4 x1_manzaiSubWindowFaceOffsetVector = {0.04f, 1.0f, 2.25f, 1.0f};
