#ifndef INCLUDE_MAIN_MENU_DRAW_H
#define INCLUDE_MAIN_MENU_DRAW_H

#include "shared.h"
#include "main/xgl_tick.h"
#include "main/cursor_buffer.h"
#include "main/pt_member.h"

/* The menu and text drawing of src/main/menu_draw.c. */

/* One item of a MenuBlock (MenuBlock.items[], 0x40 bytes); menuResetItem empties it. member is
   the index into ptState.slots, or ptState.roster with MENU_ITEM_ROSTER, -1 when empty.
   menuDrawPartyPanel draws the item as a panel: position.current_pair is its x and y,
   highlight.current_pair.x its opacity and highlight.current_pair.y the fade of its selection
   frame (0 none, else a fraction of 128). menuRefreshItems sets the highlight targets: x 0x80 when
   the item is lit, y 0x80 when it is selected. */
typedef struct MenuItem {
    int member;
    struct FontTrack position;  /* 0x04 */
    struct FontTrack highlight; /* 0x20 */
    unsigned int flags;         /* 0x3C: MenuItemFlag */
} MenuItem;

/* MenuItem.flags. */
enum MenuItemFlag {
    MENU_ITEM_SELECTED = 0x1,  /* highlight y target 0x80 */
    MENU_ITEM_ALT_FRAME = 0x4, /* draws the 0x121/0x115 frame pair instead of 0x120/0x114 */
    MENU_ITEM_DISABLED = 0x8,
    MENU_ITEM_MARK_B = 0x10,   /* mark 0x13F instead of 0x13E */
    MENU_ITEM_ROSTER = 0x100,  /* member indexes ptState.roster */
    MENU_ITEM_MARK_A = 0x200,  /* mark 0x13D */
    MENU_ITEM_VALUES = 0x400,  /* layout 4 shows the class and skill points instead of HP and EP */
    MENU_ITEM_TALL = 0x10000,  /* tall variant of layouts 5 to 7 */
    MENU_ITEM_LABEL = 0x100000 /* with MENU_ITEM_MARK_A: the empty slot adds the 0x158/0x159
                                  marks and the "Canaan" label */
};

/* A cursor menu (mainMenuBlock and itemMenuBlock of menu_scene.c, 0x3E8 bytes). Partial layout: only the
 * fields the menu code touches.
 * The object starts with its own position track (the origin its items are drawn from), then the
 * cursor frame tracks (0 position, 1 and 2 size, 3 glow) and up to 13 items (MenuItem). cursor is the
 * selected index, wrapped modulo item_count; prev_cursor is the
 * one before it. layout selects the party-panel grid shape menuPlaceItemCursor jumps on
 * (menuDrawPartyPanel's layout argument); prev_layout is the one before it.
 * flags: 0x1 cursor glow, 0x2 hidden, 0x4 locks the cursor, 0x10000 the full 13-item grid (menuResetItems). */
typedef struct MenuBlock {
    struct FontTrack position;
    struct FontTrack tracks[4];
    MenuItem items[13];
    union {
        int cursor;
        unsigned char cursorByte; /* the low byte as menuSceneDrawOverlays reads it (a union access, alias set 0) */
    };
    int prev_cursor;
    int reset_word; /* only written, to 0, by menuResetItems */
    int item_count;
    int layout;
    int prev_layout;
    int flags;
} MenuBlock;

/* A message being typed out in a window. msgRangeSetText stores the escape-coded text and counts its
 * visible glyphs into glyph_count; msgRangeDrawRevealed advances reveal_pos (starts at -8, a short lead-in)
 * and drawn (the token count its draw loop reaches) toward glyph_count as well. */
typedef struct MsgRange {
    unsigned char *text;
    int glyph_count;
    int reveal_pos;
    int drawn;
} MsgRange;

/* Text: segments, glyph strings, titles and numbers. */
void x2_textColorDefaultSet(void);
void x2_textDrawSegment(int x, int y, const char *text, int flags);
int x2_textDrawLines(int x, int y, unsigned char *text, int flags);
void x2_textDrawGlyphString(int x, int y, const unsigned char *text, unsigned long long colour);
void x2_textDrawShadow(int x, int y, const unsigned char *text, unsigned long long colour);
void x2_textDrawStringAlt(int x, int y, const unsigned char *text, u64 colour);
void x2_textDrawShadowAlt(int x, int y, const unsigned char *text, unsigned long long colour);
void x2_textDrawTitle(int windowLayer, int x, int y, const unsigned char *text);
char *x2_textFormatDecimal(int value, int digits, int zeroPad);
void x2_textDrawDecimal(int x, int y, int value, int digits, u64 colour);
void x2_textDrawDecimalAlt(int x, int y, int value, int digits, u64 colour);
void x2_textDrawDecimalZero(int x, int y, int value, int digits, u64 colour);
void x2_textDrawDecimalShadow(int x, int y, int value, int digits, unsigned long long color);
void x2_textDrawDecimalAltShadow(int x, int y, int value, int digits, u64 colour);
void x2_textDrawDecimalShadowZero(int x, int y, int value, int digits, u64 colour);
void x2_textDrawSignedDecimalShadow(int x, int y, int value, int digits, u64 colour);
void x2_textDrawDigits(int x, int y, int value, int digits);
void x2_textDrawDigitsZero(int x, int y, int value, int digits);
void x2_textDrawDigitsPair(int x, int y, int leftValue, int rightValue, int digits);
void x2_textDrawDigitsWide(int x, int y, int value, int digits);
void x2_textDrawDigitsWideAlt(int x, int y, int value, int count);

/* Sprite cells and cell-built marks. */
void x2_menuDrawCell(int cell, int x, int y, int flags);
void x2_menuDrawCellSized(int cell, int x, int y, int width, int height, int flags);
void x2_menuDrawCompareMark(int x, int y, int index, u64 colour);

/* Panels and frames. */
void x2_panelDrawNineSlice(const int *kinds, int x, int y, int width, int height);
void x2_panelDrawNineSliceDepth(const int *kinds, int x, int y, int width, int height);
void x2_panelDrawNineSliceFlipCorner(const int *kinds, int x, int y, int width, int height);
void x2_panelDrawNineSliceNormalBlend(const int *kinds, int x, int y, int width, int height);
void x2_menuDrawTabFrame(int x, int y, int width, int height);
void x2_menuDrawBadge(int x, int y);
void x2_menuDrawListFrame(int x, int y, int width, int height);
void x2_menuDrawOutlineWindow(int x, int y, int width, int height);
void x2_menuDrawTitledFrame(int x, int y, int width, int height, const char *text);
void x2_menuDrawTitledFrameBlue(int x, int y, int width, int height, const char *text);
void x2_menuDrawTitledFrameRed(int x, int y, int width, int height, const char *text);
void x2_menuDrawFixedFrame(int x, int y);
void x2_menuDrawThreePieceBar(int x, int y, int width);
void x2_menuDrawBorder(int x, int y, int width, int height, unsigned long long color);
void x2_menuDrawPanelFrame(int x, int y, int width, int height, unsigned long long color);
void x2_menuDrawPanelFrameWide(int x, int y, int width, int height, unsigned long long color);
void x2_menuDrawPanelFrameAlt(int x, int y, int width, int height, unsigned long long color);
void x2_menuDrawPanelFrameWideAlt(int x, int y, int width, int height, unsigned long long color);
void x2_menuDrawPanel(int x, int y, int width, int height, unsigned long long color);
void x2_menuDrawPanelWide(int x, int y, int width, int height, unsigned long long color);
void x2_menuDrawWindowFrame(int x, int y, int width, int height);
void x2_menuDrawShortOutlineFrame(int x, int y, int width, int height);
void x2_menuDrawOutlineFrame(int x, int y, int width, int height);
void x2_menuDrawSplitFrame(int x, int y, int width, int height, int split);
void x2_menuDrawTitledWindow(int x, int y, int width, int height, char *title);
void x2_menuDrawScrollFrame(int count);

/* Icons, cursor and page controls. */
void x2_menuDrawIndexedIcon(int x, int y, int index);
void x2_menuDrawIndexedIconMarked(int x, int y, int icon);
void x2_menuDrawLitIcon(int x, int y, int icon);
void x2_menuDrawLitIconWide(int x, int y, int icon);
void x2_menuDrawDimIcon(int x, int y, int icon);
void x2_menuDrawLitIconMarked(int x, int y, int icon);
void x2_menuPlaceCursor(int x, int y, int width, int blink);
void x2_menuDrawCursor(void);
void x2_menuDrawSelectArrows(int x, int width, int y);
void x2_menuDrawPageTabs(int x, int y, int selected);
void x2_menuDrawPageCells(int x, int y, int selected, int count, int wideCellLimit);
void x2_menuDrawListWindow(int x, int y, int layer, int count);
void x2_menuDrawFrontMemberIcons(int x, int y, int record);
void x2_menuDrawCharInfo(int x, int y, int group, int slot, int mode);

/* Item, command and license windows. */
void x2_menuDrawItemList(int x, int y, ListCursor *cursor);
void x2_menuDrawItemListDetail(int x, int y, ListCursor *cursor);
int x2_menuMemberHasEntry(PartyMember *member, unsigned char item);
void x2_menuDrawPlainItemList(int x, int y, ListCursor *cursor);
void x2_menuDrawMemberItemList(int x, int y, ListCursor *cursor, unsigned char *items);
void x2_menuDrawStatCompare(int x, int y, int value, int compare);
void x2_menuDrawCharStats(int x, int y, PartyMember *member, int item, int slot);
void x2_menuDrawEquipPanel(int x, int y, ListCursor *cursor, unsigned char *items, unsigned char rowCount);
void x2_menuDrawItemCategory(int x, int y, ListCursor *cursor, unsigned char *items, int mask);
void x2_menuDrawKindIcon(int x, int y, int index);
void x2_menuDrawAttackCommand(int x, int y, ListCursor *cursor, int member);
void x2_menuDrawSpecialAttack(int x, int y, ListCursor *cursor, int member, unsigned short mode);
void x2_menuDrawCommandInfo(int x, int y, ListCursor *cursor, int member);
void x2_menuDrawPartnerInfo(int x, int y, ListCursor *cursor, int member, unsigned short mode);
void x2_menuDrawCommandDetail(int x, int y, ListCursor *cursor, int member);
void x2_menuDrawCopilotInfo(int x, int y, ListCursor *cursor, int member, unsigned short mode);
void x2_menuDrawClassInfo(int x, int y);
void x2_menuDrawSkillBoard(int x, int y, ListCursor *groupCursor, ListCursor *slotCursor, ListCursor *subCursor, int mode,
                        int mask);
void x2_menuDrawConfig(int x, int y, ListCursor *cursor, unsigned char *items);
void x2_menuDrawControllerConfig(void);
void x2_menuDrawPlayTime(int x, int y);

/* Party panels and the cursor menu (MenuBlock). */
void x2_menuResetItem(MenuItem *item);
PartyMember *x2_menuItemMemberEntry(MenuItem *item);
void x2_menuDrawStatIcon(int kind, int x, int y, u64 colour);
void x2_menuDrawLevel(int x, int y, int level);
void x2_menuHpColours(int hp, int maxHp, u64 *shadowColour, u64 *faceColour);
void x2_menuDrawHp(int x, int y, int hp, int maxHp);
void x2_menuDrawEp(int x, int y, int ep, int maxEp);
void x2_menuDrawHpWide(int x, int y, int hp, int maxHp);
void x2_menuDrawEpWide(int x, int y, int ep, int maxEp);
void x2_menuDrawLevelShadow(int x, int y, int level);
void x2_menuDrawHpShadow(int x, int y, int hp, int maxHp);
void x2_menuDrawEpShadow(int x, int y, int ep, int maxEp);
void x2_menuDrawHpWideShadow(int x, int y, int hp, int maxHp);
void x2_menuDrawEpWideShadow(int x, int y, int ep, int maxEp);
void x2_menuDrawAnimatedBand(int x, int y);
void x2_menuDrawTrackPanel(int command, struct FontTrack *pos, struct FontTrack *size, struct FontTrack *tabs);
void x2_menuDrawPanelHighlight(int x, int y, int kind);
void x2_menuDrawPartyPanel(MenuItem *item, PartyMember *member, int x, int y, int layout);
void x2_menuDrawEmptyPartySlot(MenuItem *item, int x, int y);
void x2_menuResetItems(MenuBlock *object, int full);
void x2_menuPlaceItemCursor(MenuBlock *object, int index);
void x2_menuRefreshItems(MenuBlock *object);
void x2_menuDrawObject(MenuBlock *object);
void x2_menuDrawItems(MenuBlock *object);
void x2_menuSetMode(MenuBlock *object, int layout);
void x2_menuHide(MenuBlock *object, int mode);
void x2_menuSkipDisabled(MenuBlock *object);
void x2_menuMoveCursor(MenuBlock *object, int delta);
void x2_menuSetCursor(MenuBlock *object, int value);
void x2_menuNavigate(MenuBlock *object, int direction);
void x2_menuSetSelected(MenuBlock *object, int selected);
void x2_menuSetValuesMode(MenuBlock *object, int enable);
void x2_menuDrawItemHighlighted(MenuBlock *object, int index);
void x2_menuEnableItems(MenuBlock *object, int enableMask);
void x2_menuResetState(MsgRange *range);

/* Typed-out messages, the yes/no prompt and the countdown. */
void x2_msgRangeSetText(MsgRange *range, unsigned char *text);
void x2_msgRangeReset(MsgRange *range);
int x2_msgRangeDrawIcon(int x, int y, int code, int alpha);
void x2_msgRangeDrawRevealed(MsgRange *range, int x, int y);
int x2_msgRangeIsRevealed(const MsgRange *range);
void x2_msgRangeRevealAll(MsgRange *range);
void x2_msgRangeDraw(MsgRange *range, int x, int y);
void x2_msgBufferAppend(unsigned char *text);
void x2_choiceInit(unsigned char *text, int initialOption);
void x2_choiceSetFirstOptionText(void *text);
void x2_choiceSetSecondOptionText(void *text);
void x2_choiceSetRow(int row);
int x2_choiceUpdate(void);
void x2_choiceDraw(void);
int x2_choiceGetResult(void);
void x2_countdownInit(unsigned char *text, int count);
int x2_countdownTick(void);
void x2_countdownDraw(void);
void x2_textSetCharSpacing(signed char spacing);
void x2_textResetCharSpacing(void);

/* Data of menu_draw.c that other files use. */
extern int x2_menuCardPanelFrame[10];
extern int x2_menuCardSelectedPanelFrame[10];
extern int x2_menuPanelFrame[10];
extern int x2_yg2PathFrameImage[20];
extern int x2_yg2PathFrameBorderImage[10];

#endif /* INCLUDE_MAIN_MENU_DRAW_H */
