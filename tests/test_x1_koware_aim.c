/* The height range in which the player can aim at a breakable map part (main/init_uwamono_sys.c,
 * x1_AimHeightCheck): the original's 0.3, and the wider range of a part after a save that was made
 * away from a save point was loaded. Needs no game data. */
#include "common.h"
#include "main/exm_2.h"
#include "main/game_loop_state.h"
#include "main/init_uwamono_sys.h"

#include <stdio.h>

#undef printf

extern MapUnitRecord x1_MapUnit[MAP_UNIT_COUNT];
extern Actor x1_actor[];

int x1_AimHeightCheck(MapUnitRecord *unit);

static int failures;

#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            printf("FAILED line %d: %s\n", __LINE__, #condition);                                                      \
        }                                                                                                              \
    } while (0)

/* Whether a unit of the type is in the range of a player who stands this much below it. */
static int in_range(int type, float below) {
    x1_MapUnit[0].uwamono.type = (short)type;
    x1_actor[0].position.y = x1_MapUnit[0].position.y - below;
    return x1_AimHeightCheck(&x1_MapUnit[0]);
}

static void place_symbol(int type, unsigned int flags, float x) {
    x1_MapUnit[1].serial = 0;
    x1_MapUnit[1].flags = MAP_UNIT_ACTIVE | flags;
    x1_MapUnit[1].uwamono.type = (short)type;
    x1_MapUnit[1].position.x = x;
}

int main(void) {
    const Vector4 loaded = {5.0f, 0.0f, 0.0f, 1.0f};
    int index;

    for (index = 0; index < MAP_UNIT_COUNT; index++)
        x1_MapUnit[index].serial = -1;
    x1_MapUnit[0].serial = 0;
    x1_MapUnit[0].flags = MAP_UNIT_ACTIVE;
    x1_GameLoopState.controlled_actor = &x1_actor[0];
    x1_GameLoopState.shoot_control = 0xf;

    /* A scene entered in any other way: the original's range. */
    x1_ResetShootSys();
    CHECK(in_range(UWAMONO_TYPE_KOWARE, 0.2f));
    CHECK(!in_range(UWAMONO_TYPE_KOWARE, 0.5f));

    /* A load away from a save point: the wider range, for breakable parts only. */
    x1_KowareLoadedAt(&loaded);
    CHECK(in_range(UWAMONO_TYPE_KOWARE, 0.2f));
    CHECK(in_range(UWAMONO_TYPE_KOWARE, 0.5f));
    CHECK(in_range(UWAMONO_TYPE_KOWARE, -0.5f));
    CHECK(!in_range(UWAMONO_TYPE_KOWARE, 1.5f));
    CHECK(!in_range(UWAMONO_TYPE_TRAP, 0.5f));

    /* A load at a save or event symbol, as on the console: the original's range. */
    place_symbol(UWAMONO_TYPE_SAVE_SYMBOL, MAP_UNIT_SAVE_SYMBOL, 5.5f);
    CHECK(!in_range(UWAMONO_TYPE_KOWARE, 0.5f));
    place_symbol(UWAMONO_TYPE_EVS_SYMBOL, 0, 5.5f);
    CHECK(!in_range(UWAMONO_TYPE_KOWARE, 0.5f));
    /* A symbol elsewhere in the scene changes nothing. */
    place_symbol(UWAMONO_TYPE_SAVE_SYMBOL, MAP_UNIT_SAVE_SYMBOL, 9.0f);
    CHECK(in_range(UWAMONO_TYPE_KOWARE, 0.5f));

    /* The next scene: the original's range again. */
    x1_ResetShootSys();
    CHECK(!in_range(UWAMONO_TYPE_KOWARE, 0.5f));

    printf("%d failures\n", failures);
    return failures ? 1 : 0;
}
