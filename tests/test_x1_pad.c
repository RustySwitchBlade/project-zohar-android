/* The game's pad module on the logical pads: button words, edges, repeats and sticks in the
 * game's record follow a scripted input sequence. */
#include "shared.h"
#include "main/xgl_pad.h"
#include "main/xgl_thread.h"
#include "zohar/zi.h"
#include "zohar/zstep.h"

#undef printf

void x1_xglPadInitial(void);
extern XglPadRecord x1_PadData[2];

static int failures;
#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);                             \
        }                                                                                                              \
    } while (0)

static void event(int type, int a, int b, int c) {
    ZpEvent e;
    memset(&e, 0, sizeof(e));
    e.type = type;
    e.a = a;
    e.b = b;
    e.c = c;
    zi_handle_event(&e);
}

static void frame(void) {
    zi_frame_advance();
    x1_xglPadRead();
}

static int render_frame(void) {
    int tick;

    zi_frame_advance();
    x1_xglStepRound();
    tick = x1_xglStepRoundTick();
    if (tick)
        x1_xglPadRead();
    x1_xglPadFrameRead();
    return tick;
}

/* Button bits of the game's record. */
enum { GAME_CROSS = 0x0040, GAME_UP = 0x1000, GAME_RIGHT = 0x2000, GAME_START = 0x0800, GAME_L2 = 0x0001 };

int main(void) {
    zi_init();
    x1_xglPadInitial();
    XglPadRecord *pad = &x1_PadData[0];

    /* A few reads take the controller through its setup to the ready state. */
    for (int i = 0; i < 8; i++)
        frame();
    CHECK(pad->setup_state == 0xff);
    CHECK(pad->buttons == 0 && pad->pressed == 0);
    CHECK(pad->actuator_count == 2);

    /* Press cross: down and pressed in the first frame, only down afterwards. */
    event(ZP_EVENT_KEY_DOWN, 29, 0, 0);
    frame();
    CHECK(pad->buttons == GAME_CROSS);
    CHECK(pad->pressed == GAME_CROSS);
    CHECK(pad->released == 0);
    frame();
    CHECK(pad->buttons == GAME_CROSS && pad->pressed == 0);
    /* Release: one frame of the released bit. */
    event(ZP_EVENT_KEY_UP, 29, 0, 0);
    frame();
    CHECK(pad->buttons == 0 && pad->released == GAME_CROSS);
    frame();
    CHECK(pad->released == 0);

    /* Hold up: the repeat bit comes back at intervals after a delay. */
    event(ZP_EVENT_KEY_DOWN, 82, 0, 0);
    int repeats = 0, first_repeat = -1;
    for (int i = 0; i < 60; i++) {
        frame();
        CHECK(pad->buttons == GAME_UP);
        if (pad->repeated & GAME_UP) {
            repeats++;
            if (repeats == 2 && first_repeat < 0)
                first_repeat = i;
        }
    }
    CHECK(repeats >= 3);     /* the press itself and at least two repeats within two seconds */
    CHECK(first_repeat > 3); /* the first repeat waits for the delay */
    event(ZP_EVENT_KEY_UP, 82, 0, 0);
    frame();

    /* The left stick pushed right on a gamepad. */
    event(ZP_EVENT_GAMEPAD_ADDED, 9, 0, 0);
    event(ZP_EVENT_GAMEPAD_AXIS, 9, 0, 32767);
    event(ZP_EVENT_GAMEPAD_BUTTON, 9, 6, 1);     /* start */
    event(ZP_EVENT_GAMEPAD_AXIS, 9, 4, 32767);   /* left trigger: L2 */
    frame();
    CHECK(pad->buttons == (GAME_START | GAME_L2));
    CHECK(pad->position[2] == 127);  /* left stick x, centred on zero */
    CHECK(pad->axis[2] == 127);
    CHECK(pad->position[0] == 0 && pad->position[1] == 0);

    /* Port 2 without a device stays in the probe state with no buttons. */
    CHECK(x1_PadData[1].setup_state == 0 && x1_PadData[1].buttons == 0);

    /* The game's motor bytes reach the device layer without trouble. */
    pad->actuator[0] = 1;
    pad->actuator[1] = 200;
    frame();
    CHECK(pad->actuator[0] == 0 && pad->actuator[1] == 0);

    /* Release the gamepad inputs before testing high-FPS frame-pad consumption. */
    event(ZP_EVENT_GAMEPAD_AXIS, 9, 0, 0);
    event(ZP_EVENT_GAMEPAD_BUTTON, 9, 6, 0);
    event(ZP_EVENT_GAMEPAD_AXIS, 9, 4, 0);
    zstep_set_rates(30000, 120000);
    x1_xglSleepFrame();
    /* Advance until both x1_PadData and x1_PadFrame are ready and aligned on a logic tick. */
    for (int i = 0; i < 16; i++)
        render_frame();
    while (!render_frame())
        ;
    CHECK(x1_PadFrame[0].setup_state == 0xff);
    CHECK(pad->buttons == 0 && pad->directions == 0);

    /* 1. Consumed on a between-tick frame and still held at the next logic tick: must not
     *    re-trigger as a rising edge on x1_PadData. */
    event(ZP_EVENT_KEY_DOWN, 29, 0, 0);
    CHECK(render_frame() == 0);
    CHECK(x1_PadFrame[0].pressed == GAME_CROSS);
    CHECK(x1_PadFrame[0].direction_pressed == GAME_CROSS);
    x1_xglPadFrameTaken(0, GAME_CROSS, GAME_CROSS);
    while (!render_frame())
        ;
    CHECK(pad->buttons == GAME_CROSS);
    CHECK(pad->directions == GAME_CROSS);
    CHECK(pad->pressed == 0 && pad->repeated == 0);
    CHECK(pad->direction_pressed == 0 && pad->direction_repeated == 0);
    event(ZP_EVENT_KEY_UP, 29, 0, 0);
    while (!render_frame())
        ;
    CHECK(pad->buttons == 0 && pad->directions == 0);

    /* 2. Consumed on a between-tick frame, released before the logic tick, then pressed again
     *    right on the logic tick: the fresh press must still register. */
    event(ZP_EVENT_KEY_DOWN, 29, 0, 0);
    CHECK(render_frame() == 0);
    x1_xglPadFrameTaken(0, GAME_CROSS, GAME_CROSS);
    event(ZP_EVENT_KEY_UP, 29, 0, 0);
    CHECK(render_frame() == 0);
    CHECK(render_frame() == 0);
    event(ZP_EVENT_KEY_DOWN, 29, 0, 0);
    CHECK(render_frame() == 1);
    CHECK(pad->pressed == GAME_CROSS && pad->repeated == GAME_CROSS);
    CHECK(pad->direction_pressed == GAME_CROSS && pad->direction_repeated == GAME_CROSS);
    event(ZP_EVENT_KEY_UP, 29, 0, 0);
    while (!render_frame())
        ;

    /* 3. Consuming one button leaves another button held into the logic tick untouched. */
    event(ZP_EVENT_KEY_DOWN, 29, 0, 0);
    event(ZP_EVENT_KEY_DOWN, 82, 0, 0);
    CHECK(render_frame() == 0);
    x1_xglPadFrameTaken(0, GAME_CROSS, GAME_CROSS);
    while (!render_frame())
        ;
    CHECK(pad->buttons == (GAME_CROSS | GAME_UP));
    CHECK(pad->pressed == GAME_UP && pad->repeated == GAME_UP);
    CHECK(pad->direction_pressed == GAME_UP && pad->direction_repeated == GAME_UP);
    event(ZP_EVENT_KEY_UP, 29, 0, 0);
    event(ZP_EVENT_KEY_UP, 82, 0, 0);
    while (!render_frame())
        ;

    /* 4. Analog stick direction consumed on a between-tick frame and held into the logic tick. */
    event(ZP_EVENT_GAMEPAD_AXIS, 9, 0, 32767);
    CHECK(render_frame() == 0);
    CHECK(x1_PadFrame[0].buttons == 0);
    CHECK(x1_PadFrame[0].direction_pressed == GAME_RIGHT);
    x1_xglPadFrameTaken(0, 0, GAME_RIGHT);
    while (!render_frame())
        ;
    CHECK(pad->directions == GAME_RIGHT);
    CHECK(pad->direction_pressed == 0 && pad->direction_repeated == 0);
    event(ZP_EVENT_GAMEPAD_AXIS, 9, 0, 0);
    zstep_set_rates(30000, 30000);

    printf("pad module: %d failures\n", failures);
    return failures ? 1 : 0;
}
