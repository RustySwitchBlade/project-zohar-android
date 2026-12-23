#include "common.h"
#include "main/field_step.h"
#include "main/act_1.h"
#include "main/act_2.h"
#include "main/exm_2.h"
#include "main/game.h"
#include "main/game_loop_state.h"
#include "main/xgl_thread.h"

extern Actor x1_actor[ACTOR_COUNT];
extern MapUnitRecord x1_MapUnit[MAP_UNIT_COUNT];

/*
 * Movement on the pieces of a frame.
 *
 * A rendered frame shorter than a logic frame is advanced in pieces (zstep.h). The movers of the
 * field (the player, the sequence handlers, the non-player characters, the enemies and the map
 * units) keep their original arithmetic and run on the piece that starts a logic frame: they
 * compute the whole step of the logic frame, with its collisions, decisions and random rolls, as
 * the original does. The transform the step leads to is the logical one: the rest of the logic
 * frame's tick code reads it, so every test sees what the original saw.
 *
 * What the picture shows advances along that step by the length of each piece. The motion update
 * of the actor's hook builds the pose at the fraction reached by the piece that starts the logic
 * frame. When the tick code of that piece ends, the transform is set to the same fraction. Every
 * further piece of the logic frame advances it by the piece's length. The next logic frame
 * starts from the exact logical transform. A component that something else wrote after the
 * motion update (a script placing the actor, a reset) is left as written: the step does not
 * cover it. A component written that way on two logic frames in a row is a move (a script that
 * carries the actor on an elevator writes its height on every logic frame) and is shown along
 * the step like the others, and so is the position of an actor that rides a moving map unit from
 * the first such logic frame. The motion update posed the actor before that write, so the field
 * loop poses it again where it is shown (x1_ActStepPoseAgain).
 *
 * With pieces of a whole logic frame nothing is recorded and every transform is the original's.
 */
#define STEP_COMPONENTS 9 /* position, rotation, scale: x, y, z each */
#define STEP_ANGLE_FIRST 3
#define STEP_ANGLE_LAST 5

typedef enum { STEP_IDLE, STEP_BEGUN, STEP_SHOWN } StepState;

typedef struct {
    unsigned int serial; /* the logic frame the record was begun in */
    int owner;           /* the identity of the actor or unit it was begun for */
    StepState state;
    int marked;           /* the motion update has posed the actor */
    float jump;           /* a move longer than this in one logic frame is shown at once, 0 for none */
    int actor;            /* a sudden move out of a slow one is shown at once too */
    float moved, turned;  /* what the logic frame before this one moved and turned it */
    float way[3];         /* how the logic frame before this one moved it, a placement too; 0 after a jump */
    unsigned int placed;  /* the last logic frame in which it was placed, 0 for none */
    unsigned int live;    /* one bit per component that advances on the pieces */
    float theta;          /* the fraction of the logic frame reached */
    float start[STEP_COMPONENTS];
    float end[STEP_COMPONENTS];
    float shown[STEP_COMPONENTS];
    float mark[STEP_COMPONENTS];
    unsigned int late;        /* one bit per component that was written after the motion update */
    unsigned int late_serial; /* the logic frame that late is of */
    unsigned int pose_again;  /* the logic frame in which such a component was shown along the step, 0 for none */
    unsigned int script_serial;    /* the last logic frame in which a script wrote a transform component */
    int script_owner;              /* the actor identity that script_serial belongs to */
    unsigned int script_mask;      /* components written by a script in script_serial */
    unsigned int script_prev_mask; /* components written by a script in script_serial - 1 */
} StepRecord;

static StepRecord sActorStep[ACTOR_COUNT];
static StepRecord sUnitStep[MAP_UNIT_COUNT];
static unsigned int sStepSerial;

static void stepRead(float out[STEP_COMPONENTS], const Vector4 *position, const Vector4 *rotation,
                     const Vector4 *scale) {
    out[0] = position->x;
    out[1] = position->y;
    out[2] = position->z;
    out[3] = rotation->x;
    out[4] = rotation->y;
    out[5] = rotation->z;
    out[6] = scale->x;
    out[7] = scale->y;
    out[8] = scale->z;
}

static float *stepComponent(Vector4 *position, Vector4 *rotation, Vector4 *scale, int index) {
    Vector4 *vector = index < 3 ? position : index < 6 ? rotation : scale;

    switch (index % 3) {
    case 0: return &vector->x;
    case 1: return &vector->y;
    default: return &vector->z;
    }
}

/* Bitwise equality: a component counts as untouched only when it holds the very value written. */
static int stepSame(float a, float b) {
    u32 bits_a;
    u32 bits_b;

    __builtin_memcpy(&bits_a, &a, sizeof(bits_a));
    __builtin_memcpy(&bits_b, &b, sizeof(bits_b));
    return bits_a == bits_b;
}

/* The value a fraction theta along the step of a component. Angles take the short way. */
static float stepAt(const StepRecord *record, int index, float end, float theta) {
    float difference = end - record->start[index];

    if (index >= STEP_ANGLE_FIRST && index <= STEP_ANGLE_LAST) {
        while (difference > 3.1415927f)
            difference -= 6.2831855f;
        while (difference < -3.1415927f)
            difference += 6.2831855f;
    }
    return record->start[index] + difference * theta;
}

/* The pieces of the field loop or of the battle loop are running and the current one is shorter
 * than a logic frame. */
static int stepActive(void) {
    return x1_Step.dt < 1.0f && (x1_GameLoopState.kind == GAME_MODE_CF_MAIN ||
                                 x1_GameLoopState.kind == GAME_MODE_CF_EVENT || x1_GameLoopState.kind == GAME_MODE_BATTLE);
}

/* A move of one logic frame of at least this, and a turn, in which an actor did not move or turned
 * but little before is a placement: a person walks and runs by less. After a placement the actor
 * counts as at rest, but a move that goes on the way of the logic frame before, off it by at most
 * STEP_GOES_ON of its length, is a step: a script that carries the actor on a lift that sets off at
 * full speed places it on the first logic frame only. A move that a map unit makes in the same
 * logic frame, off it by at most STEP_RIDES of its length, is a step too when the unit goes on its
 * own way: the actor rides a lift that was already moving, also on the first logic frame after a
 * jump onto it. */
#define STEP_PLACED_MOVE 0.25f
#define STEP_PLACED_TURN 1.0f
#define STEP_PLACED_RATIO 3.0f
#define STEP_GOES_ON 0.5f
#define STEP_RIDES 0.0625f

static void stepLengths(const StepRecord *record, const Vector4 *position, const Vector4 *rotation, float *moved,
                        float *turned) {
    const float to[6] = {position->x, position->y, position->z, rotation->x, rotation->y, rotation->z};
    float way[6];
    int i;

    for (i = 0; i < 6; i++) {
        way[i] = to[i] - record->start[i];
        if (i >= STEP_ANGLE_FIRST) {
            way[i] -= 6.2831855f * __builtin_floorf(way[i] / 6.2831855f + 0.5f);
        }
    }
    *moved = __builtin_sqrtf(way[0] * way[0] + way[1] * way[1] + way[2] * way[2]);
    *turned = __builtin_sqrtf(way[3] * way[3] + way[4] * way[4] + way[5] * way[5]);
}

/* Whether the move of this logic frame goes on the way of the logic frame before. */
static int stepGoesOn(const StepRecord *record, const Vector4 *position) {
    const float before =
        record->way[0] * record->way[0] + record->way[1] * record->way[1] + record->way[2] * record->way[2];
    const float x = position->x - record->start[0] - record->way[0];
    const float y = position->y - record->start[1] - record->way[1];
    const float z = position->z - record->start[2] - record->way[2];

    return before > 0.0f && x * x + y * y + z * z <= before * (STEP_GOES_ON * STEP_GOES_ON);
}

/* Whether the actor makes the move of this logic frame with a map unit that goes on its own way:
 * it rides the unit. */
static int stepRides(const StepRecord *record, const Vector4 *position) {
    int i;

    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        const StepRecord *unit = &sUnitStep[i];
        const Vector4 *at = &x1_MapUnit[i].position;
        float way[3];
        float x;
        float y;
        float z;

        if (unit->state != STEP_BEGUN || unit->serial != sStepSerial || unit->owner != x1_MapUnit[i].serial ||
            !stepGoesOn(unit, at))
            continue;
        way[0] = at->x - unit->start[0];
        way[1] = at->y - unit->start[1];
        way[2] = at->z - unit->start[2];
        x = position->x - record->start[0] - way[0];
        y = position->y - record->start[1] - way[1];
        z = position->z - record->start[2] - way[2];
        if (x * x + y * y + z * z <= (way[0] * way[0] + way[1] * way[1] + way[2] * way[2]) * (STEP_RIDES * STEP_RIDES))
            return 1;
    }
    return 0;
}

/* Whether the transform is a placement, not a step: far from where the logic frame found it, a
 * sudden scale toggle between hidden (< 0.05) and visible, or, for an actor, a sudden move. */
static int stepPlaced(StepRecord *record, const Vector4 *position, const Vector4 *rotation, const Vector4 *scale) {
    float moved;
    float turned;
    const float sc[3] = {scale->x, scale->y, scale->z};
    int k;

    if (record->placed == sStepSerial && sStepSerial != 0)
        return 1;
    for (k = 0; k < 3; k++) {
        if ((__builtin_fabsf(record->start[6 + k]) < 0.05f) != (__builtin_fabsf(sc[k]) < 0.05f)) {
            record->placed = sStepSerial;
            return 1;
        }
    }
    if (!(record->jump > 0.0f))
        return 0;
    stepLengths(record, position, rotation, &moved, &turned);
    if (moved > record->jump ||
        (record->actor && ((moved > STEP_PLACED_MOVE && moved > record->moved * STEP_PLACED_RATIO &&
                            !stepGoesOn(record, position) && !stepRides(record, position)) ||
                           (turned > STEP_PLACED_TURN && turned > record->turned * STEP_PLACED_RATIO)))) {
        record->placed = sStepSerial;
        return 1;
    }
    return 0;
}

static void stepBegin(StepRecord *record, int owner, Vector4 *position, Vector4 *rotation, Vector4 *scale) {
    if (record->state == STEP_BEGUN && record->serial == sStepSerial)
        return;
    record->state = STEP_IDLE;
    if (!stepActive())
        return;
    if (record->serial != 0 && record->serial + 1 == sStepSerial && record->owner == owner) {
        float moved;
        float turned;
        int jumped;

        /* What the logic frame before made of it, up to this one's start. After a jump or a
         * placement the actor counts as at rest; the way of a placement is kept (stepGoesOn), the
         * way of a jump is not. */
        stepLengths(record, position, rotation, &moved, &turned);
        jumped = record->jump > 0.0f && moved > record->jump;
        if (jumped || record->placed == record->serial) {
            record->moved = record->turned = 0.0f;
        } else {
            record->moved = moved;
            record->turned = turned;
        }
        record->way[0] = jumped ? 0.0f : position->x - record->start[0];
        record->way[1] = jumped ? 0.0f : position->y - record->start[1];
        record->way[2] = jumped ? 0.0f : position->z - record->start[2];
    } else if (record->serial != sStepSerial) {
        record->moved = record->turned = 0.0f;
        record->way[0] = record->way[1] = record->way[2] = 0.0f;
    }
    record->state = STEP_BEGUN;
    record->serial = sStepSerial;
    record->owner = owner;
    record->marked = 0;
    record->jump = 0.0f;
    record->theta = x1_Step.dt;
    stepRead(record->start, position, rotation, scale);
}

static int stepBegun(const StepRecord *record) {
    return record->state == STEP_BEGUN && record->serial == sStepSerial && stepActive();
}

static void stepMark(StepRecord *record, Vector4 *position, Vector4 *rotation, Vector4 *scale) {
    if (!stepBegun(record))
        return;
    stepRead(record->mark, position, rotation, scale);
    record->marked = 1;
}

static unsigned int stepScriptCutMask(const StepRecord *record, int owner) {
    if (record->script_owner == 0 || record->script_owner != owner || record->script_serial != sStepSerial)
        return 0;
    return record->script_mask & ~record->script_prev_mask;
}

/* One bit per component that something wrote after the motion update: it holds neither the value
 * the logic frame found nor the one the update posed the actor at. */
static unsigned int stepLate(const StepRecord *record, Vector4 *position, Vector4 *rotation, Vector4 *scale) {
    unsigned int late = 0;
    int i;

    if (!record->marked)
        return 0;
    for (i = 0; i < STEP_COMPONENTS; i++) {
        const float end = *stepComponent(position, rotation, scale, i);

        if (!stepSame(end, record->start[i]) && !stepSame(end, record->mark[i]))
            late |= 1u << i;
    }
    return late;
}

/* Returns whether a component that was written after the motion update is shown along the step. */
static int stepShow(StepRecord *record, int owner, Vector4 *position, Vector4 *rotation, Vector4 *scale) {
    const unsigned int lateBefore = record->late_serial + 1 == sStepSerial ? record->late : 0;
    const unsigned int scriptCut = stepScriptCutMask(record, owner);
    unsigned int late;
    unsigned int carried;
    int moved = 0;
    int i;

    record->late = 0;
    record->late_serial = sStepSerial;

    if (!stepBegun(record) || record->owner != owner) {
        record->state = STEP_IDLE;
        return 0;
    }
    /* What was written after the motion update is kept for the next logic frame, a placement's
     * too: what a script goes on writing then is shown along that frame. */
    late = stepLate(record, position, rotation, scale);
    record->late = late;
    /* A placement is not a step: it shows at once. */
    if (stepPlaced(record, position, rotation, scale)) {
        record->state = STEP_IDLE;
        return 0;
    }
    /* A component written late is carried when it was written late on the logic frame before too,
     * and so is the position of an actor that rides a map unit from the first such logic frame.
     * What a script writes in this logic frame and did not write in the one before still shows at
     * once (stepScriptCutMask), on a moving map unit too. */
    carried = lateBefore;
    if (record->actor && (late & ~lateBefore & 7u) != 0 && stepRides(record, position))
        carried |= 7u;
    record->live = 0;
    for (i = 0; i < STEP_COMPONENTS; i++) {
        float *component = stepComponent(position, rotation, scale, i);
        float end = *component;
        int isLate = 0;

        if (stepSame(end, record->start[i]))
            continue;
        if (late & (1u << i)) {
            if (!(carried & (1u << i)))
                continue;
            isLate = 1;
        }
        if ((scriptCut & (1u << i)) != 0)
            continue;
        if (isLate)
            moved = 1;
        record->end[i] = end;
        record->shown[i] = stepAt(record, i, end, record->theta);
        *component = record->shown[i];
        record->live |= 1u << i;
    }
    record->state = record->live != 0 ? STEP_SHOWN : STEP_IDLE;
    return moved;
}

static void stepPiece(StepRecord *record, Vector4 *position, Vector4 *rotation, Vector4 *scale) {
    int i;

    if (record->state != STEP_SHOWN)
        return;
    record->theta += x1_Step.dt;
    if (record->theta > 1.0f)
        record->theta = 1.0f;
    for (i = 0; i < STEP_COMPONENTS; i++) {
        float *component;

        if (!(record->live & (1u << i)))
            continue;
        component = stepComponent(position, rotation, scale, i);
        if (!stepSame(*component, record->shown[i])) {
            record->live &= ~(1u << i);
            continue;
        }
        record->shown[i] = stepAt(record, i, record->end[i], record->theta);
        *component = record->shown[i];
    }
}

static void stepFinish(StepRecord *record, Vector4 *position, Vector4 *rotation, Vector4 *scale) {
    int i;

    if (record->state == STEP_SHOWN) {
        for (i = 0; i < STEP_COMPONENTS; i++) {
            float *component = stepComponent(position, rotation, scale, i);

            if ((record->live & (1u << i)) && stepSame(*component, record->shown[i]))
                *component = record->end[i];
        }
    }
    record->state = STEP_IDLE;
}

/*
 * Values that a script sets and the draw reads: the colour the map is drawn with (Stage.setColor)
 * and the alpha of the movie (Movie.update). Both are only read when a picture is drawn. A logic
 * frame that changes one shows it along the frame, from the value the frame found to the value it
 * left, and the logical value is given back at the start of the next logic frame. A script that
 * sets one of them once makes a cut, which then takes the length of one logic frame at most.
 *
 * The fog is shown from tcamera.c, where it is applied to the models on every piece. The values
 * that scripts write directly (the studio camera's translation, rotation and field of view, the
 * studio light's colours and directions) are in the script records below.
 */
#define VALUE_COMPONENTS 4 /* the map's red, green and blue, then the movie's alpha */
#define VALUE_ALPHA 3

typedef struct {
    unsigned int serial;
    int state; /* 0 idle, 1 begun, 2 shown */
    float theta;
    unsigned int live;
    float start[VALUE_COMPONENTS];
    float end[VALUE_COMPONENTS];
    float shown[VALUE_COMPONENTS];
} ValueRecord;

static ValueRecord sValues;
/* The movie's alpha, which the field loop names (x1_FieldStepMovieAlpha): the map code and its
 * tests run without the movie layer. */
static char *sMovieAlpha;

void x1_FieldStepMovieAlpha(char *alpha) {
    sMovieAlpha = alpha;
}

static float valueGet(int index) {
    switch (index) {
    case 0: return x1_GameLoopState.map_color.x;
    case 1: return x1_GameLoopState.map_color.y;
    case 2: return x1_GameLoopState.map_color.z;
    default: return sMovieAlpha != 0 ? (float)(unsigned char)*sMovieAlpha : 0.0f;
    }
}

static void valuePut(int index, float value) {
    switch (index) {
    case 0: x1_GameLoopState.map_color.x = value; break;
    case 1: x1_GameLoopState.map_color.y = value; break;
    case 2: x1_GameLoopState.map_color.z = value; break;
    default:
        if (sMovieAlpha != 0) {
            *sMovieAlpha = (char)(unsigned char)(int)(value + 0.5f);
        }
        break;
    }
}

static void valueBegin(void) {
    int i;

    if (sValues.state == 1 && sValues.serial == sStepSerial)
        return;
    sValues.state = 0;
    if (!stepActive())
        return;
    sValues.state = 1;
    sValues.serial = sStepSerial;
    sValues.theta = x1_Step.dt;
    for (i = 0; i < VALUE_COMPONENTS; i++)
        sValues.start[i] = valueGet(i);
}

static void valueShow(void) {
    int i;

    if (sValues.state != 1 || sValues.serial != sStepSerial || !stepActive()) {
        sValues.state = 0;
        return;
    }
    sValues.live = 0;
    for (i = 0; i < VALUE_COMPONENTS; i++) {
        float end = valueGet(i);

        if (stepSame(end, sValues.start[i]))
            continue;
        /* A one-tick movie alpha cut between transparent and opaque snaps instead of fading. */
        if (i == VALUE_ALPHA && ((sValues.start[i] <= 0.5f && end >= 127.5f) ||
                                 (sValues.start[i] >= 127.5f && end <= 0.5f)))
            continue;
        sValues.end[i] = end;
        sValues.shown[i] = sValues.start[i] + (end - sValues.start[i]) * sValues.theta;
        valuePut(i, sValues.shown[i]);
        sValues.shown[i] = valueGet(i);
        sValues.live |= 1u << i;
    }
    sValues.state = sValues.live != 0 ? 2 : 0;
}

static void valuePiece(void) {
    int i;

    if (sValues.state != 2)
        return;
    sValues.theta += x1_Step.dt;
    if (sValues.theta > 1.0f)
        sValues.theta = 1.0f;
    for (i = 0; i < VALUE_COMPONENTS; i++) {
        if (!(sValues.live & (1u << i)))
            continue;
        if (!stepSame(valueGet(i), sValues.shown[i])) {
            sValues.live &= ~(1u << i);
            continue;
        }
        valuePut(i, sValues.start[i] + (sValues.end[i] - sValues.start[i]) * sValues.theta);
        sValues.shown[i] = valueGet(i);
    }
}

static void valueFinish(void) {
    int i;

    if (sValues.state == 2) {
        for (i = 0; i < VALUE_COMPONENTS; i++) {
            if ((sValues.live & (1u << i)) && stepSame(valueGet(i), sValues.shown[i]))
                valuePut(i, sValues.end[i]);
        }
    }
    sValues.state = 0;
}

/*
 * Values that a script writes directly and the draw reads: the setters of the studio camera and
 * of the studio light. A script writes a value once to cut to it and writes it on every logic
 * frame to move it. A value written on two logic frames in a row, by a step of at most its
 * limit, is a move, and the picture shows it along the logic frame from the value the frame
 * found to the value it left. A value written on this logic frame and not on the one before, or
 * by a longer step, is a cut and shows at once. The logical value is given back when the next
 * logic frame starts, before anything of the logic reads it.
 *
 * x1_FieldStepScript is called before the write, so the record holds the value the frame found.
 * The value is only tracked while the pieces run, so the original rate does nothing at all.
 */
/*
 * A value is a float array, a single integer (an alpha), or a shadow array that a function pushes
 * to where the draw reads it (a value kept inside the renderer, which the shadow stands for). The
 * table holds the records of the studio camera and light, and per actor the filter values, the
 * three point light colours and the three point light positions, an alpha, and the global point
 * lights and the clear colour. A record is kept for as long as its address is used.
 */
#define SCRIPT_SLOTS (64 + ACTOR_COUNT * 9)
#define SCRIPT_COMPONENTS 4

typedef struct {
    const void *key;  /* the address the record is for */
    float *value;     /* the first of count floats that the script writes, 0 for an integer */
    int *integer;     /* the integer that the script writes, 0 for floats */
    short *half;      /* the 16-bit integer that the script writes, 0 for the other kinds */
    void (*apply)(float *value, int count); /* pushes the shadow value to where the draw reads it */
    int count;
    int angles;           /* the components are angles: they take the short way round */
    float limit;          /* the longest step, as the length of the change of all components */
    int written;          /* the value was written by a script at least once */
    unsigned int written_serial;
    int state; /* 0 idle, 1 begun, 2 shown */
    unsigned int serial;
    int move; /* written on the logic frame before this one too */
    int kept; /* wrote holds what the script left: a component is only shown along the frame if it still holds it */
    float wrote[SCRIPT_COMPONENTS];
    float theta;
    unsigned int live;
    float start[SCRIPT_COMPONENTS];
    float end[SCRIPT_COMPONENTS];
    float shown[SCRIPT_COMPONENTS];
} ScriptRecord;

static ScriptRecord sScript[SCRIPT_SLOTS];

static float scriptGet(const ScriptRecord *record, int index) {
    if (record->integer != 0)
        return (float)*record->integer;
    if (record->half != 0)
        return (float)*record->half;
    return record->value[index];
}

static void scriptPut(ScriptRecord *record, int index, float value) {
    if (record->integer != 0)
        *record->integer = (int)(value + (value < 0.0f ? -0.5f : 0.5f));
    else if (record->half != 0)
        *record->half = (short)(int)(value + (value < 0.0f ? -0.5f : 0.5f));
    else
        record->value[index] = value;
}

static void scriptApply(ScriptRecord *record) {
    if (record->apply != 0)
        record->apply(record->value, record->count);
}

/* The change of a component from the value the frame found to the one it left. */
static float scriptDifference(const ScriptRecord *record, int index, float end) {
    float difference = end - record->start[index];

    if (record->angles) {
        while (difference > 3.1415927f)
            difference -= 6.2831855f;
        while (difference < -3.1415927f)
            difference += 6.2831855f;
    }
    return difference;
}

static void scriptBegin(const void *key, float *value, int *integer, short *half, void (*apply)(float *, int),
                        int count, int angles, float limit) {
    ScriptRecord *record = 0;
    int i;

    if (key == 0 || count < 1 || count > SCRIPT_COMPONENTS)
        return;
    for (i = 0; i < SCRIPT_SLOTS; i++) {
        if (sScript[i].key == key) {
            record = &sScript[i];
            break;
        }
        if (record == 0 && sScript[i].key == 0)
            record = &sScript[i];
    }
    if (record == 0)
        return;
    if (record->key != key) {
        record->key = key;
        record->value = value;
        record->integer = integer;
        record->half = half;
        record->apply = apply;
        record->count = count;
        record->written = 0;
        record->state = 0;
    }
    record->angles = angles;
    record->limit = limit;
    if (record->written && record->written_serial == sStepSerial)
        return;
    record->move = record->written && record->written_serial + 1 == sStepSerial;
    record->written = 1;
    record->written_serial = sStepSerial;
    record->state = 0;
    record->kept = 0;
    if (!stepActive())
        return;
    record->state = 1;
    record->serial = sStepSerial;
    record->theta = x1_Step.dt;
    for (i = 0; i < record->count; i++)
        record->start[i] = scriptGet(record, i);
}

void x1_FieldStepScript(float *value, int count, int angles, float limit) {
    scriptBegin(value, value, 0, 0, 0, count, angles, limit);
}

/* Called after the write of a value that another owner may write too (the game's camera): each
 * component is shown along the logic frame only if nothing wrote it after the script. */
void x1_FieldStepScriptWrote(const float *value) {
    int slot;
    int i;

    for (slot = 0; slot < SCRIPT_SLOTS; slot++) {
        ScriptRecord *record = &sScript[slot];

        if (record->key == value && record->value != 0) {
            for (i = 0; i < record->count; i++)
                record->wrote[i] = record->value[i];
            record->kept = 1;
            return;
        }
    }
}

void x1_FieldStepScriptInt(int *value, float limit) {
    scriptBegin(value, 0, value, 0, 0, 1, 0, limit);
}

void x1_FieldStepScriptShort(short *value, float limit) {
    scriptBegin(value, 0, 0, value, 0, 1, 0, limit);
}

void x1_FieldStepScriptApply(float *shadow, int count, int angles, float limit, void (*apply)(float *, int)) {
    scriptBegin(shadow, shadow, 0, 0, apply, count, angles, limit);
}

static void scriptShow(void) {
    int slot;

    for (slot = 0; slot < SCRIPT_SLOTS; slot++) {
        ScriptRecord *record = &sScript[slot];
        float length = 0.0f;
        int i;

        if (record->state != 1)
            continue;
        if (record->serial != sStepSerial || !stepActive() || !record->move) {
            record->state = 0;
            continue;
        }
        for (i = 0; i < record->count; i++) {
            float difference = scriptDifference(record, i, scriptGet(record, i));

            length += difference * difference;
        }
        if (length > record->limit * record->limit) {
            record->state = 0;
            continue;
        }
        record->live = 0;
        for (i = 0; i < record->count; i++) {
            float end = scriptGet(record, i);

            if (stepSame(end, record->start[i]))
                continue;
            /* Another owner wrote this one after the script: it is that owner's to show. */
            if (record->kept && !stepSame(end, record->wrote[i]))
                continue;
            record->end[i] = end;
            scriptPut(record, i, record->start[i] + scriptDifference(record, i, end) * record->theta);
            record->shown[i] = scriptGet(record, i);
            record->live |= 1u << i;
        }
        record->state = record->live != 0 ? 2 : 0;
        if (record->state == 2)
            scriptApply(record);
    }
}

static void scriptPiece(void) {
    int slot;

    for (slot = 0; slot < SCRIPT_SLOTS; slot++) {
        ScriptRecord *record = &sScript[slot];
        int i;

        if (record->state != 2)
            continue;
        record->theta += x1_Step.dt;
        if (record->theta > 1.0f)
            record->theta = 1.0f;
        for (i = 0; i < record->count; i++) {
            if (!(record->live & (1u << i)))
                continue;
            if (!stepSame(scriptGet(record, i), record->shown[i])) {
                record->live &= ~(1u << i);
                continue;
            }
            scriptPut(record, i, record->start[i] + scriptDifference(record, i, record->end[i]) * record->theta);
            record->shown[i] = scriptGet(record, i);
        }
        scriptApply(record);
    }
}

static void scriptFinish(void) {
    int slot;

    for (slot = 0; slot < SCRIPT_SLOTS; slot++) {
        ScriptRecord *record = &sScript[slot];
        int i;

        if (record->state == 2) {
            for (i = 0; i < record->count; i++) {
                if ((record->live & (1u << i)) && stepSame(scriptGet(record, i), record->shown[i]))
                    scriptPut(record, i, record->end[i]);
            }
            scriptApply(record);
        }
        record->state = 0;
    }
}

void x1_ActStepBegin(Actor *x1_actor) {
    stepBegin(&sActorStep[x1_actor->number], x1_actor->inUseId, &x1_actor->position, &x1_actor->rotation, &x1_actor->scale);
}

/* Begins the record of every actor and every map unit with the transform as the logic frame finds
 * it, before anything of the frame (scripts, observers, hooks) has written to it. A move longer
 * than jump in the logic frame counts as a placement and shows at once. */
void x1_ActStepBeginAll(float jump) {
    int i;

    valueBegin();
    for (i = 0; i < ACTOR_COUNT; i++) {
        if (x1_actor[i].inUseId == 0 || (x1_actor[i].flags & 0x8) != 0)
            continue;
        x1_ActStepBegin(&x1_actor[i]);
        if (sActorStep[i].state == STEP_BEGUN && sActorStep[i].serial == sStepSerial) {
            sActorStep[i].jump = jump;
            sActorStep[i].actor = 1;
        }
    }
    for (i = 0; i < MAP_UNIT_COUNT; i++) {
        if (x1_MapUnit[i].serial < 0)
            continue;
        x1_UnitStepBegin(&x1_MapUnit[i]);
        if (sUnitStep[i].state == STEP_BEGUN && sUnitStep[i].serial == sStepSerial)
            sUnitStep[i].jump = jump;
    }
}

int x1_ActStepPlaced(const Actor *x1_actor) {
    StepRecord *record = &sActorStep[x1_actor->number];

    if (record->placed == sStepSerial && sStepSerial != 0)
        return 1;
    return stepBegun(record) && stepPlaced(record, &x1_actor->position, &x1_actor->rotation, &x1_actor->scale);
}

/* Whether x1_FieldStepShow of this logic frame moved the actor after its motion update posed it. reached
 * receives the part of the logic frame it is shown at. */
int x1_ActStepPoseAgain(const Actor *x1_actor, float *reached) {
    const StepRecord *record = &sActorStep[x1_actor->number];

    if (record->pose_again != sStepSerial || sStepSerial == 0 || record->state != STEP_SHOWN)
        return 0;
    *reached = record->theta;
    return 1;
}

void x1_ActStepCancel(Actor *x1_actor) {
    sActorStep[x1_actor->number].state = STEP_IDLE;
}

static void stepScriptRecord(StepRecord *record, u32 owner, unsigned int mask) {
    if (record->script_owner != owner) {
        record->script_owner = owner;
        record->script_serial = sStepSerial;
        record->script_prev_mask = 0;
        record->script_mask = mask;
        return;
    }
    if (record->script_serial != sStepSerial) {
        record->script_prev_mask = (record->script_serial + 1 == sStepSerial) ? record->script_mask : 0;
        record->script_serial = sStepSerial;
        record->script_mask = mask;
    } else {
        record->script_mask |= mask;
    }
}

/*
 * Records that a script directly wrote the actor's transform components in `mask` (bits 0-2
 * position, 3-5 rotation, 6-8 scale) on this logic frame. A one-shot script write (not also
 * written on the previous logic frame) is a staging placement and shows at once; consecutive
 * logic-frame writes interpolate smoothly along the step.
 */
void x1_ActStepScriptTransform(const Actor *x1_actor, unsigned int mask) {
    if (x1_actor == 0 || x1_actor->inUseId == 0 || x1_actor->number < 0 || x1_actor->number >= ACTOR_COUNT)
        return;
    stepScriptRecord(&sActorStep[x1_actor->number], x1_actor->inUseId, mask);
}

/* Same one-shot script staging rule for MapUnitRecord transforms (Unit.setTranslate/Rotate/Scale). */
void x1_UnitStepScriptTransform(const MapUnitRecord *unit, unsigned int mask) {
    ptrdiff_t idx;

    if (unit == 0 || unit->serial == 0)
        return;
    idx = unit - x1_MapUnit;
    if (idx < 0 || idx >= MAP_UNIT_COUNT)
        return;
    stepScriptRecord(&sUnitStep[idx], unit->serial, mask);
}

void x1_ActStepMotion(Actor *x1_actor) {
    StepRecord *record = &sActorStep[x1_actor->number];
    const unsigned int scriptCut = stepScriptCutMask(record, x1_actor->inUseId);
    Vector4 position;
    Vector4 rotation;
    Vector4 scale;
    int i;

    /* The logic's own pose at the logic's transform, then the picture's along the step. */
    x1_ACT_updateMotionLogic(x1_actor);
    if (!stepBegun(record)) {
        x1_ACT_updateMotionShown(x1_actor);
        return;
    }
    /* A placement is not posed along a step either. */
    if (stepPlaced(record, &x1_actor->position, &x1_actor->rotation, &x1_actor->scale)) {
        record->state = STEP_IDLE;
        x1_ACT_updateMotionShown(x1_actor);
        return;
    }
    position = x1_actor->position;
    rotation = x1_actor->rotation;
    scale = x1_actor->scale;
    for (i = 0; i < STEP_COMPONENTS; i++) {
        float *component = stepComponent(&x1_actor->position, &x1_actor->rotation, &x1_actor->scale, i);

        if ((scriptCut & (1u << i)) == 0 && !stepSame(*component, record->start[i]))
            *component = stepAt(record, i, *component, record->theta);
    }
    x1_ACT_updateMotionShown(x1_actor);
    x1_actor->position = position;
    x1_actor->rotation = rotation;
    x1_actor->scale = scale;
    stepMark(record, &x1_actor->position, &x1_actor->rotation, &x1_actor->scale);
}

void x1_ActStepShownPosition(Actor *x1_actor, Vector4 *out) {
    StepRecord *record = &sActorStep[x1_actor->number];
    const unsigned int scriptCut = stepScriptCutMask(record, x1_actor->inUseId);

    *out = x1_actor->position;
    if (!stepBegun(record))
        return;
    if (stepPlaced(record, &x1_actor->position, &x1_actor->rotation, &x1_actor->scale))
        return;
    if ((scriptCut & (1u << 0)) == 0 && !stepSame(out->x, record->start[0]))
        out->x = stepAt(record, 0, out->x, record->theta);
    if ((scriptCut & (1u << 1)) == 0 && !stepSame(out->y, record->start[1]))
        out->y = stepAt(record, 1, out->y, record->theta);
    if ((scriptCut & (1u << 2)) == 0 && !stepSame(out->z, record->start[2]))
        out->z = stepAt(record, 2, out->z, record->theta);
}

void x1_UnitStepBegin(MapUnitRecord *unit) {
    stepBegin(&sUnitStep[unit - x1_MapUnit], unit->serial, &unit->position, &unit->rotation, &unit->scale);
}

void x1_UnitStepMark(MapUnitRecord *unit) {
    stepMark(&sUnitStep[unit - x1_MapUnit], &unit->position, &unit->rotation, &unit->scale);
}

void x1_FieldStepShow(void) {
    int i;

    valueShow();
    scriptShow();
    for (i = 0; i < ACTOR_COUNT; i++) {
        sActorStep[i].pose_again = stepShow(&sActorStep[i], x1_actor[i].inUseId, &x1_actor[i].position,
                                            &x1_actor[i].rotation, &x1_actor[i].scale)
                                       ? sStepSerial
                                       : 0;
    }
    for (i = 0; i < MAP_UNIT_COUNT; i++)
        stepShow(&sUnitStep[i], x1_MapUnit[i].serial, &x1_MapUnit[i].position, &x1_MapUnit[i].rotation, &x1_MapUnit[i].scale);
}

void x1_FieldStepPiece(void) {
    int i;

    valuePiece();
    scriptPiece();
    for (i = 0; i < ACTOR_COUNT; i++)
        stepPiece(&sActorStep[i], &x1_actor[i].position, &x1_actor[i].rotation, &x1_actor[i].scale);
    for (i = 0; i < MAP_UNIT_COUNT; i++)
        stepPiece(&sUnitStep[i], &x1_MapUnit[i].position, &x1_MapUnit[i].rotation, &x1_MapUnit[i].scale);
}

void x1_FieldStepTick(void) {
    int i;

    valueFinish();
    scriptFinish();
    for (i = 0; i < ACTOR_COUNT; i++)
        stepFinish(&sActorStep[i], &x1_actor[i].position, &x1_actor[i].rotation, &x1_actor[i].scale);
    for (i = 0; i < MAP_UNIT_COUNT; i++)
        stepFinish(&sUnitStep[i], &x1_MapUnit[i].position, &x1_MapUnit[i].rotation, &x1_MapUnit[i].scale);
    sStepSerial++;
}
