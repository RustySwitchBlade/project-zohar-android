/* The place lines of the save screen's slots (x1_MenuSaveMapNameGet, main/menu_1.c), on a table of save
 * places built here in the row layout menu_1.c reads from data\endou\savemap.bin, and the map names of
 * maptbl.c. What is checked:
 *   - a map with a row gives that row's own lines, as in the original: the save and event symbols, the
 *     intermission prompts (maps 1 to 4) and the end prompt (map 10)
 *   - PORT: a map without a row, where a save comes from the automatic save or saves.save_anywhere, gives
 *     the area line of the first row of a map of the same area (the same file name before the number)
 *     and an empty second line, not the first row's lines. Map 46 is MC_ELS01, which maptbl lists among
 *     the Woglinde's maps: it gives the Elsa's area. A full 32-byte area line keeps its terminator, and a
 *     shorter line in the same row later leaves no tail of it
 *   - the prompts' rows lend no area, although maptbl names their numbers MC_TST01 to MC_TST04 and
 *     MC_TST10: the other test maps (5, 11) get two empty lines
 *   - a map of an area without a row, a map without a name, a map past the table and a negative map
 *     number give two empty lines (a negative number does not mean the current map here)
 *   - the lines given for three maps, and for a row and a map without a row of the same area, stay apart:
 *     the slot list keeps the pointers of three panels and draws them again later
 * The area and place texts are made up; the test needs no game data. */
#include "shared.h"
#include "main/game_loop_state.h"
#include "main/menu_1.h"

#include <stdio.h>
#include <string.h>

#undef printf

#define LINE_SIZE 33
#define ROW_COUNT 37 /* the rows the save screen looks through */
#define AREA_32 "area PRO: thirty-two bytes long!"

/* A row of the table, as menu_1.c reads it: two lines and the map number. */
typedef struct SaveMapNameEntry {
    unsigned char names[2][LINE_SIZE];
    short map_id;
    unsigned char unknown[2];
} SaveMapNameEntry;
_Static_assert(sizeof(SaveMapNameEntry) == 70, "a row of savemap.bin is 70 bytes");
_Static_assert(sizeof(AREA_32) == LINE_SIZE, "a line of 32 bytes and its terminator");

/* The table the save screen loads (menu_1.c). */
extern SaveMapNameEntry *x1_save_map_text;

static SaveMapNameEntry table[ROW_COUNT];
static int failures;
#define CHECK(condition)                                                                                               \
    do {                                                                                                               \
        if (!(condition)) {                                                                                            \
            failures++;                                                                                                \
            fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #condition);                              \
        }                                                                                                              \
    } while (0)

static void row(int index, const char *area, const char *place, int map) {
    SaveMapNameEntry *r = &table[index];
    memset(r, 0, sizeof(*r));
    strncpy((char *)r->names[0], area, LINE_SIZE - 1);
    strncpy((char *)r->names[1], place, LINE_SIZE - 1);
    r->map_id = (short)map;
}

/* The two lines as the slot list reads them: the second one 33 bytes after the first. */
static int lines_are(const unsigned char *name, const char *area, const char *place) {
    return name && strcmp((const char *)name, area) == 0 && strcmp((const char *)name + LINE_SIZE, place) == 0;
}

int main(void) {
    const unsigned char *durandal, *gnosis, *kukai, *kukai_row;
    int i;

    /* Rows like the game's table: the area of a row's map, its own room. */
    row(0, "area VOK", "room 16", 16);   /* MC_VOK01 */
    row(1, "area VOK", "room 20", 20);   /* MC_VOK05 */
    row(2, "area SIM", "room 40", 40);   /* MC_VOK25, a VOK map with an area line of its own */
    row(3, "area ELS", "room 101", 101); /* MC_ELS02 */
    row(4, "area DYU", "room 803", 803); /* MC_DYU04 */
    row(5, "area KUK", "room 1304", 1304);
    row(6, "area GNU", "room 1700", 1700);
    row(7, "area KAS", "room 1217", 1217);
    row(8, "prompt 3", "escape", 3); /* the intermission and end prompts: MC_TST maps by number */
    row(9, "prompt 1", "rescue", 1);
    row(10, "prompt 2", "dock", 2);
    row(11, "prompt 4", "respite", 4);
    row(12, "prompt 10", "end", 10);
    row(13, AREA_32, "room 1100", 1100); /* MC_PRO01, an area line that fills its 32 bytes */
    for (i = 14; i < ROW_COUNT; i++)
        row(i, "area KUK", "room 1317", 1317); /* MC_KUK05B */
    x1_save_map_text = table;
    /* The current map, which a negative map number must not stand for. */
    x1_GameLoopState.map_number = 1309;

    /* A row: its own lines, the row itself. */
    CHECK(x1_MenuSaveMapNameGet(16) == table[0].names[0]);
    CHECK(x1_MenuSaveMapNameGet(40) == table[2].names[0]);
    CHECK(x1_MenuSaveMapNameGet(1304) == table[5].names[0]);
    CHECK(x1_MenuSaveMapNameGet(1317) == table[14].names[0]);
    CHECK(x1_MenuSaveMapNameGet(3) == table[8].names[0]);
    CHECK(x1_MenuSaveMapNameGet(1) == table[9].names[0]);
    CHECK(x1_MenuSaveMapNameGet(10) == table[12].names[0]);
    CHECK(lines_are(x1_MenuSaveMapNameGet(1304), "area KUK", "room 1304"));

    /* No row: the area of the map's file name, no room (was "area VOK", "room 16", the first row). */
    CHECK(lines_are(x1_MenuSaveMapNameGet(1309), "area KUK", "")); /* MC_KUK10 */
    CHECK(lines_are(x1_MenuSaveMapNameGet(1322), "area KUK", "")); /* MC_KUK10B */
    CHECK(lines_are(x1_MenuSaveMapNameGet(123), "area ELS", ""));  /* MC_ELS13B */
    CHECK(lines_are(x1_MenuSaveMapNameGet(46), "area ELS", ""));   /* MC_ELS01, in the Woglinde's group */
    CHECK(lines_are(x1_MenuSaveMapNameGet(41), "area VOK", ""));   /* MC_VOK26: the first VOK row's area */
    CHECK(lines_are(x1_MenuSaveMapNameGet(818), "area DYU", ""));  /* MC_DYU04B */
    CHECK(lines_are(x1_MenuSaveMapNameGet(1240), "area KAS", "")); /* MC_KAS41 */
    /* A full area line keeps its terminator; a shorter one in the same row then leaves no tail. */
    CHECK(lines_are(x1_MenuSaveMapNameGet(1104), AREA_32, "")); /* MC_PRO05 */
    row(13, "area PRO", "room 1100", 1100);
    CHECK(lines_are(x1_MenuSaveMapNameGet(1104), "area PRO", ""));

    /* The prompts' rows lend no area to the test maps of their names: nothing. */
    CHECK(lines_are(x1_MenuSaveMapNameGet(5), "", ""));  /* MC_TST05 */
    CHECK(lines_are(x1_MenuSaveMapNameGet(11), "", "")); /* MC_TST11 */

    /* No row of the area, no name, no map: nothing. */
    CHECK(lines_are(x1_MenuSaveMapNameGet(701), "", ""));  /* MC_EVE02 */
    CHECK(lines_are(x1_MenuSaveMapNameGet(1801), "", "")); /* MC_UDO02 */
    CHECK(lines_are(x1_MenuSaveMapNameGet(15), "", ""));   /* MC_BTL01 */
    CHECK(lines_are(x1_MenuSaveMapNameGet(1602), "", "")); /* a group entry without a name */
    CHECK(lines_are(x1_MenuSaveMapNameGet(250), "", ""));  /* group 2 has no maps */
    CHECK(lines_are(x1_MenuSaveMapNameGet(5000), "", ""));
    CHECK(lines_are(x1_MenuSaveMapNameGet(-1), "", ""));

    /* Three panels' pointers keep their own lines. */
    durandal = x1_MenuSaveMapNameGet(804);
    gnosis = x1_MenuSaveMapNameGet(1710);
    kukai = x1_MenuSaveMapNameGet(1309);
    CHECK(lines_are(durandal, "area DYU", ""));
    CHECK(lines_are(gnosis, "area GNU", ""));
    CHECK(lines_are(kukai, "area KUK", ""));

    /* A row and a map without a row of the same area at once: each keeps its own lines. */
    kukai_row = x1_MenuSaveMapNameGet(1304);
    kukai = x1_MenuSaveMapNameGet(1309);
    CHECK(lines_are(kukai_row, "area KUK", "room 1304"));
    CHECK(lines_are(kukai, "area KUK", ""));

    if (failures)
        fprintf(stderr, "%d checks failed\n", failures);
    else
        printf("save places: all checks passed\n");
    return failures ? 1 : 0;
}
