#include "common.h"
#include "shared.h"
#include "ov12/assert_prog.h"
#include "ov12/rg_heap.h"
#include "ov12/rg_bxx.h"
#include "ov12/rg_effect_env.h"
#include "ov12/rg_particle_effect.h"
#include "ov12/xrg_rand_int.h"
#include "ov12/rg_error.h"
#include "engine/zgs_vec.h"

/* The 16 floats of an RgMatrix applied to a vector, all four lanes (the vector's w lane included). */
static inline Vector4 rgApplyMatrix(const float *matrix, Vector4 vector) {
    return zgs_vec_apply((const float(*)[4])matrix, vector);
}

/* The size of the block CreateRgParticleEffect allocates. */
#define RG_PARTICLE_EFFECT_SIZE 0x470
/* Size of the buffer that RgParticleEffectEssenceSerialize clears before it copies an essence. */
#define RG_PARTICLE_ESSENCE_SLOT_SIZE 0x100

/* Assertion expressions, source file and error formats used below. */
const char x1_particleEffectAssertEffectNotNil[16] = "pEff != NIL";

const char x1_particleEffectSourcePath[32] = "../rg_particle_effect.euc.c";

const char x1_particleEffectAssertEssenceArrayNotNil[16] = "aEss != NIL";

const char x1_particleEffectAssertEssenceNotNil[16] = "pEss != NIL";

const char x1_particleEffectAssertDataNotNil[16] = "pData != NIL";

const char x1_particleEffectAssertSourceNotNil[16] = "pSrc != NIL";

const char x1_particleEffectAssertCharNotNil[16] = "pChar != NIL";

/* Copies an essence's timing, life and appearance into a shoot and resets its emission state. */
static void _InitShoot(RgParticleShoot *shoot, RgParticleEffectEssence *essence) {
    shoot->interval = essence->interval;
    shoot->duration = essence->duration;
    shoot->speed = essence->speed;
    shoot->lifeMax = shoot->life = essence->life;
    x1_XrgCopyVector(shoot->appearance, essence->appearance);
    x1_XrgCopyVector(shoot->appearanceRate, essence->appearanceRate);
    shoot->x1_cursor = 0;
    shoot->emitRemainder = 0;
    x1_XrgUnitMatrix(shoot->localMatrix);
    shoot->hasPrevious = 0;
    x1_XrgUnitMatrix(shoot->previousMatrix);
    x1_XrgClearVector(shoot->inertia);
}

static inline int _MaxInt(int a, int b) {
    return (a >= b) ? a : b;
}

/*
 * Emits the particles of one shot. An opening shot emits its full count once its duration
 * has run out; a running shot emits from duration * deltaTime plus the carried remainder.
 * Particles are spread along the segment between the previous and the current origin.
 */
static void _ShootParticles(RgParticleShot *shot, float deltaTime, int opening) {
    RgParticleShoot *shoot;
    XrgParticle *end;
    unsigned int count;
    XrgParticle *x1_cursor;
    RgMatrix matrix;
    float *localMatrix;
    RgVector base0;
    RgVector base1;
    RgVector inertia;
    RgVector point;
    RgVector dir;
    RgVector zero;
    RgVector appearance;
    RgVector appearanceRate;
    float pitchRange;
    float yawRange;
    float piBound;
    float hiMin;
    float twoPi;
    float emitted;
    float ret;
    float invCount;
    float interval;
    float scale;
    unsigned int requested;
    int intRet;

    end = shot->particles + shot->particleCount;
    shoot = &shot->shoot;
    /* Opening shots emit once; running shots emit for the elapsed time. */
    if (opening != 0) {
        if (shoot->duration > 0.0f) {
            return;
        }
        count = shot->particleCount;
    } else {
        shoot->life = shoot->life - deltaTime;
        if (shoot->life < 0.0f) {
            return;
        }
        emitted = shoot->duration * deltaTime + shoot->emitRemainder;
        ret = floorf(emitted);
        shoot->emitRemainder = emitted - ret;
        if (ret <= 0.5f) {
            return;
        }
        intRet = (int)ret;
        count = _MaxInt(intRet, 1);
    }
    x1_XrgCopyVector(inertia, shoot->inertia);
    if (shoot->x1_cursor == 0) {
        shoot->x1_cursor = shot->particles;
    }
    x1_cursor = shoot->x1_cursor;
    piBound = XRG_PI;
    pitchRange = shoot->speed;
    if (pitchRange < 0.0f) {
        pitchRange = 0.0f;
    } else if (pitchRange > piBound) {
        pitchRange = piBound;
    }
    yawRange = shoot->speed;
    hiMin = 0.0f;
    twoPi = XRG_TWO_PI;
    if (yawRange < hiMin) {
        yawRange = hiMin;
    } else if (yawRange > twoPi) {
        yawRange = twoPi;
    }
    localMatrix = shoot->localMatrix;
    x1_XrgCopyMatrix(matrix, localMatrix);
    x1_XrgUnitVector(&matrix[12]);
    x1_XrgCopyVector(base0, &localMatrix[12]);
    if (shoot->hasPrevious != 0) {
        x1_XrgCopyVector(base1, &shoot->previousMatrix[12]);
    } else {
        x1_XrgCopyVector(base1, base0);
        shoot->hasPrevious = 1;
    }
    x1_XrgCopyMatrix(shoot->previousMatrix, localMatrix);
    invCount = zgs_console_div(1.0f, (float)(unsigned int)count);
    requested = count;
    count = count - 1;
    if (requested != 0) {
        do {
            x1_XrgLinearIntpVector(point, base0, base1, (float)count * invCount);
            x1_XrgRandVectorRange(dir, pitchRange, yawRange);
            interval = shoot->interval;
            scale = x1_XrgRand(interval * 0.5f, interval);
            x1_XrgScaleVectorXYZ(dir, dir, scale);
            zgs_vec_store(dir, rgApplyMatrix(matrix, zgs_vec_load(dir)));
            x1_XrgAddVectorXYZ(dir, dir, inertia);
            x1_XrgClearVector(zero);
            x1_XrgCopyVector(appearance, shoot->appearance);
            x1_XrgCopyVector(appearanceRate, shoot->appearanceRate);
            appearance[2] = appearance[2] * XRG_TWO_PI;
            appearance[3] = appearance[3] * XRG_TWO_PI;
            if (appearanceRate[2] != 0.0f) {
                appearance[2] = x1_XrgRand(0.0f, XRG_PI);
            }
            if (appearanceRate[3] != 0.0f) {
                appearance[3] = x1_XrgRand(0.0f, XRG_PI);
            }
            x1_XrgCopyVector(x1_cursor->position.vec, point);
            x1_XrgCopyVector(x1_cursor->velocity.vec, dir);
            x1_XrgCopyVector(x1_cursor->acceleration.vec, zero);
            x1_XrgCopyVector(x1_cursor->appearance.vec, appearance);
            x1_XrgCopyVector(x1_cursor->appearanceRate.vec, appearanceRate);
            x1_cursor++;
            if (x1_cursor >= end) {
                x1_cursor = shot->particles;
            }
        } while (count-- > 0);
    }
    shoot->x1_cursor = x1_cursor;
}

static void _ReInitShoot(RgParticleShoot *shoot) {
    shoot->hasPrevious = 0;
    shoot->life = shoot->lifeMax;
    x1_XrgClearVector(shoot->inertia);
}

const char x1_particleEffectAssertBxxNotNil[16] = "pBxx != NIL";

const char x1_particleEffectTooManyParticleTotalFormat[32] = "too many particle total (%d)";

const char x1_particleEffectMissingTextureFormat[48] = "there is not texture named '%s' for particle";

/*
 * Sets up an effect from an essence array: one particle array shared by all shots, and
 * one shot per essence bound to its texture.
 */
static void _InitEffect(RgParticleEffect *effect, RgParticleEffectEssence *essence, int essenceCount) {
    RgBxx *bxx;
    unsigned int particleTotal;
    unsigned int i;
    RgParticleShot *shot;
    XrgParticle *particles;
    RgBxxPic *pic;
    int repeat;

    bxx = x1_RgEffectEnvGetBxx(x1_InstanceOfRgEffectEnv());
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 246);
    }
    if (essence == 0) {
        x1_assert_prog(x1_particleEffectAssertEssenceArrayNotNil, x1_particleEffectSourcePath, 247);
    }
    if (bxx == 0) {
        x1_assert_prog(x1_particleEffectAssertBxxNotNil, x1_particleEffectSourcePath, 248);
    }
    effect->state = RG_PARTICLE_EFFECT_STATE_ACTIVE;
    particleTotal = 0;
    effect->shootActive = 1;
    x1_InitRgParticleEffectControlData(&effect->controlData);
    for (i = 0; i < essenceCount; i++) {
        particleTotal += essence[i].particleCount;
    }
    effect->particleTotal = particleTotal;
    effect->shootCount = essenceCount;
    if (essenceCount == 0 || particleTotal == 0) {
        effect->particles = 0;
        return;
    }
    if (particleTotal > RG_PARTICLE_TOTAL_MAX) {
        x1_RgError(x1_particleEffectTooManyParticleTotalFormat, x1_particleEffectSourcePath, 267, particleTotal);
    }
    effect->particles = x1_CreateArrayOfXrgParticle(particleTotal);
    particles = effect->particles;
    for (i = 0; i < essenceCount; i++) {
        shot = &effect->shots[i];
        shot->particleCount = essence[i].particleCount;
        shot->particles = particles;
        pic = x1_RgBxxGetPic(bxx, essence[i].textureName);
        shot->life = essence[i].shotLife;
        shot->started = 0;
        repeat = essence[i].repeat;
        shot->lifeMax = essence[i].shotLife;
        shot->pic = pic;
        shot->flags = 0;
        shot->resist = essence[i].resist;
        if (repeat) {
            shot->flags = RG_PARTICLE_SHOT_REPEAT;
        }
        if (shot->pic == 0) {
            x1_RgError(x1_particleEffectMissingTextureFormat, x1_particleEffectSourcePath, 290, essence[i].textureName);
        }
        _InitShoot(&shot->shoot, &essence[i]);
        particles += essence[i].particleCount;
    }
}

static void _DestructEffect(RgParticleEffect *effect) {
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 308);
    }
    if (effect->particles != 0) {
        x1_DisposeArrayOfXrgParticle(effect->particles);
    }
}

/* Allocates an effect and initializes it from the essence array. */
RgParticleEffect *x1_CreateRgParticleEffect(RgParticleEffectEssence *essence, int essenceCount) {
    RgParticleEffect *effect;

    effect = x1_RgHeapAlloc(x1_InstanceOfRgHeap(), sizeof(RgParticleEffect), x1_particleEffectSourcePath, 322);
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 323);
    }
    if (essence == 0) {
        x1_assert_prog(x1_particleEffectAssertEssenceArrayNotNil, x1_particleEffectSourcePath, 324);
    }
    _InitEffect(effect, essence, essenceCount);
    return effect;
}

void x1_DisposeRgParticleEffect(RgParticleEffect *effect) {
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 331);
    }
    _DestructEffect(effect);
    x1_RgHeapFree(x1_InstanceOfRgHeap(), effect, x1_particleEffectSourcePath, 333);
}

/* Fills an essence with the default emission values. */
void x1_InitRgParticleEffectEssence(RgParticleEffectEssence *essence) {
    if (essence == 0) {
        x1_assert_prog(x1_particleEffectAssertEssenceNotNil, x1_particleEffectSourcePath, 339);
    }
    essence->textureName[0] = '\0';
    essence->particleCount = 32;
    x1_XrgClearVector(essence->appearance);
    x1_XrgClearVector(essence->appearanceRate);
    essence->appearance[0] = 0.1f;
    essence->appearance[1] = 1.0f;
    essence->appearanceRate[0] = -0.1f;
    essence->duration = 0.0f;
    essence->appearanceRate[1] = -1.0f;
    essence->interval = 5.0f;
    x1_XrgSetVectorXYZ(essence->unitDirection, 0.0f, 0.0f, 1.0f);
    essence->speed = 6.2831855f;
    essence->life = 0.0f;
    essence->shotLife = 5.0f;
    essence->repeat = 0;
    essence->resist = 0.0f;
}

/* Copies an essence into a slot-sized buffer, clearing the rest of the slot first. */
void x1_RgParticleEffectEssenceSerialize(RgParticleEffectEssence *essence, void *destination) {

    if (essence == 0) {
        x1_assert_prog(x1_particleEffectAssertEssenceNotNil, x1_particleEffectSourcePath, 365);
    }
    memset(destination, 0, RG_PARTICLE_ESSENCE_SLOT_SIZE);
    memcpy(destination, essence, sizeof(*essence));
}

void x1_RgParticleEffectEssenceResume(RgParticleEffectEssence *essence, RgParticleEffectEssence *source) {
    if (essence == 0) {
        x1_assert_prog(x1_particleEffectAssertEssenceNotNil, x1_particleEffectSourcePath, 375);
    }
    *essence = *source;
}

void x1_RgParticleEffectSetShootLocal(RgParticleEffect *effect, RgMatrix local) {
    unsigned int i;

    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 408);
    }
    for (i = 0; i < effect->shootCount; i++) {
        x1_XrgCopyMatrix(effect->shots[i].shoot.localMatrix, local);
    }
}

void x1_RgParticleEffectSetShootInertia(RgParticleEffect *effect, RgVector inertia) {
    unsigned int i;

    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 421);
    }
    for (i = 0; i < effect->shootCount; i++) {
        x1_XrgCopyVector(effect->shots[i].shoot.inertia, inertia);
    }
}

void x1_RgParticleEffectStopShoot(RgParticleEffect *effect) {
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 432);
    }
    effect->shootActive = 0;
}

void x1_RgParticleEffectStopAlive(RgParticleEffect *effect, float time) {
    unsigned int count;
    unsigned int i;

    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 441);
    }
    count = effect->shootCount;
    effect->shootActive = 0;
    for (i = 0; i < count; i++) {
        effect->shots[i].life = time;
    }
}

void x1_RgParticleEffectSetActive(RgParticleEffect *effect, int active) {
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 453);
    }
    if (!(effect->state & RG_PARTICLE_EFFECT_STATE_LOCKED)) {
        if (active) {
            effect->state |= RG_PARTICLE_EFFECT_STATE_ACTIVE;
        } else {
            effect->state &= ~RG_PARTICLE_EFFECT_STATE_ACTIVE;
        }
    }
}

void x1_InitRgParticleEffectControlData(RgParticleEffectControlData *pData) {
    if (pData == 0) {
        x1_assert_prog(x1_particleEffectAssertDataNotNil, x1_particleEffectSourcePath, 466);
    }
    pData->timer[0] = RG_PARTICLE_TIMER_OFF;
    pData->timer[1] = RG_PARTICLE_TIMER_OFF;
    pData->timer[2] = RG_PARTICLE_TIMER_OFF;
    pData->flags = 0;
    pData->counter = 0;
}

void x1_RgParticleEffectSetControlData(RgParticleEffect *effect, RgParticleEffectControlData *pSrc) {
    float value0;
    RgParticleEffectControlData *dst;
    int counter;
    int flags;
    float value1;
    float value2;

    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 479);
    }
    if (pSrc == 0) {
        x1_assert_prog(x1_particleEffectAssertSourceNotNil, x1_particleEffectSourcePath, 480);
    }
    value0 = pSrc->timer[0];
    dst = &effect->controlData;
    counter = pSrc->counter;
    dst->timer[0] = value0;
    flags = pSrc->flags;
    value1 = pSrc->timer[1];
    dst->timer[1] = value1;
    value2 = pSrc->timer[2];
    dst->counter = counter;
    dst->flags = flags;
    dst->timer[2] = value2;
}

/* Returns nonzero when the effect is not locked and every shot still has life left. */
int x1_RgParticleEffectIsAlive(RgParticleEffect *effect) {
    unsigned int alive;
    unsigned int i;
    RgParticleShot *shot;

    alive = 0;
    if (effect->state & RG_PARTICLE_EFFECT_STATE_LOCKED) {
        return 0;
    }
    for (i = 0; i < effect->shootCount; i++) {
        shot = &effect->shots[i];
        if (shot->life > 0.0f) {
            alive++;
        }
    }
    return alive >= effect->shootCount;
}

int x1_RgParticleEffectIsActive(RgParticleEffect *effect) {
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 515);
    }
    return (effect->state & (RG_PARTICLE_EFFECT_STATE_ACTIVE | RG_PARTICLE_EFFECT_STATE_LOCKED)) ==
           RG_PARTICLE_EFFECT_STATE_ACTIVE;
}

/* Counts a running timer down by dt. Returns 0 when it expires, 1 while it runs, 2 when it is not running. */
static int _decr_timer(float *timer, float dt) {
    float updated;
    int status;

    status = 2;
    if (*timer > 0.0f) {
        updated = *timer - dt;
        status = 1;
        *timer = updated;
        if (updated <= 0.0f) {
            return 0;
        }
        return status;
    }
    return status;
}

/*
 * Applies the timers, then advances every shot by deltaTime. Shots emit while they are
 * alive, and repeating shots restart when their life ends.
 */
void x1_RgParticleEffectPassTime(RgParticleEffect *effect, float deltaTime) {
    XrgParticleDriver *driver;
    RgParticleShot *shot;
    unsigned int i;
    int startTimer;
    int shootTimer;
    int aliveTimer;

    driver = x1_InstanceOfXrgParticleDriver();
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 549);
    }
    startTimer = _decr_timer(&effect->controlData.timer[0], deltaTime);
    shootTimer = _decr_timer(&effect->controlData.timer[1], deltaTime);
    aliveTimer = _decr_timer(&effect->controlData.timer[2], deltaTime);
    if (startTimer == 0) {
        effect->state |= RG_PARTICLE_EFFECT_STATE_ACTIVE;
    }
    if (shootTimer == 0) {
        x1_RgParticleEffectStopShoot(effect);
    }
    if (aliveTimer == 0) {
        effect->state = (effect->state | RG_PARTICLE_EFFECT_STATE_LOCKED) & ~RG_PARTICLE_EFFECT_STATE_ACTIVE;
    }
    if (effect->particles == 0) {
        return;
    }
    if (!(effect->state & RG_PARTICLE_EFFECT_STATE_ACTIVE)) {
        return;
    }
    /* Each shot emits while alive and passes its particles to the driver's calc queue. */
    for (i = 0; i < effect->shootCount; i++) {
        shot = &effect->shots[i];
        shot->life -= deltaTime;
        if (shot->started == 0) {
            _ShootParticles(shot, 0.0f, 1);
            shot->started = 1;
        }
        if (shot->life >= 0.0f) {
            if (effect->shootActive != 0) {
                _ShootParticles(shot, deltaTime, 0);
            }
            x1_XrgParticleDriverPassTimeReq(driver, shot->particles, shot->particleCount, shot->resist);
        } else if (shot->flags & RG_PARTICLE_SHOT_REPEAT) {
            shot->life = shot->lifeMax;
            _ReInitShoot(&shot->shoot);
            _ShootParticles(shot, 0.0f, 1);
        }
    }
    x1_XrgParticleDriverPassTime(driver, deltaTime);
}

/* Queues the display request of every living shot while the effect is active. */
void x1_RgParticleEffectDisp(RgParticleEffect *effect) {
    XrgParticleDriver *driver;
    unsigned int i;
    RgParticleShot *shot;

    driver = x1_InstanceOfXrgParticleDriver();
    if (effect == 0) {
        x1_assert_prog(x1_particleEffectAssertEffectNotNil, x1_particleEffectSourcePath, 616);
    }
    if ((effect->particles != 0) && (effect->state & RG_PARTICLE_EFFECT_STATE_ACTIVE)) {
        for (i = 0; i < effect->shootCount; i++) {
            shot = &effect->shots[i];
            if (shot->life >= 0.0f) {
                x1_XrgParticleDriverDispReq(driver, shot->particles, shot->particleCount, shot->pic);
            }
        }
    }
}

static void _DestructPtclChar(RgChar *character) {
    RgParticleChar *pChar = (RgParticleChar *)character;

    if (pChar == 0) {
        x1_assert_prog(x1_particleEffectAssertCharNotNil, x1_particleEffectSourcePath, 652);
    }
    if (pChar->effect != 0) {
        x1_DisposeRgParticleEffect(pChar->effect);
    }
    pChar->effect = 0;
}

/* Advances the effect and frees the character unless the effect is still alive and active. */
static void _PassTimePtclChar(RgChar *character, float deltaTime) {
    RgParticleChar *pChar = (RgParticleChar *)character;

    int alive;

    alive = 0;
    if (pChar == 0) {
        x1_assert_prog(x1_particleEffectAssertCharNotNil, x1_particleEffectSourcePath, 663);
    }
    if (pChar->effect != 0) {
        x1_RgParticleEffectPassTime(pChar->effect, deltaTime);
        if (x1_RgParticleEffectIsAlive(pChar->effect) != 0) {
            alive = x1_RgParticleEffectIsActive(pChar->effect) != 0;
        }
    }
    if (alive != 0) {
        return;
    }
    x1_RgCharFree(&pChar->base);
}

static void _InitPtclChar(RgParticleChar *pChar, RgParticleEffect *effect);

static void _DispPtclChar(RgChar *character) {
    RgParticleChar *pChar = (RgParticleChar *)character;

    if (pChar == 0) {
        x1_assert_prog(x1_particleEffectAssertCharNotNil, x1_particleEffectSourcePath, 677);
    }
    if (pChar->effect != 0) {
        x1_RgParticleEffectDisp(pChar->effect);
    }
}

static void _InitPtclChar(RgParticleChar *pChar, RgParticleEffect *effect) {
    if (pChar == 0) {
        x1_assert_prog(x1_particleEffectAssertCharNotNil, x1_particleEffectSourcePath, 687);
    }
    x1_RgCharDestructMethod(&pChar->base, _DestructPtclChar);
    x1_RgCharPassTimeMethod(&pChar->base, _PassTimePtclChar);
    x1_RgCharDispMethod(&pChar->base, _DispPtclChar);
    pChar->effect = effect;
}

/* Wraps effect in a new particle character, which then owns it. */
void x1_CreateRgParticleEffectChar(RgParticleEffect *effect) {
    _InitPtclChar((RgParticleChar *)x1_RgCharAlloc(sizeof(RgParticleChar), 4), effect);
}
