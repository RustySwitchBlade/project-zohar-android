#include "common.h"
#include "shared.h"
#include "main/db_light_write.h"
#include "main/msg_init.h"
#include "main/ew_sprt_set_cursor_uv.h"
#include "main/transform_vector.h"
#include "main/tslider_create.h"
#include "main/twsys_init.h"
#include "twsys_init.h"
#include "main/xgl_sound.h"
#include "main/xgl_font.h"
#include "x1_release.h"
#include "main/step_loop.h"
#include "x1_script_mem.h"
#include "x1_text.h"
#include "x1_debug_text.h"
#include "x1_frame.h"

/*
 * The font control strings TWSYS_draw emits before a component's own drawing
 * code: the same setup for every window-like kind, and a variant for the
 * scene window, differing only in the two counts at offsets 1 and 4.
 */
/* Text: {effect 2}{effect params}{blend}{color #808080} */
#define TWSYS_DRAW_WINDOW_FONT "\x0d\x02\x0e\x02\x03\x18\x18\x18\x0f\x00\x00\x80\x0c\x80\x80\x80"

/* Text: {effect 3}{effect params}{blend}{color #808080} */
#define TWSYS_DRAW_SCENE_FONT "\x0d\x03\x0e\x02\x02\x18\x18\x18\x0f\x00\x00\x80\x0c\x80\x80\x80"

/*
 * The text-window fields of TComponent (include/main/twsys_init.h) as this file uses them:
 *  - pixelWidth and pixelHeight are read as signed values by TW_setPos for its centering
 *    and by TWIN_popScene for its line limit.
 *  - line_pitch is the vertical advance of a line: TWIN_drawScene2 multiplies the current
 *    line index by it to place the cursor.
 *  - layout_offset is set here and by the script's setSize. No function in this file
 *    reads it back.
 *  - line_count bounds the loops of TWIN_update2, TWIN_popCF and TWIN_popScene over the
 *    line pointers.
 */

typedef union EwLabelBody {
    EwLabelWidget label;
    EwContainerWidget x1_container;
} EwLabelBody;

typedef struct WindowOwnerPrefix {
    unsigned char unmodeled_00[0x10];
    Vector4 position;
} WindowOwnerPrefix;

/* A label's text-line slot as the menu fills it: the menu's item texts are
 * const strings (TMENU_setItem keeps the caller's text), the label reads the
 * same slot as its char ** line array. */
typedef union EwLabelSlot {
    char **textLines;
    const char **readOnlyTextLines;
} EwLabelSlot;

extern const char x1_twsysResetControl[];
extern const char x1_twinStyleControl[];
extern const unsigned char x1_twinLabelStyleControl[];

void x1_TW_setPos(TComponent *component);
void x1_TMENU_updateDefault(TComponent *component);
void x1_TWIN_update2(TComponent *component);
void x1_TMENU_drawDefault(TComponent *component);
void x1_TWIN_draw2(TComponent *component);
void x1_TWIN_drawScene2(TComponent *component);
void x1_TMENU_init(TComponent *component);

void x1_xglStudioGetCamera(StudioCamera **camera, int index);
void *x1_XTK_getWindowOwner(void);

/* EUC-JP: lead byte of the full-width digits and letters (row 3), and the first
 * lead byte of a two-byte character. */
#define EUC_FULLWIDTH_ALNUM_LEAD 0xA3

/* Layout offset and position TWIN_create2 starts from. */
#define TWIN_CREATE_LAYOUT_OFFSET 45
#define TWIN_CREATE_X 16.0f
#define TWIN_CREATE_Y 305.0f

/* Text: {reset} */
const char x1_twsysResetControl[8] = "\x0b";

static Vector4 vSample = {.x = 0.0f, .y = 0.0f, .z = 0.0f, .w = 1.0f};

/* Text: {style 0} */
const char x1_twinStyleControl[3] = "\031\000";

/*
 * One slot of the component table: a text window or a slider, or a menu. The original read
 * the same 0x5B0 bytes through the view of the slot's kind.
 */
typedef union TComponentSlot {
    TComponent component;
    TMenu menu;
} TComponentSlot;

/*
 * The component table. It was a static array. Scripts hold windows and menus as objects,
 * so the port keeps the table in the game's range and makes it on first use, and again
 * when the script machine's memory was closed in between. Without a game range (a tool
 * that runs the toolkit alone) the static table below serves, and a script cannot refer
 * to its slots.
 */
static TComponentSlot *tcomponent;

static TComponentSlot tcomponentOutsideRange[TWSYS_SLOT_COUNT];

/* Status of the four groups that the two group bits of kindAndGroup can name. The original
 * declared three bytes and a fourth one behind them, and cleared all four together. */
static unsigned char groupStatus[4];

static void twsysShownForget(int slotIndex);
static unsigned int twinPress(TComponent *window, unsigned int pressed);
static unsigned int tmenuDecide(TMenu *menu, const XglPadRecord *pad);
static unsigned int tmenuMove(TMenu *menu, const XglPadRecord *pad, int oldSelection);

static TComponentSlot *componentTable(void) {
    if (zmem_range_base() == 0) {
        return tcomponentOutsideRange;
    }
    if (tcomponent == 0 || !x1_script_ptr_ok(tcomponent, sizeof(TComponentSlot) * TWSYS_SLOT_COUNT)) {
        tcomponent = x1_script_record_alloc(sizeof(TComponentSlot) * TWSYS_SLOT_COUNT, "x1 window components");
        if (tcomponent == 0) {
            return tcomponentOutsideRange;
        }
    }
    return tcomponent;
}

/*
 * Clears every component slot and the group states, then initializes the
 * event widget and message buffer subsystems.
 */
void x1_TWSYS_init(void) {
    TComponentSlot *table = componentTable();
    int slotIndex;
    int group;

    for (slotIndex = 0; slotIndex < TWSYS_SLOT_COUNT; slotIndex++) {
        table[slotIndex].component.flags = 0;
        table[slotIndex].component.closeState = 0;
    }
    for (group = 3; group >= 0; group--) {
        groupStatus[group] = 0;
    }
    x1_EW_init();
    x1_MBUF_init();
}

void x1_TWSYS_setGRPStatus(int group, int status) {
    groupStatus[group] = (unsigned char)status;
}

unsigned char x1_TWSYS_getGRPStatus(int group) {
    return groupStatus[group];
}

/*
 * Returns the component at slotIndex, or the first inactive slot when
 * slotIndex is negative (NULL when none is free). The slot index is stored in
 * the high byte of kindAndGroup. An index past the table gives NULL: the
 * original did not check it.
 */
TComponent *x1_TWSYS_createComponent(int slotIndex, int kindAndGroup) {
    TComponentSlot *table = componentTable();
    int candidateIndex;
    TComponent *component;

    if (slotIndex < 0) {
        for (candidateIndex = 0; candidateIndex < TWSYS_SLOT_COUNT; candidateIndex++) {
            component = &table[candidateIndex].component;
            if (!(component->flags & TCOMP_FLAG_ACTIVE)) {
                slotIndex = candidateIndex;
                break;
            }
        }
        if (slotIndex < 0) {
            return 0;
        }
    }
    if (slotIndex >= TWSYS_SLOT_COUNT) {
        return 0;
    }
    component = &table[slotIndex].component;
    component->kindAndGroup = (slotIndex << 8) | kindAndGroup;
    twsysShownForget(slotIndex);
    return component;
}

/*
 * The components on the frames between two logic frames.
 *
 * The updates run once per logic frame, in the field's logic frame code, and keep the state
 * that scripts wait on. On the frames between, x1_TWSYS_piece takes the presses that end a
 * window's wait or work a menu or a slider from the frame pads, in the frame they are made in,
 * and the fades and the scroll of the windows are drawn between their values before and after
 * the last update (TwsysShown). The draw writes the value it shows into the field the widget
 * reads, and the next update first gives the field its own value back.
 */
typedef struct TwsysShown {
    int valid;       /* the component of the slot was updated and the values below are its own */
    int shown;       /* the fields hold the values the draw wrote */
    int fixFrom;     /* the mask's fix word before and after the last update */
    int fixTo;
    int fixShown;
    int offsetFrom;  /* a text window's text offset before and after the last update */
    int offsetTo;
    int offsetShown;
} TwsysShown;

static TwsysShown twsysShown[TWSYS_SLOT_COUNT];

/* The part of the logic frame since the last update that the picture shows: 1 at the
 * original rate. */
static float twsysReached = 1.0f;
static int twsysSlotFlushed = 0;

/* PORT: whether field.fast_text is enabled for the running session. */
static int x1_fastTextOn(void) {
    const ZGameRunArgs *session = x1_frame_session();
    return session != 0 && session->fast_text_on != 0 && session->fast_text_on(session->service_user);
}

static void twinArmWaitState(TComponent *window);
static void twinFlushCF(TComponent *window);
static void tmenuFlushReveal(TMenu *menu);

/* A new component in the slot: nothing is drawn between values of the one before. */
static void twsysShownForget(int slotIndex) {
    twsysShown[slotIndex].valid = 0;
    twsysShown[slotIndex].shown = 0;
}

/* The mask widget of a component, or null: text windows and menus have one. */
static EwMaskWidget *twsysMask(TComponentSlot *slot) {
    switch (slot->component.kindAndGroup & TCOMP_KIND_MASK) {
    case TCOMP_KIND_MENU: return (EwMaskWidget *)slot->menu.widgets[TMENU_WIDGET_MASK];
    case TCOMP_KIND_SLIDER: return 0;
    default: return (EwMaskWidget *)slot->component.widgets[TWIN_WIDGET_MASK];
    }
}

/* 1 for a text window, whose text offset scrolls. */
static int twsysScrolls(const TComponent *component) {
    switch (component->kindAndGroup & TCOMP_KIND_MASK) {
    case TCOMP_KIND_MENU:
    case TCOMP_KIND_SLIDER: return 0;
    default: return 1;
    }
}

/* Gives the fields of a slot back the values of its last update where the draw changed them. */
static void twsysShownRestore(int slotIndex, TComponentSlot *slot) {
    TwsysShown *record = &twsysShown[slotIndex];
    EwMaskWidget *mask;

    if (!record->valid || !record->shown) {
        return;
    }
    record->shown = 0;
    mask = twsysMask(slot);
    if (mask != 0 && mask->mask.fix == record->fixShown) {
        mask->mask.fix = record->fixTo;
    }
    if (twsysScrolls(&slot->component) && (short)slot->component.textVerticalOffset == record->offsetShown) {
        slot->component.textVerticalOffset = (unsigned short)record->offsetTo;
    }
}

/* The mask's two intensities between two fix words, the other bits of the second. */
static int twsysFixBetween(int from, int to, float reached) {
    int first = x1_StepBetween((from >> 8) & 0xFF, (to >> 8) & 0xFF, reached);
    int second = x1_StepBetween((from >> 16) & 0xFF, (to >> 16) & 0xFF, reached);

    return (to & ~0x00FFFF00) | (first << 8) | (second << 16);
}

/* Writes into the fields of a slot the values that the picture shows. */
static void twsysShownApply(int slotIndex, TComponentSlot *slot) {
    TwsysShown *record = &twsysShown[slotIndex];
    EwMaskWidget *mask;
    int scrolls;

    if (!record->valid || !(slot->component.flags & TCOMP_FLAG_ACTIVE)) {
        record->valid = 0;
        return;
    }
    mask = twsysMask(slot);
    scrolls = twsysScrolls(&slot->component);
    /* A field that someone else set since belongs to them: the record is dropped. */
    if ((mask != 0 && mask->mask.fix != (record->shown ? record->fixShown : record->fixTo)) ||
        (scrolls &&
         (short)slot->component.textVerticalOffset != (record->shown ? record->offsetShown : record->offsetTo))) {
        record->valid = 0;
        return;
    }
    if (mask != 0) {
        record->fixShown = twsysFixBetween(record->fixFrom, record->fixTo, twsysReached);
        mask->mask.fix = record->fixShown;
    }
    if (scrolls) {
        record->offsetShown = x1_StepBetween(record->offsetFrom, record->offsetTo, twsysReached);
        slot->component.textVerticalOffset = (unsigned short)record->offsetShown;
    }
    record->shown = 1;
}

/* Runs the per-frame update of every active component whose group allows it. */
void x1_TWSYS_update(void) {
    TComponentSlot *table = componentTable();
    TComponent *component;
    int slotIndex;
    unsigned int group;
    unsigned int kind;

    twsysReached = x1_Step.dt;
    for (slotIndex = 0; slotIndex < TWSYS_SLOT_COUNT; slotIndex++) {
        twsysShownRestore(slotIndex, &table[slotIndex]);
        /* A component that this update leaves alone shows no motion. */
        twsysShown[slotIndex].fixFrom = twsysShown[slotIndex].fixTo;
        twsysShown[slotIndex].offsetFrom = twsysShown[slotIndex].offsetTo;
    }
    for (slotIndex = 0; slotIndex < TWSYS_SLOT_COUNT; slotIndex++) {
        component = &table[slotIndex].component;
        group = (component->kindAndGroup >> 4) & 3;
        if (!(groupStatus[group] & TWSYS_GROUP_UPDATE_OFF)) {
            kind = component->kindAndGroup & TCOMP_KIND_MASK;
            if (component->flags & TCOMP_FLAG_ACTIVE) {
                TwsysShown *record = &twsysShown[slotIndex];
                EwMaskWidget *mask = twsysMask(&table[slotIndex]);
                /* A text window on its last line that scrolls in this update moves its lines up
                 * by one when the scroll ends, and its offset starts over. */
                int lastScroll = twsysScrolls(component) && component->state == TCOMP_STATE_SCROLL_LINE &&
                                 component->currentLineIndex >= component->line_count - 1;

                record->fixFrom = mask != 0 ? mask->mask.fix : 0;
                record->offsetFrom = (short)component->textVerticalOffset;
                twsysSlotFlushed = 0;
                switch (kind) {
                case TCOMP_KIND_MENU: x1_TMENU_updateDefault(component); break;
                case TCOMP_KIND_SLIDER: x1_TSLIDER_updateDefault(component); break;
                case TCOMP_KIND_TEXT:
                case TCOMP_KIND_TEXT_FIELD: x1_TWIN_update2(component); break;
                case TCOMP_KIND_TEXT_SCENE: x1_TWIN_update2(component); break;
                }
                record->valid =
                    !twsysSlotFlushed && (component->flags & TCOMP_FLAG_ACTIVE) != 0 && twsysMask(&table[slotIndex]) == mask;
                record->shown = 0;
                if (record->valid) {
                    record->fixTo = mask != 0 ? mask->mask.fix : 0;
                    record->offsetTo = (short)component->textVerticalOffset;
                    if (lastScroll && component->state == TCOMP_STATE_IDLE) {
                        record->offsetFrom += TWIN_CF_LINE_PITCH;
                    }
                }
            }
        }
    }
}

/*
 * A piece of the field's frame that starts no logic frame. The picture moves on toward the
 * values of the last update, and on a frame without a logic frame the presses of the frame
 * pad do what the update does with them, so that a window or a menu answers in the frame of
 * the press. What the presses change is seen by the scripts at the next logic frame, as a
 * press made then. The frame that starts a logic frame leaves its presses to the update.
 */
void x1_TWSYS_piece(void) {
    TComponentSlot *table = componentTable();
    const XglPadRecord *pad;
    unsigned int takenPressed = 0;
    unsigned int takenDirections = 0;
    int slotIndex;

    twsysReached += x1_Step.dt;
    if (twsysReached > 1.0f) {
        twsysReached = 1.0f;
    }
    if (x1_StepDrawTick) {
        return;
    }
    pad = x1_StepPad(0);
    for (slotIndex = 0; slotIndex < TWSYS_SLOT_COUNT; slotIndex++) {
        TComponent *component = &table[slotIndex].component;
        unsigned int group = (component->kindAndGroup >> 4) & 3;
        unsigned int kind = component->kindAndGroup & TCOMP_KIND_MASK;

        if ((groupStatus[group] & TWSYS_GROUP_UPDATE_OFF) || !(component->flags & TCOMP_FLAG_ACTIVE)) {
            continue;
        }
        if (!(component->flags & TCOMP_FLAG_RUN)) {
            continue;
        }
        switch (kind) {
        case TCOMP_KIND_MENU:
            if (component->flags & TCOMP_FLAG_WAIT) {
                if (component->state == TCOMP_STATE_INPUT) {
                    TMenu *menu = (TMenu *)component;
                    int oldSelection = menu->selectedItem;
                    unsigned int taken = tmenuDecide(menu, pad);

                    if (taken == 0) {
                        taken = tmenuMove(menu, pad, oldSelection);
                    }
                    takenPressed |= taken;
                    takenDirections |= taken;
                } else if (component->state == TCOMP_STATE_REVEAL && x1_fastTextOn() &&
                           ((TMenu *)component)->queryQueue.tail > 0 && (pad->pressed & PAD_CIRCLE)) {
                    tmenuFlushReveal((TMenu *)component);
                    twsysShownForget(slotIndex);
                    takenPressed |= PAD_CIRCLE;
                    takenDirections |= PAD_CIRCLE;
                }
            }
            break;
        case TCOMP_KIND_SLIDER:
            if ((component->flags & TCOMP_FLAG_WAIT) && component->state == TCOMP_STATE_INPUT) {
                unsigned int taken = x1_TSLIDER_decide(component, pad);

                taken |= x1_TSLIDER_move(component, pad);
                takenPressed |= taken;
                takenDirections |= taken;
            }
            break;
        case TCOMP_KIND_TEXT_SCENE:
            if (component->flags & TCOMP_FLAG_WAIT) {
                unsigned int taken = twinPress(component, pad->pressed);

                takenPressed |= taken;
                takenDirections |= taken;
            }
            break;
        default:
            if (x1_fastTextOn() && (pad->pressed & PAD_CIRCLE) &&
                (((component->flags & (TCOMP_FLAG_OPEN | TCOMP_FLAG_WAIT)) == TCOMP_FLAG_OPEN &&
                  component->state == TCOMP_STATE_IDLE && component->queue.tail > 0) ||
                 ((component->flags & TCOMP_FLAG_WAIT) && component->state == TCOMP_STATE_SCROLL_LINE))) {
                twinFlushCF(component);
                twinArmWaitState(component);
                twsysShownForget(slotIndex);
                takenPressed |= PAD_CIRCLE;
                takenDirections |= PAD_CIRCLE;
            } else if (component->flags & TCOMP_FLAG_WAIT) {
                unsigned int taken = twinPress(component, pad->pressed);

                takenPressed |= taken;
                takenDirections |= taken;
            }
            break;
        }
    }
    x1_StepPadTaken(0, takenPressed, takenDirections);
}

/*
 * Draws every active component whose group allows it, each after a font reset
 * and the font setup for its kind, then draws the event widgets.
 */
void x1_TWSYS_draw(void) {
    TComponentSlot *table = componentTable();
    TComponent *component;
    int slotIndex;
    unsigned int group;
    unsigned int kind;

    for (slotIndex = 0; slotIndex < TWSYS_SLOT_COUNT; slotIndex++) {
        component = &table[slotIndex].component;
        group = (component->kindAndGroup >> 4) & 3;
        twsysShownApply(slotIndex, &table[slotIndex]);
        if (!(groupStatus[group] & TWSYS_GROUP_DRAW_OFF)) {
            if (component->flags & TCOMP_FLAG_ACTIVE) {
                x1_xglFontPrintDirectOT(EW_ORDER_TEXT, x1_twsysResetControl);
                kind = component->kindAndGroup & TCOMP_KIND_MASK;
                switch (kind) {
                case TCOMP_KIND_MENU:
                    x1_xglFontPrintDirectOT(EW_ORDER_TEXT, TWSYS_DRAW_WINDOW_FONT);
                    x1_TMENU_drawDefault(component);
                    break;
                case TCOMP_KIND_SLIDER:
                    x1_xglFontPrintDirectOT(EW_ORDER_TEXT, TWSYS_DRAW_WINDOW_FONT);
                    x1_TSLIDER_drawDefault(component);
                    break;
                case TCOMP_KIND_TEXT:
                case TCOMP_KIND_TEXT_FIELD:
                    x1_xglFontPrintDirectOT(EW_ORDER_TEXT, TWSYS_DRAW_WINDOW_FONT);
                    x1_TWIN_draw2(component);
                    break;
                case TCOMP_KIND_TEXT_SCENE:
                    x1_xglFontPrintDirectOT(EW_ORDER_TEXT, TWSYS_DRAW_SCENE_FONT);
                    x1_TWIN_drawScene2(component);
                    break;
                }
            }
        }
    }
    x1_EW_draw();
}

/*
 * Parses a signed integer in the given radix. A negative length means the
 * string is NUL-terminated. Returns 0 when the value overflows.
 */
int x1_PARSE_int(const char *text, int length, int radix) {
    int value = 0;
    int index = 0;
    int negative = 0;
    int limit;
    int cutoff;
    unsigned int digit;

    if (length < 0) {
        length = strlen(text);
    }
    if (text[0] == '-') {
        negative = 1;
        index = 1;
        limit = -2147483647 - 1;
    } else {
        limit = -2147483647;
    }
    cutoff = limit / radix;
    if (index < length) {
        digit = text[index++];
        if (digit - '0' < 10) {
            digit -= '0';
        } else if (digit - 'a' < 26) {
            digit -= 'a';
            digit += 10;
        } else if (digit - 'A' < 26) {
            digit -= 'A';
            digit += 10;
        }
        value = -digit;
        while (index < length) {
            digit = text[index++];
            if (digit - '0' < 10) {
                digit -= '0';
            } else if (digit - 'a' < 26) {
                digit -= 'a';
                digit += 10;
            } else if (digit - 'A' < 26) {
                digit -= 'A';
                digit += 10;
            }
            if (value < cutoff) {
                return 0;
            }
            value *= radix;
            if (value < limit + (int)digit) {
                return 0;
            }
            value -= digit;
        }
    }
    if (negative) {
        return value;
    }
    return -value;
}

/*
 * Writes value as decimal text (with a leading '-' when negative) into
 * destination, and returns a pointer past the last character written. The
 * digits are produced two at a time from the tables of main/msg_init.c.
 */
unsigned char *x1_STRING_int(unsigned char *destination, int value) {
    unsigned char buffer[16];
    unsigned char *x1_cursor;
    unsigned int magnitude;
    unsigned int pair;
    unsigned int radix;
    int negative;
    int x1_start;

    /* The magnitude is unsigned so that the most negative value has one too. The original
     * negated it as a signed number and then indexed the digit tables with a negative pair. */
    magnitude = (unsigned int)value;
    negative = magnitude >> 31;
    if (negative) {
        magnitude = 0u - magnitude;
    }
    radix = 100;
    x1_cursor = &buffer[12];
    x1_start = 12;
    do {
        pair = magnitude % radix;
        x1_cursor--;
        x1_start--;
        *x1_cursor = x1_radixTenUnits[pair];
        x1_cursor--;
        x1_start--;
        *x1_cursor = x1_radixTenTenths[pair];
        magnitude /= radix;
    } while (magnitude != 0);

    if (*x1_cursor == '0') {
        x1_start++;
    }
    if (negative) {
        x1_start--;
        buffer[x1_start] = '-';
    }
    memcpy(destination, &buffer[x1_start], 12 - x1_start);
    return destination - x1_start + 12;
}

/*
 * Converts an ASCII string to EUC-JP full-width letters and digits. Bytes below
 * the first multi-byte lead are dropped. Two-byte characters are copied.
 */
void x1_STRING_h2zEUC(char *destination, const char *source) {
    int character;

    character = *source++;
    while (character != 0) {
        if (character >= '0' && character <= '9') {
            *destination++ = EUC_FULLWIDTH_ALNUM_LEAD;
            *destination++ = character - 0x80;
        } else if (character >= 'a' && character <= 'z') {
            *destination++ = EUC_FULLWIDTH_ALNUM_LEAD;
            *destination++ = character - 0x80;
        } else if (character >= 'A' && character <= 'Z') {
            *destination++ = EUC_FULLWIDTH_ALNUM_LEAD;
            *destination++ = character + 0x60;
        } else if (character < EUC_FIRST_MULTIBYTE_LEAD) {
        } else {
            *destination++ = character;
            *destination++ = *source++;
        }
        character = *source++;
    }
    *destination = 0;
}

/*
 * Formats value into a local digit buffer in base 2^bitsPerDigit. The buffer is never read
 * back. The shift is arithmetic, so a negative value never reaches zero: the original then
 * wrote below the buffer without end. The port stops at the start of the buffer.
 */
void x1_STRING_toUInt(void *unused, int value, int bitsPerDigit) {
    char buffer[32];
    unsigned int digitMask;
    int position;

    digitMask = (1u << bitsPerDigit) - 1;
    position = 32;
    do {
        buffer[--position] = x1_digits[value & digitMask];
        value >>= bitsPerDigit;
    } while (value != 0 && position > 0);
}

/*
 * Places a follow-owner component above its owner's position: projects the
 * owner's anchor through the camera, then clamps the box to the screen.
 */
void x1_TW_setPos(TComponent *component) {
    Vector4 anchorPosition;
    Vector4 direction;
    Vector4 cameraDelta;
    Matrix4 savedMatrix;
    Vector4 offsets;
    StudioCamera *cameras[1];
    StudioCamera *sourceCamera;
    Vector4 *cameraPosition;
    WindowOwnerPrefix *owner;
    Vector4 *ownerPosition;
    /* The projected point and the transform's parameter block. The original kept both in
     * the fast work memory. */
    Vector4 projectedPoint;
    TransformParams transform;
    Vector4 *projected = &projectedPoint;
    TransformParams *params = &transform;
    int halfWidth;
    int halfHeight;
    float screenShiftX;
    float screenShiftY;
    float distanceOffset;
    float rightEdge;

    owner = x1_XTK_getWindowOwner();
    if (owner == 0 || !(component->flags & TCOMP_FLAG_FOLLOW_OWNER))
        return;

    ownerPosition = &owner->position;
    anchorPosition.x = ownerPosition->x;
    anchorPosition.y = ownerPosition->y + 1.6f;
    anchorPosition.z = ownerPosition->z;
    component->ownerPosition = ownerPosition;
    anchorPosition.w = 1.0f;
    /* Project the anchor through the camera into screen space. */
    x1_xglMatrixStackUnit();
    x1_xglMatrixStackTrans(&anchorPosition.x);
    x1_xglMatrixStackSave(savedMatrix);
    x1_xglStudioGetCamera(&cameras[0], 0);
    sourceCamera = cameras[0];
    params->local = &savedMatrix;
    memcpy(params->world, sourceCamera->viewMatrix, sizeof(params->world));
    params->screenOffset = sourceCamera->screenOffset;
    params->screenScale = sourceCamera->screenScale;
    x1_transformVector(projected, &vSample, 1, params);
    cameraPosition = &cameras[0]->position.vector;
    projected->x -= 2048.0f;
    projected->y = projected->y - 2048.0f;

    /* Distance from the anchor to the camera: the difference of the three coordinates,
     * with the anchor's fourth component kept. */
    cameraDelta.x = anchorPosition.x - cameraPosition->x;
    cameraDelta.y = anchorPosition.y - cameraPosition->y;
    cameraDelta.z = anchorPosition.z - cameraPosition->z;
    cameraDelta.w = anchorPosition.w;
    x1_xglVectorLength(&projected->z, &cameraDelta);
    if (projected->z > 2.5f)
        projected->z = 2.5f;
    projected->z = 2.5f - projected->z;
    direction.x = 0.0f < projected->x ? -1.0f : 1.0f;
    direction.y = -1.0f;
    /* Offset the box from the anchor, scaled by the distance term. */
    halfWidth = (short)component->pixelWidth / 2;
    halfHeight = (short)component->pixelHeight / 2;
    offsets.x = (float)(halfWidth + 16) * direction.x;
    offsets.y = -(float)(halfHeight + 16);
    screenShiftY = (float)(EW_SCREEN_HEIGHT / 2 - halfHeight);
    distanceOffset = 40.0f * projected->z;
    {
        float shiftX = offsets.x + distanceOffset * direction.x;

        projected->x += shiftX;
    }
    projected->y += offsets.y + distanceOffset * direction.y;
    screenShiftX = (float)(EW_SCREEN_WIDTH / 2 - halfWidth);
    projected->x += screenShiftX;
    projected->y += screenShiftY;
    /* Keep the box on screen: x between 8 and rightEdge, y at least 8. A wide picture lets the
     * box follow its owner out to the edges of the picture. */
    if (8.0f - (float)x1_frame_picture_extend() > projected->x)
        projected->x = 8.0f - (float)x1_frame_picture_extend();
    rightEdge = (float)(504 + x1_frame_picture_extend() - (short)component->pixelWidth);
    if (projected->x > rightEdge)
        projected->x = rightEdge;
    if (8.0f > projected->y) {
        float clampDelta = projected->y - 8.0f;

        offsets.z = clampDelta;
        projected->y = 8.0f;
        projected->x -= offsets.z * direction.x * 0.5f;
    }
    if (projected->x < 8.0f - (float)x1_frame_picture_extend())
        projected->x = 8.0f - (float)x1_frame_picture_extend();
    if (rightEdge < projected->x)
        projected->x = rightEdge;
    if (projected->y > 224.0f)
        projected->y = 224.0f;
    component->x = projected->x;
    component->y = projected->y;
}

/* Configures a field-conversation text window's line pitch, layout offset,
 * line count and on-screen size. */
void x1_WIN_initCF(TComponent *window) {
    window->line_pitch = TWIN_CF_LINE_PITCH;
    window->layout_offset = TWIN_CF_LAYOUT_OFFSET;
    window->line_count = TWIN_LINE_COUNT;
    window->pixelWidth = TWIN_CF_WIDTH;
    window->pixelHeight = TWIN_CF_HEIGHT;
}

/* Configures a scene-message text window's line pitch, layout offset, line
 * count and on-screen size. */
void x1_WIN_initScene(TComponent *window) {
    const int japanese = x1_release_is_japanese();

    window->line_pitch = japanese ? TWIN_SCENE_LINE_PITCH_JAPAN : TWIN_SCENE_LINE_PITCH;
    window->layout_offset = TWIN_SCENE_LAYOUT_OFFSET;
    window->line_count = TWIN_LINE_COUNT;
    window->pixelWidth = TWIN_SCENE_WIDTH;
    window->pixelHeight = japanese ? TWIN_SCENE_HEIGHT_JAPAN : TWIN_SCENE_HEIGHT;
}

/*
 * Resets a text window's line state, lays out its line and caption buffers,
 * and marks it active, running, following its owner and opening.
 */
void x1_TWIN_init2(TComponent *window) {
    unsigned int kind;
    unsigned int flagsValue;
    unsigned int stateValue;
    char *lineBuffer;
    int lineIndex;

    window->initializationWord1 = 0;
    window->currentLineIndex = 0;
    kind = window->kindAndGroup & TCOMP_KIND_MASK;
    window->lineCharacterOffset = 0;
    window->currentPage = 0;
    switch (kind) {
    case TCOMP_KIND_TEXT_FIELD:
    default: x1_WIN_initCF(window); break;
    case TCOMP_KIND_TEXT_SCENE: x1_WIN_initScene(window); break;
    }

    /* The script's setSize can ask for any count. More lines than the slot has room for
     * ran into the next slot in the original. */
    if (window->line_count > TWIN_LINE_COUNT_MAX) {
        window->line_count = TWIN_LINE_COUNT_MAX;
    }
    window->lineBufferPointers = window->lineData;
    lineBuffer = (char *)(window->lineData + window->line_count);
    for (lineIndex = 0; lineIndex < window->line_count; lineIndex++) {
        window->lineBufferPointers[lineIndex] = lineBuffer;
        *lineBuffer = 0;
        lineBuffer += TWIN_LINE_BUFFER_SIZE;
    }
    window->textOutput = lineBuffer;
    flagsValue = TCOMP_FLAG_FOLLOW_OWNER | TCOMP_FLAG_ACTIVE | TCOMP_FLAG_RUN;
    *lineBuffer = 0;
    lineBuffer += TWIN_CAPTION_BUFFER_SIZE;
    stateValue = TCOMP_STATE_OPENING;
    window->textScratchBuffer = lineBuffer;
    window->state = (unsigned short)stateValue;
    window->flags = flagsValue;
    window->closeState = 0;
    window->initializationWord0 = 0;
}

/* Returns 1 when an active component is in a group that is not update-disabled, else 0. */
int x1_WIN_checkActiveWindow(void) {
    TComponentSlot *table = componentTable();
    TComponent *component;
    int slotIndex;
    unsigned int group;

    for (slotIndex = 0; slotIndex < TWSYS_SLOT_COUNT; slotIndex++) {
        component = &table[slotIndex].component;
        group = (component->kindAndGroup >> 4) & 3;
        if (groupStatus[group] & TWSYS_GROUP_UPDATE_OFF) {
            continue;
        }
        if (component->flags & TCOMP_FLAG_ACTIVE) {
            return 1;
        }
    }
    return 0;
}

/*
 * Creates a text window with its widget tree and message buffer. Returns 0
 * when no component slot or message buffer is free. The label widget's
 * textLines points at the window's line buffer pointers.
 */
TComponent *x1_TWIN_create2(int index) {
    TComponent *window;
    MsgBuffer *messageBuffer;
    EwContainerWidget *root;
    EwMaskWidget *mask;
    EwLabelWidget *label;
    EwWidget *widget;
    int childIndex;

    window = x1_TWSYS_createComponent(index, 0);
    if (window == 0) {
        return 0;
    }
    messageBuffer = x1_MBUF_create2();
    if (messageBuffer == 0) {
        return 0;
    }
    window->layout_offset = TWIN_CREATE_LAYOUT_OFFSET;
    window->line_count = TWIN_LINE_COUNT;
    window->x = TWIN_CREATE_X;
    window->y = TWIN_CREATE_Y;
    window->textVerticalOffset = 0;
    x1_TWIN_init2(window);
    for (childIndex = TWIN_WIDGET_COUNT - 1; childIndex >= 0; childIndex--) {
        window->widgets[childIndex] = 0;
    }

    /* Root container, then mask, clip, label, screen clip, frame and cursor. */
    root = (EwContainerWidget *)x1_EW_create(-1, EW_TYPE_CONTAINER);
    root->x1_container.children = window->widgets;
    root->x1_container.childCapacity = TWIN_WIDGET_COUNT;
    root->flags |= EW_FLAG_VISIBLE;
    window->rootWidget = root;

    widget = x1_EW_create(-1, EW_TYPE_MASK_TEXT_PASS);
    widget->width = 16;
    widget->height = 16;
    x1_EW_addComponent(root, TWIN_WIDGET_MASK, widget);
    mask = (EwMaskWidget *)window->widgets[TWIN_WIDGET_MASK];
    mask->mask.fix = EW_MASK_FIX_FULL;
    mask->mask.blend |= EW_MASK_GRADIENT_HORIZONTAL;

    widget = x1_EW_create(-1, EW_TYPE_CLIP_TEXT_PASS);
    widget->width = 16;
    widget->height = 16;
    x1_EW_addComponent(root, TWIN_WIDGET_CLIP, widget);

    widget = x1_EW_create(-1, EW_TYPE_LABEL);
    label = (EwLabelWidget *)widget;
    label->textLines = window->lineBufferPointers;
    label->lineCount = -1;
    x1_EW_addComponent(root, TWIN_WIDGET_LABEL, widget);

    widget = x1_EW_create(-1, EW_TYPE_CLIP_TEXT_PASS);
    widget->width = EW_SCREEN_WIDTH;
    widget->height = EW_SCREEN_HEIGHT;
    widget->x = 0;
    widget->y = 0;
    widget->drawValue = 0;
    x1_EW_addComponent(root, TWIN_WIDGET_SCREEN_CLIP, widget);
    widget->flags |= EW_FLAG_VISIBLE;

    widget = x1_EW_create(-1, EW_TYPE_FRAME);
    x1_EW_addComponent(root, TWIN_WIDGET_FRAME, widget);

    widget = x1_EW_create(-1, EW_TYPE_SPRITE);
    widget->width = 16;
    widget->height = 16;
    x1_EW_addComponent(root, TWIN_WIDGET_CURSOR, widget);

    /* Attach the message buffer and reset the text queue. */
    window->messageBuffer[0] = messageBuffer;
    window->queue.buffer = messageBuffer->x1_cursor;
    window->queue.size = messageBuffer->capacity;
    window->messageBuffer[1] = 0;
    window->queue.head = 0;
    window->queue.tail = 0;
    window->queue.count = 0;
    window->queue.width = 0;
    switch (window->kindAndGroup & TCOMP_KIND_MASK) {
    case TCOMP_KIND_TEXT_FIELD:
    default: x1_WIN_initCF(window); break;
    case TCOMP_KIND_TEXT_SCENE: x1_WIN_initScene(window); break;
    }
    return window;
}

void x1_TWIN_dispose(TComponent *window) {
    window->flags &= ~(TCOMP_FLAG_ACTIVE | TCOMP_FLAG_OPEN);
    x1_EW_dispose(window->rootWidget);
    if (window->messageBuffer[0] != 0) {
        x1_MBUF_dispose(window->messageBuffer[0]);
    }
    if (window->messageBuffer[1] != 0) {
        x1_MBUF_dispose(window->messageBuffer[1]);
    }
}

/*
 * Pops the next queued unit into the current line of an open, not-waiting
 * field-conversation window, handling control codes and line wrap.
 */
void x1_TWIN_popCF(TComponent *window) {
    MsgQueue *queue;
    int code;

    if ((window->flags & (TCOMP_FLAG_OPEN | TCOMP_FLAG_WAIT)) != TCOMP_FLAG_OPEN) {
        return;
    }
    if (window->queue.tail <= 0) {
        return;
    }
    queue = &window->queue;
    window->queue.limit = (short)window->pixelWidth - 24;
    window->lineCharacterOffset += x1_MSG_queuePop(
        queue, (unsigned char *)window->lineBufferPointers[window->currentLineIndex] + window->lineCharacterOffset, 2);
    window->lineWidths[window->currentLineIndex] = window->queue.width;
    code = window->queue.last;
    if (code >= MSG_CTRL_WAITKEY) {
        switch (code) {
        case MSG_CTRL_WAIT:
            window->state = TCOMP_STATE_WAIT_FRAMES;
            window->waitFrames = window->queue.label.value;
            break;
        case MSG_CTRL_CLOSE: window->state = TCOMP_STATE_CLOSING; break;
        case MSG_CTRL_CLEAR:
            window->queue.count = 0;
            window->state = TCOMP_STATE_CLEAR_TEXT;
            window->queue.width = 0;
            break;
        case MSG_CTRL_WAITKEY:
            window->state = TCOMP_STATE_WAIT_RESULT;
            window->pendingMessage = window->queue.label.value;
            break;
        case MSG_CTRL_CAPTION: strcpy(window->textOutput, (const char *)window->queue.label.text); break;
        }
    } else if (window->queue.width >= window->queue.limit || code == '\n') {
        x1_MSG_queueReset(queue, 10);
        if (window->currentLineIndex >= window->line_count - 1 && window->currentPage >= window->line_count - 1) {
            window->state = TCOMP_STATE_WAIT_SCROLL;
        } else {
            window->state = TCOMP_STATE_SCROLL_LINE;
        }
    }
    if (window->queue.head < window->queue.tail) {
        return;
    }
    x1_MSG_queueReset(queue, 0);
}

/*
 * Pops queued units into the lines of an open, not-waiting scene window,
 * handling control codes and line wrap.
 */
void x1_TWIN_popScene(TComponent *window) {
    TComponent *component = window;
    int code;
    MsgQueue *queue;

    if ((window->flags & (TCOMP_FLAG_OPEN | TCOMP_FLAG_WAIT)) != TCOMP_FLAG_OPEN) {
        return;
    }
    if (window->queue.tail <= 0) {
        return;
    }
    queue = &window->queue;
    do {
        window->queue.limit = component->pixelWidth;
        window->lineCharacterOffset += x1_MSG_queuePop(
            queue, (unsigned char *)window->lineBufferPointers[window->currentLineIndex] + window->lineCharacterOffset,
            24);
        window->lineWidths[window->currentLineIndex] = window->queue.width;
        code = window->queue.last;
        if (code >= MSG_CTRL_WAITKEY) {
            switch (code) {
            case MSG_CTRL_WAIT:
                window->state = TCOMP_STATE_WAIT_FRAMES;
                window->waitFrames = window->queue.label.value;
                break;
            case MSG_CTRL_CLOSE: window->state = TCOMP_STATE_CLOSING; break;
            case MSG_CTRL_CLEAR:
                window->queue.count = window->queue.width = 0;
                window->state = TCOMP_STATE_CLEAR_TEXT;
                break;
            case MSG_CTRL_WAITKEY:
                window->state = TCOMP_STATE_WAIT_RESULT;
                window->pendingMessage = window->queue.label.value;
                break;
            case MSG_CTRL_CAPTION: strcpy(window->textOutput, (const char *)window->queue.label.text); break;
            }
            return;
        }
        if (window->queue.width >= (short)component->pixelWidth || code == '\n') {
            x1_MSG_queueReset(queue, 266);
            window->currentLineIndex++;
            window->lineCharacterOffset = 0;
            if ((unsigned int)window->currentLineIndex >= window->line_count) {
                window->currentLineIndex = window->line_count - 1;
                window->state = TCOMP_STATE_WAIT_SCENE;
                window->pendingMessage = window->queue.label.value;
                return;
            }
        }
    } while (window->queue.head < window->queue.tail);
    window->queue.tail = window->queue.head = 0;
}

/*
 * What the circle button does to a text window that waits for it, in the update or on a
 * frame between two updates. Returns the button when the window took it.
 */
static unsigned int twinPress(TComponent *window, unsigned int pressed) {
    int lineIndex;

    if (!(pressed & PAD_CIRCLE)) {
        return 0;
    }
    switch (window->state) {
    case TCOMP_STATE_WAIT_RESULT:
        window->flags &= ~TCOMP_FLAG_WAIT;
        window->state = TCOMP_STATE_IDLE;
        window->closeState = window->pendingMessage;
        return PAD_CIRCLE;
    case TCOMP_STATE_WAIT_SCENE:
        window->flags &= ~TCOMP_FLAG_WAIT;
        window->state = TCOMP_STATE_IDLE;
        window->lineCharacterOffset = 0;
        window->currentLineIndex = 0;
        for (lineIndex = 0; lineIndex < window->line_count; lineIndex++) {
            window->lineBufferPointers[lineIndex][0] = '\0';
        }
        return PAD_CIRCLE;
    case TCOMP_STATE_WAIT_CLEAR:
        window->flags &= ~TCOMP_FLAG_WAIT;
        window->state = TCOMP_STATE_IDLE;
        window->currentLineIndex = 0;
        window->currentPage = 0;
        for (lineIndex = 0; lineIndex < window->line_count; lineIndex++) {
            window->lineBufferPointers[lineIndex][0] = '\0';
        }
        return PAD_CIRCLE;
    case TCOMP_STATE_WAIT_SCROLL:
        window->waitFrames = 0;
        window->state = TCOMP_STATE_SCROLL_LINE;
        return PAD_CIRCLE;
    default: return 0;
    }
}

/* Arms TCOMP_FLAG_WAIT and initial waitFrames for the window's current state. */
static void twinArmWaitState(TComponent *window) {
    switch (window->state) {
    case TCOMP_STATE_IDLE: break;
    case TCOMP_STATE_OPENING:
    case TCOMP_STATE_WAIT_RESULT:
    case TCOMP_STATE_CLEAR_TEXT:
    case TCOMP_STATE_WAIT_CLEAR:
    case TCOMP_STATE_WAIT_SCENE:
    case TCOMP_STATE_WAIT_SCROLL:
        window->waitFrames = 0;
        window->flags |= TCOMP_FLAG_WAIT;
        break;
    case TCOMP_STATE_WAIT_FRAMES: window->flags |= TCOMP_FLAG_WAIT; break;
    case TCOMP_STATE_CLOSING:
        window->waitFrames = TCOMP_CLOSE_FRAMES;
        window->flags |= TCOMP_FLAG_WAIT;
        break;
    case TCOMP_STATE_SCROLL_LINE:
        window->flags |= TCOMP_FLAG_WAIT;
        window->waitFrames = 0;
        break;
    }
}

/* Completes one TCOMP_STATE_SCROLL_LINE step immediately (line advance or rolling buffer shift). */
static void twinAdvanceLineImmediate(TComponent *window) {
    if (window->currentLineIndex >= window->line_count - 1) {
        char *firstLine = window->lineBufferPointers[0];
        int index;

        for (index = 0; index < window->line_count - 1; index++) {
            window->lineWidths[index] = window->lineWidths[index + 1];
            window->lineBufferPointers[index] = window->lineBufferPointers[index + 1];
        }
        firstLine[0] = '\0';
        window->state = TCOMP_STATE_IDLE;
        window->lineBufferPointers[window->currentLineIndex] = firstLine;
        window->flags &= ~TCOMP_FLAG_WAIT;
        window->lineCharacterOffset = 0;
        window->textVerticalOffset = 0;
        if (window->currentPage >= window->line_count - 1) {
            window->currentPage = 0;
        } else {
            window->currentPage++;
        }
    } else {
        window->currentLineIndex++;
        window->currentPage++;
        window->flags &= ~TCOMP_FLAG_WAIT;
        window->state = TCOMP_STATE_IDLE;
        window->lineCharacterOffset = 0;
    }
}

/* PORT: finishes revealing the current page of a field-conversation window on Confirm press,
 * stopping cleanly at page-full, waitkey, timed wait, clear, close, or empty queue. */
static void twinFlushCF(TComponent *window) {
    int step;

    if (window->state == TCOMP_STATE_SCROLL_LINE) {
        twinAdvanceLineImmediate(window);
    }
    for (step = 0; step < 1024; step++) {
        if (window->state != TCOMP_STATE_IDLE || window->queue.tail <= 0) {
            break;
        }
        if ((window->flags & (TCOMP_FLAG_OPEN | TCOMP_FLAG_WAIT)) != TCOMP_FLAG_OPEN) {
            break;
        }
        x1_TWIN_popCF(window);
        if (window->state == TCOMP_STATE_SCROLL_LINE) {
            twinAdvanceLineImmediate(window);
        }
    }
}

/*
 * Advances one text window for a frame: fades its mask in, pops queued text
 * for its kind, and steps its wait and scroll state machine.
 */
void x1_TWIN_update2(TComponent *component) {
    TComponent *window = component;
    unsigned int flags;
    EwMaskWidget *mask;
    EwLabelWidget *label;
    int alpha;
    int index;
    int lineIndex;
    char *firstLine;

    window->frameCounter++;
    flags = window->flags;
    if (flags & TCOMP_FLAG_OPEN) {
        mask = (EwMaskWidget *)window->widgets[TWIN_WIDGET_MASK];
        mask->mask.blend |= EW_MASK_GRADIENT_HORIZONTAL;
        alpha = (mask->mask.fix >> 8) & 0xFF;
        if (alpha != 1) {
            alpha -= 4;
            if (alpha <= 0) {
                label = (EwLabelWidget *)window->widgets[TWIN_WIDGET_LABEL];
                label->colorScale = EW_COLOR_SCALE_NEUTRAL;
                alpha = 1;
            }
            mask->mask.fix = (alpha << 8) | (alpha << 16);
        }
    }
    /* Pop queued text for this window's kind. */
    switch (window->kindAndGroup & TCOMP_KIND_MASK) {
    case TCOMP_KIND_TEXT_FIELD:
    default:
        if (x1_fastTextOn() &&
            (flags & (TCOMP_FLAG_OPEN | TCOMP_FLAG_WAIT | TCOMP_FLAG_RUN)) == (TCOMP_FLAG_OPEN | TCOMP_FLAG_RUN) &&
            window->state == TCOMP_STATE_IDLE && window->queue.tail > 0 && (x1_StepPad(0)->pressed & PAD_CIRCLE)) {
            twinFlushCF(window);
            twsysSlotFlushed = 1;
        } else {
            x1_TWIN_popCF(window);
        }
        break;
    case TCOMP_KIND_TEXT_SCENE: x1_TWIN_popScene(window); break;
    }
    /* Not waiting: pick the wait state that the current state implies. */
    if (!(flags & TCOMP_FLAG_WAIT)) {
        twinArmWaitState(window);
        return;
    }
    if (!(flags & TCOMP_FLAG_RUN)) {
        return;
    }
    /* Waiting: advance on the circle button or when a timer runs out. */
    switch (window->state) {
    case TCOMP_STATE_WAIT_RESULT:
    case TCOMP_STATE_WAIT_SCENE:
        window->waitFrames = (window->waitFrames + 1) & 31;
        twinPress(window, x1_StepPad(0)->pressed);
        break;
    case TCOMP_STATE_WAIT_FRAMES:
        window->waitFrames--;
        if (window->waitFrames < 0) {
            window->flags &= ~TCOMP_FLAG_WAIT;
            window->state = TCOMP_STATE_IDLE;
        }
        break;
    case TCOMP_STATE_CLEAR_TEXT:
        window->flags &= ~TCOMP_FLAG_WAIT;
        window->state = TCOMP_STATE_IDLE;
        window->currentPage = 0;
        window->lineCharacterOffset = 0;
        window->currentLineIndex = 0;
        for (lineIndex = 0; lineIndex < window->line_count; lineIndex++) {
            window->lineBufferPointers[lineIndex][0] = '\0';
        }
        break;
    case TCOMP_STATE_CLOSING:
        window->waitFrames--;
        if (window->waitFrames < 0) {
            window->closeState = 255;
            x1_TWIN_dispose(component);
        }
        break;
    case TCOMP_STATE_WAIT_CLEAR:
        twinPress(window, x1_StepPad(0)->pressed);
        window->waitFrames++;
        break;
    case TCOMP_STATE_WAIT_SCROLL:
        window->waitFrames++;
        twinPress(window, x1_StepPad(0)->pressed);
        break;
    /* Scroll: on the last line, shift every line up once the timer finishes. */
    case TCOMP_STATE_SCROLL_LINE:
        if (x1_fastTextOn() && (window->kindAndGroup & TCOMP_KIND_MASK) != TCOMP_KIND_TEXT_SCENE &&
            (x1_StepPad(0)->pressed & PAD_CIRCLE)) {
            twinFlushCF(window);
            twinArmWaitState(window);
            twsysSlotFlushed = 1;
            break;
        }
        if (window->currentLineIndex >= window->line_count - 1) {
            window->textVerticalOffset = (int)((float)window->waitFrames * -6.0f);
            window->waitFrames++;
            if (window->waitFrames >= 5) {
                firstLine = window->lineBufferPointers[0];
                for (index = 0; index < window->line_count - 1; index++) {
                    window->lineWidths[index] = window->lineWidths[index + 1];
                    window->lineBufferPointers[index] = window->lineBufferPointers[index + 1];
                }
                firstLine[0] = '\0';
                window->state = TCOMP_STATE_IDLE;
                window->lineBufferPointers[window->currentLineIndex] = firstLine;
                window->flags &= ~TCOMP_FLAG_WAIT;
                window->lineCharacterOffset = 0;
                window->textVerticalOffset = 0;
                if (window->currentPage >= window->line_count - 1) {
                    window->currentPage = 0;
                } else {
                    window->currentPage++;
                }
            }
        } else {
            window->currentLineIndex++;
            window->currentPage++;
            window->flags &= ~TCOMP_FLAG_WAIT;
            window->state = TCOMP_STATE_IDLE;
            window->lineCharacterOffset = 0;
        }
        break;
    case TCOMP_STATE_OPENING:
        window->waitFrames++;
        if (window->waitFrames < 2) {
            window->textVerticalOffset = 0;
        }
        if (window->waitFrames >= TCOMP_OPEN_FRAMES) {
            window->state = TCOMP_STATE_IDLE;
            window->flags |= TCOMP_FLAG_OPEN;
            window->flags &= ~TCOMP_FLAG_WAIT;
        }
        break;
    }
}

/* Text: {effect 3}{effect params}{blend}{color #808080}{char width 4}{spacing 0,0} */
const unsigned char x1_twinLabelStyleControl[26] =
    "\r\003\016\002\002\030\030\030\017\000\000\200\014\200\200\200\025\002\002\004\025\003\003\000\000";

/*
 * Draws a field-conversation text window: positions its mask, frame, clip and
 * label, shows the cursor in the wait states, then prints the text.
 */
void x1_TWIN_draw2(TComponent *window) {
    EwWidget *mask;
    EwWidget *widget;
    EwLabelBody *body;
    int x;
    int y;
    unsigned short *textOffset;

    if (window->state == TCOMP_STATE_OPENING || window->state == TCOMP_STATE_CLOSING) {
        return;
    }
    x = (int)(16.0f + window->x);
    y = (int)(window->y + 16.0f + 32.0f);
    mask = window->widgets[TWIN_WIDGET_MASK];
    widget = window->widgets[TWIN_WIDGET_FRAME];
    mask->drawValue = EW_ORDER_MASK;
    widget->drawValue = EW_ORDER_FRAME;
    mask->x = x;
    mask->y = y;
    mask->width = window->pixelWidth;
    mask->height = window->pixelHeight;
    mask->flags |= EW_FLAG_VISIBLE;
    widget->x = x;
    widget->y = y;
    widget->width = window->pixelWidth;
    widget->height = window->pixelHeight;
    widget->flags |= EW_FLAG_VISIBLE;
    widget = window->widgets[TWIN_WIDGET_CLIP];
    widget->x = x;
    widget->y = y;
    widget->width = window->pixelWidth;
    widget->drawValue = EW_ORDER_TEXT;
    widget->height = window->pixelHeight;
    widget->flags |= EW_FLAG_VISIBLE;
    body = (EwLabelBody *)window->widgets[TWIN_WIDGET_LABEL];
    widget = (EwWidget *)body;
    body->label.colorScale = 0;
    widget->x = x + 12;
    widget->drawValue = EW_ORDER_TEXT;
    /* textVerticalOffset (+0x50) is a halfword that shifts the label vertically. */
    textOffset = &window->textVerticalOffset;
    widget->y = *textOffset + (y + 4);
    body->label.textLines = window->lineBufferPointers;
    body->label.lineCount = window->line_count;
    widget->flags |= EW_FLAG_VISIBLE;

    widget = window->widgets[TWIN_WIDGET_CURSOR];
    if (window->state == TCOMP_STATE_WAIT_CLEAR || window->state == TCOMP_STATE_WAIT_RESULT ||
        window->state == TCOMP_STATE_WAIT_SCROLL) {
        /* Place the cursor after the current line's text, wrapping when it does not fit. */
        /* PORT: the end of the line as it is shown (x1_xglFontButtonsWidthChange). */
        x = (short)window->lineWidths[window->currentLineIndex] +
            x1_xglFontButtonsWidthChange(window->lineBufferPointers[window->currentLineIndex]);
        y = window->currentLineIndex * TWIN_CF_LINE_PITCH;
        if (x + 16 > window->queue.limit) {
            x = 0 - 8;
            y = y + TWIN_CF_LINE_PITCH;
        } else if (x == 0 && window->currentLineIndex != 0) {
            int previousLineWidth = (short)window->lineWidths[window->currentLineIndex - 1];
            if (window->queue.limit >= previousLineWidth + 16) {
                x = previousLineWidth;
                y -= TWIN_CF_LINE_PITCH;
            } else {
                x = -8;
            }
        }
        widget->drawValue = EW_ORDER_TEXT;
        x = (int)((float)x + (window->x + 20.0f + 16.0f));
        y = (int)((float)y + (window->y + 12.0f + 16.0f + 32.0f));
        widget->x = x;
        widget->y = y;
        x1_EW_sprtSetCursorUV((EwSpriteWidget *)widget, 3, window->frameCounter);
        widget->flags |= EW_FLAG_VISIBLE;
    } else {
        widget->flags &= ~EW_FLAG_VISIBLE;
    }
    x = (int)(window->x + 16.0f);
    y = (int)(window->y + 16.0f);
    x1_xglFontPrintDirectOT(EW_ORDER_FRAME, x1_text(X1_TEXT_MAIN_TWIN_FONT_PARAM_CONTROL));
    x1_xglFontPrint(x, y, EW_ORDER_FRAME, window->textOutput);
    x1_xglFontPrintDirectOT(EW_ORDER_FRAME, x1_twinStyleControl);
}

/*
 * Draws a scene message window: positions its mask, clip and label, and shows
 * the cursor in the wait states. Draws nothing while opening or closing.
 */
void x1_TWIN_drawScene2(TComponent *window) {
    EwWidget *mask;
    EwWidget *widget;
    int x;
    int y;
    int panelDrawValue;

    if (window->state != TCOMP_STATE_OPENING && window->state != TCOMP_STATE_CLOSING) {
        widget = window->widgets[TWIN_WIDGET_CLIP];
        mask = window->widgets[TWIN_WIDGET_MASK];
        x = (int)(16.0f + window->x);
        y = (int)(window->y + 16.0f);
        mask->drawValue = EW_ORDER_MASK;
        widget->drawValue = EW_ORDER_TEXT;
        panelDrawValue = widget->drawValue;
        mask->x = x;
        mask->y = y;
        mask->width = window->pixelWidth;
        mask->height = window->pixelHeight;
        mask->flags = mask->flags | EW_FLAG_VISIBLE;
        widget->x = x;
        widget->y = y;
        widget->width = window->pixelWidth;
        widget->height = window->pixelHeight;
        widget->flags = widget->flags | EW_FLAG_VISIBLE;

        widget = window->widgets[TWIN_WIDGET_LABEL];
        {
            EwLabelBody *body = (EwLabelBody *)widget;

            widget->x = x;
            widget->drawValue = panelDrawValue;
            widget->y = window->textVerticalOffset + (y + 4);
            widget->width = window->pixelWidth;
            widget->height = window->pixelHeight;
            body->label.textLines = window->lineBufferPointers;
            body->label.lineCount = window->line_count;
            body->label.lineWidths = window->lineWidths;
            body->label.linePitch = x1_release_is_japanese() ? TWIN_SCENE_LINE_PITCH_JAPAN : TWIN_SCENE_LINE_PITCH;
            body->label.textStyle = x1_twinLabelStyleControl;
            widget->flags |= EW_FLAG_VISIBLE;
        }

        widget = window->widgets[TWIN_WIDGET_CURSOR];
        if (window->state == TCOMP_STATE_WAIT_CLEAR || window->state == TCOMP_STATE_WAIT_RESULT ||
            window->state == TCOMP_STATE_WAIT_SCENE || window->state == TCOMP_STATE_WAIT_SCROLL) {
            float cursorOriginX = 16.0f + (window->x + 4.0f);
            float cursorOriginY = 16.0f + (window->y + 12.0f);
            /* PORT: the end of the centred line as it is shown (x1_xglFontButtonsWidthChange). */
            x = (short)window->pixelWidth / 2 +
                ((short)window->lineWidths[window->currentLineIndex] +
                 x1_xglFontButtonsWidthChange(window->lineBufferPointers[window->currentLineIndex])) /
                    2;
            y = window->currentLineIndex * window->line_pitch;
            y = (int)((float)y + cursorOriginY);
            x = (int)((float)x + cursorOriginX);
            widget->y = y;
            widget->x = x;
            widget->drawValue = EW_ORDER_TEXT;
            x1_EW_sprtSetCursorUV((EwSpriteWidget *)widget, 3, window->frameCounter);
            widget->flags |= EW_FLAG_VISIBLE;
        } else {
            widget->flags = widget->flags & ~EW_FLAG_VISIBLE;
        }
    }
}

/*
 * Initializes a menu component: points its item and query line arrays at its
 * own storage, sets the default geometry and state, and builds its widget tree.
 */
void x1_TMENU_init(TComponent *component) {
    TMenu *menu;
    const char **x1_cursor;
    unsigned char **sourceWords;
    char **destinationWords;
    int count;
    unsigned char capacity;
    MsgBuffer *messageBuffer;
    EwContainerWidget *root;
    EwMaskWidget *mask;
    EwLabelWidget *label;
    EwWidget *widget;
    char **textLines;
    const char **itemTexts;

    menu = (TMenu *)component;
    capacity = TMENU_ITEM_CAPACITY;
    menu->itemTexts = menu->itemStorage;
    menu->closePolicy = 1;
    messageBuffer = x1_MBUF_create(0x80, TMENU_QUERY_LINES);
    menu->queryQueue.buffer = messageBuffer->x1_cursor;
    menu->queryQueue.size = 256;
    x1_cursor = menu->itemTexts;
    menu->msgBuffer[0] = messageBuffer;
    menu->itemCapacity = capacity;
    menu->queryQueue.head = 0;
    menu->queryQueue.tail = 0;
    menu->queryQueue.count = 0;
    menu->queryQueue.width = 0;
    menu->msgBuffer[1] = 0;
    count = TMENU_ITEM_CAPACITY - 1;
    do {
        x1_cursor[count] = 0;
        count -= 1;
    } while (count >= 0);
    /* Query lines use queryLineStorage, filled from the message buffer's entries below. */
    menu->queryLines = menu->queryLineStorage;
    menu->currentQueryLine = 0;
    count = 0;
    menu->queryCharacterOffset = 0;
    menu->queryLineCount = 0;
    menu->activeQueryId = 0;
    sourceWords = menu->msgBuffer[0]->entry_table;
    destinationWords = menu->queryLines;
    do {
        destinationWords[count] = (char *)sourceWords[count];
        count += 1;
    } while (count < TMENU_QUERY_LINES);
    /* The text workspace starts right behind the query line pointers. */
    menu->nextQueryId = menu->queryText;
    count = TMENU_ITEM_CAPACITY - 1;
    menu->flags = TCOMP_FLAG_ACTIVE | TCOMP_FLAG_RUN | TCOMP_FLAG_OPEN;
    menu->state = TCOMP_STATE_OPENING;
    menu->x = 120.0f;
    menu->y = 100.0f;
    menu->height = 0x20;
    menu->visibleLineCount = 4;
    menu->itemCount = 0;
    menu->firstVisibleItem = 0;
    menu->selectionResult = 0;
    menu->selectedItem = 0;
    menu->width = 0;
    for (count = TMENU_WIDGET_COUNT - 1; count >= 0; count--) {
        menu->widgets[count] = 0;
    }
    count = TMENU_WIDGET_COUNT;
    /* Build the widget tree, starting with the root container. */
    root = (EwContainerWidget *)x1_EW_create(-1, EW_TYPE_CONTAINER);
    root->x1_container.children = menu->widgets;
    root->x1_container.childCapacity = TMENU_WIDGET_COUNT;
    root->flags |= EW_FLAG_VISIBLE;
    menu->rootWidget = root;

    widget = x1_EW_create(-1, EW_TYPE_CLIP_TEXT_PASS);
    widget->width = 16;
    widget->height = 16;
    x1_EW_addComponent(root, TMENU_WIDGET_CLIP, widget);

    widget = x1_EW_create(-1, EW_TYPE_MASK_TEXT_PASS);
    widget->width = 16;
    widget->height = 16;
    x1_EW_addComponent(root, TMENU_WIDGET_MASK, widget);
    mask = (EwMaskWidget *)menu->widgets[TMENU_WIDGET_MASK];
    mask->mask.fix = EW_MASK_FIX_FULL;
    mask->mask.blend |= EW_MASK_GRADIENT_HORIZONTAL;

    widget = x1_EW_create(-1, EW_TYPE_LABEL);
    label = (EwLabelWidget *)widget;
    itemTexts = menu->itemTexts;
    label->colorScale = 0;
    ((EwLabelBody *)label)->label.lineCount = -1;
    ((EwLabelSlot *)&label->textLines)->readOnlyTextLines = itemTexts;
    x1_EW_addComponent(root, TMENU_WIDGET_ITEMS, widget);

    widget = x1_EW_create(-1, EW_TYPE_LABEL);
    label = (EwLabelWidget *)widget;
    textLines = menu->queryLines;
    label->colorScale = 0;
    ((EwLabelBody *)label)->label.lineCount = -1;
    label->textLines = textLines;
    x1_EW_addComponent(root, TMENU_WIDGET_QUERY, widget);

    widget = x1_EW_create(-1, EW_TYPE_CLIP_TEXT_PASS);
    widget->width = EW_SCREEN_WIDTH;
    widget->height = EW_SCREEN_HEIGHT;
    widget->x = 0;
    widget->y = 0;
    widget->drawValue = 0;
    x1_EW_addComponent(root, TMENU_WIDGET_SCREEN_CLIP, widget);
    widget->flags |= EW_FLAG_VISIBLE;

    widget = x1_EW_create(-1, EW_TYPE_FRAME);
    x1_EW_addComponent(root, TMENU_WIDGET_FRAME, widget);

    widget = x1_EW_create(-1, EW_TYPE_SPRITE);
    widget->width = 16;
    widget->height = 16;
    x1_EW_addComponent(root, TMENU_WIDGET_ARROW_UP, widget);

    widget = x1_EW_create(-1, EW_TYPE_SPRITE);
    widget->width = 16;
    widget->height = 16;
    x1_EW_addComponent(root, TMENU_WIDGET_ARROW_DOWN, widget);

    widget = x1_EW_create(-1, EW_TYPE_SPRITE);
    widget->width = 16;
    widget->height = 16;
    x1_EW_addComponent(root, TMENU_WIDGET_CURSOR, widget);
    menu->flags = TCOMP_FLAG_FOLLOW_OWNER | TCOMP_FLAG_ACTIVE | TCOMP_FLAG_RUN | TCOMP_FLAG_OPEN;
    menu->state = TCOMP_STATE_OPENING;
}

/* Creates a menu in slotIndex (the first free slot when negative) at its default position. */
TComponent *x1_TMENU_create(int slotIndex) {
    TComponent *component;

    component = x1_TWSYS_createComponent(slotIndex, TCOMP_KIND_MENU);
    if (component == 0) {
        return 0;
    }

    x1_TMENU_init(component);
    component->x = 48.0f;
    component->y = 64.0f;
    return component;
}

void x1_TMENU_dispose(TMenu *menu) {
    menu->flags &= ~(TCOMP_FLAG_ACTIVE | TCOMP_FLAG_OPEN);
    x1_EW_dispose(menu->rootWidget);
    if (menu->msgBuffer[0] != 0) {
        x1_MBUF_dispose(menu->msgBuffer[0]);
    }
    if (menu->msgBuffer[1] != 0) {
        x1_MBUF_dispose(menu->msgBuffer[1]);
    }
}

void x1_TMENU_addQuery(TMenu *menu, const char *text) {
    unsigned char message[0x400];

    x1_MSG_convert(message, 0x400, text, -1);
    x1_MSG_queuePush(&menu->queryQueue, message, 0x400, -1);
    if (menu->activeQueryId == 0) {
        menu->activeQueryId = menu->nextQueryId;
    }
}

/*
 * Stores text as item itemIndex (the first empty slot when negative), then
 * grows the menu's height and width to fit the item.
 */
void x1_TMENU_setItem(TMenu *menu, int itemIndex, const char *text) {
    char output[0x400];
    char *outputCursor;
    const char *inputCursor;
    int candidateIndex;
    int lineWidth;
    unsigned char itemCapacity;

    text = x1_debug_text(text);
    itemCapacity = menu->itemCapacity;
    if (itemIndex < 0) {
        for (candidateIndex = 0; candidateIndex < itemCapacity; candidateIndex++) {
            if (menu->itemTexts[candidateIndex] == 0) {
                itemIndex = candidateIndex;
                break;
            }
        }
        if (itemIndex < 0)
            return;
        menu->itemCount++;
    }

    menu->itemTexts[itemIndex] = text;
    outputCursor = output;
    inputCursor = text;
    lineWidth = x1_MSG_copyln(&outputCursor, &inputCursor, 0);
    menu->height = menu->visibleLineCount * TMENU_LINE_HEIGHT + 4;
    if (menu->width < lineWidth + 56) {
        menu->width = lineWidth + 56;
    }
}

/*
 * Converts text and adds each of its lines as a menu item, stored in the
 * menu's inline text area. Then recounts the items and resizes the menu.
 */
void x1_TMENU_addItem(TMenu *menu, const char *text) {
    unsigned char output[0x400];
    char *outputCursor;
    const char *inputCursor;
    char *lineStart;
    unsigned int itemCount;
    int maximumWidth;
    int lineWidth;
    int itemHeight;
    int slot;
    int moreLines;

    x1_MSG_convert(output, 0x400, x1_debug_text(text), -1);
    lineStart = menu->nextQueryId;
    itemCount = menu->itemCount;
    maximumWidth = menu->width;
    outputCursor = lineStart;
    inputCursor = (const char *)output;
    do {
        menu->itemTexts[itemCount++] = lineStart;
        lineWidth = x1_MSG_copyln(&outputCursor, &inputCursor, 0);
        moreLines = inputCursor != 0;
        lineStart = outputCursor + 1;
        if (lineWidth + 56 > maximumWidth) {
            maximumWidth = lineWidth + 56;
        }
        outputCursor = lineStart;
        menu->nextQueryId = outputCursor;
    } while (moreLines);

    itemCount = 0;
    for (slot = 0; slot < menu->itemCapacity; slot++) {
        if (menu->itemTexts[slot] != 0) {
            itemCount++;
        }
    }
    menu->itemCount = itemCount;
    if (menu->activeQueryId != 0) {
        itemHeight = menu->visibleLineCount * TMENU_LINE_HEIGHT;
        menu->height = menu->queryLineCount * TMENU_LINE_HEIGHT + itemHeight + 16;
    } else {
        itemHeight = menu->visibleLineCount * TMENU_LINE_HEIGHT + 4;
        menu->height = itemHeight + menu->queryLineCount * TMENU_LINE_HEIGHT;
    }
    if (menu->width < maximumWidth) {
        menu->width = maximumWidth;
    }
}

/*
 * The buttons of a menu in its input state, in the update or on a frame between two updates.
 * Cross cancels and circle decides: returns the button taken, 0 for neither.
 */
static unsigned int tmenuDecide(TMenu *menu, const XglPadRecord *pad) {
    if (pad->direction_pressed & PAD_CROSS) {
        x1_xglSoundEffectNormalID(SE_CANCEL, 0);
        menu->flags &= ~TCOMP_FLAG_WAIT;
        menu->state = TCOMP_STATE_DONE;
        menu->selectionResult = -1;
        return PAD_CROSS;
    }
    if (pad->direction_pressed & PAD_CIRCLE) {
        x1_xglSoundEffectNormalID(SE_DECIDE, 0);
        menu->flags &= ~TCOMP_FLAG_WAIT;
        menu->state = TCOMP_STATE_DONE;
        return PAD_CIRCLE;
    }
    return 0;
}

/* Up and down move the selection and keep it in the visible lines. Returns the directions
 * taken. */
static unsigned int tmenuMove(TMenu *menu, const XglPadRecord *pad, int oldSelection) {
    unsigned int taken = 0;

    if ((pad->direction_repeated & PAD_UP) && oldSelection > 0 && menu->selectionResult == 0) {
        x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        menu->selectedItem--;
        menu->waitFrames = 0;
        taken |= PAD_UP;
    }
    if ((pad->direction_repeated & PAD_DOWN) && menu->selectedItem < menu->itemCount - 1) {
        x1_xglSoundEffectNormalID(SE_CURSOR, 0);
        menu->selectedItem++;
        menu->waitFrames = 0;
        taken |= PAD_DOWN;
    }
    if (menu->selectedItem != oldSelection) {
        if (menu->selectedItem < 0) {
            menu->selectedItem = 0;
        }
        if (menu->selectedItem >= menu->firstVisibleItem + menu->visibleLineCount) {
            menu->firstVisibleItem = menu->firstVisibleItem + 1;
        }
        if (menu->selectedItem >= menu->itemCount) {
            menu->selectedItem = menu->itemCount - 1;
        }
        if (menu->firstVisibleItem > menu->selectedItem) {
            menu->firstVisibleItem = menu->firstVisibleItem - 1;
        }
        if (menu->firstVisibleItem < 0) {
            menu->firstVisibleItem = 0;
        }
        if (menu->firstVisibleItem >= menu->itemCount - menu->visibleLineCount) {
            menu->firstVisibleItem = menu->itemCount - menu->visibleLineCount;
        }
    }
    return taken;
}

/* PORT: finishes revealing a menu's query text on Confirm press, stopping at any timed wait. */
static void tmenuFlushReveal(TMenu *menu) {
    int step;
    int code;
    EwMaskWidget *mask;
    EwLabelWidget *queryLabel;
    EwLabelWidget *itemLabel;
    EwWidget *widget;

    for (step = 0; step < 1024; step++) {
        if (menu->queryQueue.tail <= 0 || menu->queryQueue.head >= menu->queryQueue.tail) {
            break;
        }
        if (menu->currentQueryLine >= TMENU_QUERY_LINES) {
            break;
        }
        menu->queryCharacterOffset += x1_MSG_queuePop(
            &menu->queryQueue, (unsigned char *)menu->queryLines[menu->currentQueryLine] + menu->queryCharacterOffset,
            1);
        code = menu->queryQueue.last;
        if (code >= MSG_CTRL_WAITKEY) {
            if (code == MSG_CTRL_WAIT) {
                menu->state = TCOMP_STATE_WAIT_FRAMES;
                menu->waitFrames = menu->queryQueue.label.value;
                return;
            }
        } else if (menu->queryQueue.width >= menu->width || code == '\n') {
            menu->queryCharacterOffset = 0;
            menu->currentQueryLine++;
            x1_MSG_queueReset(&menu->queryQueue, 10);
        }
    }
    x1_MSG_queueReset(&menu->queryQueue, 0);
    queryLabel = (EwLabelWidget *)menu->widgets[TMENU_WIDGET_ITEMS];
    itemLabel = (EwLabelWidget *)menu->widgets[TMENU_WIDGET_QUERY];
    queryLabel->colorScale = EW_COLOR_SCALE_NEUTRAL;
    itemLabel->colorScale = EW_COLOR_SCALE_NEUTRAL;
    mask = (EwMaskWidget *)menu->widgets[TMENU_WIDGET_MASK];
    mask->mask.fix = EW_MASK_FIX_NONE;
    widget = (EwWidget *)mask;
    widget->drawValue = EW_ORDER_MASK;
    widget->x = (int)(menu->x + 16.0f);
    widget->y = (int)(menu->y + 16.0f);
    widget->width = menu->width;
    widget->height = menu->height;
    menu->flags &= ~TCOMP_FLAG_WAIT;
    menu->state = TCOMP_STATE_INPUT;
}

/*
 * Advances a menu by one frame: runs its opening, reveal, wait and closing
 * states, and moves the item selection from pad input while it is in input.
 */
void x1_TMENU_updateDefault(TComponent *component) {
    TMenu *menu = (TMenu *)component;
    unsigned int flags;
    MsgQueueInfo info;
    EwMaskWidget *mask;
    EwWidget *widget;
    int oldSelection;
    int alpha;
    int secondaryAlpha;
    int code;

    flags = menu->flags;
    if (!(flags & TCOMP_FLAG_ACTIVE)) {
        return;
    }
    if (menu->itemCount < menu->visibleLineCount) {
        menu->visibleLineCount = menu->itemCount;
    }
    menu->frameCounter++;
    /* Not waiting: enter the wait that the current state needs. */
    if (!(flags & TCOMP_FLAG_WAIT)) {
        switch (menu->state) {
        case TCOMP_STATE_REVEAL: {
            EwMaskWidget *initialMask;
            menu->flags = flags | TCOMP_FLAG_WAIT;
            initialMask = (EwMaskWidget *)menu->widgets[TMENU_WIDGET_MASK];
            menu->waitFrames = 0;
            initialMask->mask.fix = EW_MASK_FIX_FULL;
            initialMask->mask.blend |= EW_MASK_GRADIENT_HORIZONTAL;
            break;
        }
        case TCOMP_STATE_OPENING:
            menu->flags = flags | TCOMP_FLAG_WAIT;
            menu->waitFrames = 0;
            menu->height = menu->visibleLineCount * TMENU_LINE_HEIGHT + 4;
            x1_MSG_queueGetInfo(&menu->queryQueue, &info, 0);
            if (info.lines > 0) {
                menu->height += info.lines * TMENU_LINE_HEIGHT + 12;
            }
            if (menu->width < info.width + 36) {
                menu->width = info.width + 36;
            }
            menu->queryLineCount = (unsigned char)info.lines;
            break;
        case TCOMP_STATE_INPUT:
        case TCOMP_STATE_DONE:
            menu->flags = flags | TCOMP_FLAG_WAIT;
            menu->waitFrames = 0;
            /* The initial input states continue through the wait-state setup. */
        case TCOMP_STATE_WAIT_FRAMES: menu->flags |= TCOMP_FLAG_WAIT; break;
        case TCOMP_STATE_CLOSING:
            menu->waitFrames = TCOMP_CLOSE_FRAMES;
            menu->flags = flags | TCOMP_FLAG_WAIT;
            menu->rootWidget->flags &= ~EW_FLAG_VISIBLE;
            break;
        }
        return;
    }
    if (!(flags & TCOMP_FLAG_RUN)) {
        return;
    }
    /* Waiting and running: handle the input or timer of the current state. */
    switch (menu->state) {
    case TCOMP_STATE_DONE:
        menu->flags = flags & ~TCOMP_FLAG_WAIT;
        if (menu->closePolicy & 1) {
            menu->state = TCOMP_STATE_CLOSING;
        } else {
            menu->state = TCOMP_STATE_IDLE;
        }
        break;
    /* Input: cross cancels, circle decides, and up/down move the selection. */
    case TCOMP_STATE_INPUT:
        oldSelection = menu->selectedItem;
        if (tmenuDecide(menu, x1_StepPad(0)) != 0) {
            break;
        }
        menu->waitFrames = (menu->waitFrames + 1) & 0xFF;
        tmenuMove(menu, x1_StepPad(0), oldSelection);
        break;
    case TCOMP_STATE_WAIT_FRAMES:
        menu->waitFrames--;
        if (menu->waitFrames < 0) {
            menu->flags = flags & ~TCOMP_FLAG_WAIT;
            menu->state = TCOMP_STATE_REVEAL;
        }
        break;
    case TCOMP_STATE_CLOSING:
        menu->waitFrames--;
        if (menu->waitFrames < 0) {
            x1_TMENU_dispose(menu);
        }
        break;
    case TCOMP_STATE_OPENING:
        menu->waitFrames++;
        x1_TW_setPos(component);
        if (menu->waitFrames >= TCOMP_OPEN_FRAMES) {
            menu->flags |= TCOMP_FLAG_OPEN;
            /* With or without a query, the menu goes on to the reveal state. */
            if (menu->activeQueryId != 0) {
                menu->state = TCOMP_STATE_REVEAL;
                menu->flags &= ~TCOMP_FLAG_WAIT;
            } else {
                menu->state = TCOMP_STATE_REVEAL;
                menu->flags &= ~TCOMP_FLAG_WAIT;
            }
        }
        if (menu->flags & TCOMP_FLAG_PRESELECT) {
            menu->flags &= ~TCOMP_FLAG_PRESELECT;
            menu->selectedItem = menu->requestedSelection;
        }
        break;
    /* Reveal: fade the mask in and print the query one character at a time. */
    case TCOMP_STATE_REVEAL:
        if (x1_fastTextOn() && menu->queryQueue.tail > 0 && (x1_StepPad(0)->pressed & PAD_CIRCLE)) {
            tmenuFlushReveal(menu);
            twsysSlotFlushed = 1;
            break;
        }
        if (menu->waitFrames < 8) {
            alpha = (int)(128.0f - ((float)menu->waitFrames * 0.125f) * 128.0f);
        } else {
            alpha = 1;
        }
        if (menu->waitFrames < 4) {
            secondaryAlpha = (int)(128.0f - ((float)menu->waitFrames * 0.25f) * 128.0f);
        } else {
            secondaryAlpha = 1;
        }
        menu->waitFrames++;
        mask = (EwMaskWidget *)menu->widgets[TMENU_WIDGET_MASK];
        mask->mask.fix = ((unsigned int)secondaryAlpha << 16) | ((unsigned int)alpha << 8);
        if (menu->waitFrames >= 8) {
            EwLabelWidget *queryLabel = (EwLabelWidget *)menu->widgets[TMENU_WIDGET_ITEMS];
            EwLabelWidget *itemLabel = (EwLabelWidget *)menu->widgets[TMENU_WIDGET_QUERY];
            queryLabel->colorScale = EW_COLOR_SCALE_NEUTRAL;
            itemLabel->colorScale = EW_COLOR_SCALE_NEUTRAL;
        }
        widget = (EwWidget *)mask;
        widget->drawValue = EW_ORDER_MASK;
        widget->x = (int)(menu->x + 16.0f);
        widget->y = (int)(menu->y + 16.0f);
        widget->width = menu->width;
        widget->height = menu->height;
        if (menu->queryQueue.tail > 0) {
            menu->queryCharacterOffset += x1_MSG_queuePop(
                &menu->queryQueue,
                (unsigned char *)menu->queryLines[menu->currentQueryLine] + menu->queryCharacterOffset, 1);
            code = menu->queryQueue.last;
            if (code >= MSG_CTRL_WAITKEY) {
                switch (code) {
                case MSG_CTRL_WAIT:
                    menu->state = TCOMP_STATE_WAIT_FRAMES;
                    menu->waitFrames = menu->queryQueue.label.value;
                    break;
                case MSG_CTRL_WAITKEY:
                case MSG_CTRL_CLEAR:
                case 130:
                case MSG_CTRL_CLOSE:
                case MSG_CTRL_CAPTION:
                default: break;
                }
            } else if (menu->queryQueue.width >= menu->width || code == '\n') {
                menu->queryCharacterOffset = 0;
                menu->currentQueryLine++;
                x1_MSG_queueReset(&menu->queryQueue, 10);
            }
        }
        if (menu->queryQueue.head >= menu->queryQueue.tail && menu->waitFrames >= 9) {
            x1_MSG_queueReset(&menu->queryQueue, 0);
            menu->flags &= ~TCOMP_FLAG_WAIT;
            menu->state = TCOMP_STATE_INPUT;
            mask = (EwMaskWidget *)menu->widgets[TMENU_WIDGET_MASK];
            mask->mask.fix = EW_MASK_FIX_NONE;
        }
        break;
    default: menu->waitFrames++; break;
    }
}

/*
 * Draws a menu: its mask, frame, clip, query and item labels, scroll arrows and
 * selection cursor. Draws nothing while opening or closing.
 */
void x1_TMENU_drawDefault(TComponent *component) {
    TMenu *menu = (TMenu *)component;
    EwWidget *widget;
    EwLabelBody *body;
    int x;
    int y;
    int queryHeight;

    if (!(menu->flags & TCOMP_FLAG_ACTIVE)) {
        return;
    }
    if (menu->state == TCOMP_STATE_OPENING || menu->state == TCOMP_STATE_CLOSING) {
        return;
    }
    x = (int)menu->x + 16;
    y = (int)menu->y + 16;
    widget = menu->widgets[TMENU_WIDGET_MASK];
    widget->x = (int)(menu->x + 16.0f);
    widget->drawValue = EW_ORDER_MASK;
    widget->y = (int)(menu->y + 16.0f);
    widget->width = menu->width;
    widget->height = menu->height;
    widget->flags |= EW_FLAG_VISIBLE;
    widget = menu->widgets[TMENU_WIDGET_FRAME];
    widget->drawValue = EW_ORDER_FRAME;
    widget->x = x;
    widget->y = y;
    widget->width = menu->width;
    widget->height = menu->height;
    widget->flags |= EW_FLAG_VISIBLE;
    if (menu->queryLineCount != 0) {
        queryHeight = menu->queryLineCount * TMENU_LINE_HEIGHT + 12;
    } else {
        queryHeight = 0x0;
    }
    widget = menu->widgets[TMENU_WIDGET_CLIP];
    widget->drawValue = EW_ORDER_MASK;
    widget->x = x;
    widget->y = y;
    widget->width = menu->width;
    widget->height = menu->height;
    widget->flags |= EW_FLAG_VISIBLE;
    widget = menu->widgets[TMENU_WIDGET_QUERY];
    body = (EwLabelBody *)widget;
    body->label.textLines = menu->queryLines;
    widget->drawValue = EW_ORDER_TEXT;
    widget->x = x;
    widget->y = y;
    body->label.lineCount = menu->queryLineCount;
    body->label.firstLine = 0x0;
    widget->flags |= EW_FLAG_VISIBLE;
    widget = menu->widgets[TMENU_WIDGET_ITEMS];
    body = (EwLabelBody *)widget;
    widget->x = x + 20;
    widget->drawValue = EW_ORDER_TEXT;
    widget->y = y + queryHeight;
    body->label.firstLine = menu->firstVisibleItem;
    ((EwLabelSlot *)&body->label.textLines)->readOnlyTextLines = menu->itemTexts;
    body->label.lineCount = menu->visibleLineCount + 1;
    widget->flags |= EW_FLAG_VISIBLE;

    /* Scroll arrows show only when items lie outside the visible window. */
    widget = menu->widgets[TMENU_WIDGET_ARROW_UP];
    widget->x = x + menu->width - 16;
    widget->y = y;
    widget->drawValue = EW_ORDER_TEXT;
    x1_EW_sprtSetCursorUV((EwSpriteWidget *)widget, 1, menu->frameCounter);
    if (menu->firstVisibleItem > 0) {
        widget->flags = widget->flags | EW_FLAG_VISIBLE;
    } else {
        widget->flags = widget->flags & ~EW_FLAG_VISIBLE;
    }
    widget = menu->widgets[TMENU_WIDGET_ARROW_DOWN];
    widget->drawValue = EW_ORDER_TEXT;
    widget->x = menu->width + x - 16;
    widget->y = menu->height + y - 16;
    x1_EW_sprtSetCursorUV((EwSpriteWidget *)widget, 2, menu->frameCounter);
    if (menu->firstVisibleItem + menu->visibleLineCount < menu->itemCount) {
        widget->flags |= EW_FLAG_VISIBLE;
    } else {
        widget->flags &= ~EW_FLAG_VISIBLE;
    }
    y = 0xC;
    if (menu->selectedItem >= 0) {
        y = (menu->selectedItem - menu->firstVisibleItem) * TMENU_LINE_HEIGHT + 12;
    }
    if (menu->queryLineCount != 0) {
        queryHeight = TMENU_LINE_HEIGHT * menu->queryLineCount + 12;
    } else {
        queryHeight = 0;
    }
    /* Place the cursor on the selected item's line, below the query lines. */
    widget = menu->widgets[TMENU_WIDGET_CURSOR];
    widget->drawValue = EW_ORDER_TEXT;
    x = (int)(menu->x + 20.0f + 0.0f + 0.0f);
    y = (int)((float)y + (menu->y + 16.0f - 6.0f + (float)queryHeight));
    widget->x = x;
    widget->y = y;
    x1_EW_sprtSetCursorUV((EwSpriteWidget *)widget, 0, menu->frameCounter);
    widget->flags |= EW_FLAG_VISIBLE;
}

/* For the achievements (port/x1_achievements.c): how far the first window has read into its text.
 * Does not make the table where there is none yet. */
const void *x1_achWindowTextTail(void) {
    const TComponentSlot *table = tcomponent && x1_script_ptr_ok(tcomponent, sizeof(TComponentSlot))
                                      ? tcomponent
                                      : tcomponentOutsideRange;
    return &table[0].component.queue.tail;
}
