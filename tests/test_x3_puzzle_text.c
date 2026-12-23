/* Episode III: the glyph records of a text of the puzzle game, also with characters its glyph set does not have. */
#include "ov04/hud.h"
#include "ov04/placed_record.h"
#include "ztest.h"

#include <string.h>

enum { TEXT_SIZE = 16, KIND_UNUSED = -2, GLYPH_WIDTH = 16 };

static PlacedRecord records[PLACED_RECORD_COUNT + 2];

static void show_at(const char *source, int first) {
    char text[TEXT_SIZE];
    int i;

    strcpy(text, source);
    for (i = 0; i < PLACED_RECORD_COUNT + 2; i++) {
        records[i].kind = KIND_UNUSED;
    }
    x3_recordTextShow(text, first, 100, 50, GLYPH_WIDTH, 1.0f, 0, -1);
}

static void show(const char *source) {
    show_at(source, 0);
}

int main(void) {
    x3_gPlacedRecordTable = records;

    /* A space takes no record and one width. */
    show("A B");
    ZTEST_CHECK_EQ(records[0].kind, 'A' - 55);
    ZTEST_CHECK_EQ(records[1].kind, 'B' - 55);
    ZTEST_CHECK_EQ((int)records[1].targetX, 100 + 2 * GLYPH_WIDTH);
    ZTEST_CHECK_EQ(records[2].kind, KIND_UNUSED);

    /* A small letter takes the sprite of its capital. */
    show("az");
    ZTEST_CHECK_EQ(records[0].kind, 'A' - 55);
    ZTEST_CHECK_EQ(records[1].kind, 'Z' - 55);

    /* A letter with an accent and a comma have no sprite: the text goes on behind them. */
    show("A\xC9,1");
    ZTEST_CHECK_EQ(records[0].kind, 'A' - 55);
    ZTEST_CHECK_EQ(records[1].kind, 36 + 1);
    ZTEST_CHECK_EQ((int)records[1].targetX, 100 + 3 * GLYPH_WIDTH);
    ZTEST_CHECK_EQ(records[2].kind, KIND_UNUSED);

    /* A text longer than the records left ends with the last one. */
    show_at("ABC", PLACED_RECORD_COUNT - 2);
    ZTEST_CHECK_EQ(records[PLACED_RECORD_COUNT - 1].kind, 'B' - 55);
    ZTEST_CHECK_EQ(records[PLACED_RECORD_COUNT].kind, KIND_UNUSED);

    ZTEST_END();
}
