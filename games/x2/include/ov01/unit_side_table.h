#ifndef INCLUDE_OV01_UNIT_SIDE_TABLE_H
#define INCLUDE_OV01_UNIT_SIDE_TABLE_H

/* Functions of src/ov01/unit_side_table.c that other files call. */

struct BattleUnit;
struct MonsSlot;

/* Claims the first free unit slot and returns its unit object, or 0 when all nine slots are claimed. */
struct BattleUnit *x2_unitSideClaim(void);
void x2_monsSlotRecordRelease(struct MonsSlot *slot);
void x2_unitSideClearAll(void);
void x2_unitSideRunDraw(void);
void x2_unitSideRunUpdate(void);

#endif /* INCLUDE_OV01_UNIT_SIDE_TABLE_H */
