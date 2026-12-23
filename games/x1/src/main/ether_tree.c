#include "common.h"
#include "main/step_loop.h"
#include "ether_tree.h"
#include "main/xgl_pad.h"
#include "main/chara_record.h"
#include "main/end_print.h"
#include "main/menu_ether.h"
#include "x1_frame.h"
#define ETHER_TREE_NODE_Z 65535.0f

/*
 * Table counts of the arena carved by EtherTreeInit. The original carved fixed byte
 * sizes (system 0x80, objects 0x2300, lines 0x1900, line2 0x140, right panels 0x80,
 * black fade 0x40). The records hold real pointers here, so each table is carved and
 * cleared by the size of its records.
 */
#define ETHER_TREE_OBJECT_COUNT 80
#define ETHER_TREE_LINE_COUNT 16
#define ETHER_TREE_RIGHT_COUNT 2
#define ETHER_TREE_LEARNED_BYTES 16
#define ETHER_TREE_ARENA_ALIGN 16
#define ETHER_TREE_OBJECT_TABLE_SIZE (ETHER_TREE_OBJECT_COUNT * sizeof(EtherTreeObjectData))
#define ETHER_TREE_LINE_TABLE_SIZE (ETHER_TREE_LINE_COUNT * sizeof(EtherTreeLineData))
#define ETHER_TREE_LINE2_TABLE_SIZE sizeof(EtherTreeLine2Data)
#define ETHER_TREE_RIGHT_TABLE_SIZE (ETHER_TREE_RIGHT_COUNT * sizeof(EtherTreeRightData))

/* Object flag bits (EtherTreeObjectData.flags). */
#define ETHER_TREE_OBJECT_CHILD 0x04
#define ETHER_TREE_OBJECT_DIMMED 0x10
#define ETHER_TREE_OBJECT_ROOT 0x20

/* Sprite uv codes of the lamp and the cursor. */
#define ETHER_TREE_UV_LAMP 0x1203
#define ETHER_TREE_UV_CURSOR 0x1204

/* Panel animation modes shared by the right panels, black fade and line2. */
#define ETHER_TREE_MODE_OPEN 1
#define ETHER_TREE_MODE_CLOSE 3
#define ETHER_TREE_FADE_MAX 80

/* MenuWork.state values the tree reacts to (same as the ether menu's). */
#define ETHER_TREE_STATE_EQUIP 0x50
#define ETHER_TREE_STATE_EPTS_LIST 0x70
#define ETHER_TREE_STATE_EPTS_ACTION 0x72
#define ETHER_TREE_STATE_EVOLVE_SLOT 0x74
#define ETHER_TREE_STATE_EVOLVE_CONFIRM 0x76
#define ETHER_TREE_STATE_EVOLVE_DONE 0x78
#define ETHER_TREE_STATE_TRANSFER_TARGET 0x82
#define ETHER_TREE_STATE_TRANSFER_CONFIRM 0x84
#define ETHER_TREE_STATE_TRANSFER_DONE 0x86

/*
 * EtherTreeObject points at a table of 80 tree-object records of 0x70 bytes
 * (EtherTreeObjectSet clears 0x2300 bytes of it; EtherTreeObjectGet matches a
 * 16-bit id at offset 0). EtherTreeObjectP is the fill cursor into that table:
 * EtherTreeObjectWorkGet hands out the current record and advances it by one.
 * No function in this file reads a record, so the record type stays opaque.
 */
typedef struct EtherTreeObjectData EtherTreeObjectData;

typedef struct EtherTreeRibbonPoint {
    short x;
    short y;
    unsigned int depth;
    unsigned char color[4];
} EtherTreeRibbonPoint;

typedef struct EtherTreeLineDrawMethods {
    void (*byChildCount[4])(EtherTreeLineData *line);
} EtherTreeLineDrawMethods;

typedef struct EtherTreeCoordinates {
    float x;
    float y;
} EtherTreeCoordinates;

typedef struct EtherTreeNodeTransform {
    float x;
    float y;
    float z;
    float scale;
} EtherTreeNodeTransform;

/*
 * EtherTreeCenterSet, EtherTreeToCenterSet and EtherTreeCenterMove all read
 * or write this struct through EtherTreeSystem.
 * flags bit 0 gates EtherTreeCenterSet, EtherTreeCenterMove and
 * EtherTreeDraw; EtherTreeCenterSet sets bit 1 and EtherTreeCenterMove
 * tests it before sliding centerX/centerY toward targetCenterX/
 * targetCenterY with subMoveSlide. Bytes that no function in this file
 * writes or reads stay unmodeled.
 */
typedef struct EtherTreeSystemData {
    unsigned char flags;
    /* Bit 0 is set when the E.Pts action window or the evolution result opens and
     * cleared when the Set page or the E.Pts list opens. Nothing reads it. */
    unsigned char panelFlags;
    unsigned short firstDataIndex;
    unsigned char unmodeled_04[0x0c];
    EtherTreeCoordinates center;
    unsigned char unmodeled_18[0x08];
    EtherTreeCoordinates targetCenter;
    unsigned char unmodeled_28[0x08];
    EtherTreeNodeTransform node;
    EtherTreeCoordinates targetNode;
    unsigned char unmodeled_48[0x08];
    EtherTreeObjectData *targetObject;
    EtherTreeObjectData *joutoObjects; /* +0x54 */
    unsigned char unmodeled_058[0x5c - 0x58];
    EtherTreeSprite x1_cursor; /* +0x5c */
    unsigned char *windowTexAddr;
} EtherTreeSystemData;

typedef struct EtherTreeFirstDataEntry {
    unsigned char childIds[3];
    unsigned char unmodeled_03;
} EtherTreeFirstDataEntry;

struct EtherTreeColorTable {
    unsigned char colors[4][4];
};

/*
 * EtherTreeRight is a 2-entry array of "right panel" object-highlight slot
 * records (indexed by index*0x40 in EtherTreeRightSet, so each record is
 * 0x40 bytes). flags bit 0 marks the slot active; every function
 * here is itself gated by EtherTreeSystem->flags bit 0. mode drives a
 * 4-state open/close animation (subEtherTreeRightMain): 0 idle, 1 opening
 * (counter counts up by 8 to 48, then mode becomes 2), 2 held open (counter
 * pinned at 48), 3 closing (counter counts down by 8 to 0, then flags bit 0
 * is cleared and mode returns to 0). object is the EtherTreeObjectGet()
 * record the slot currently tracks (EtherTreeRightSet and
 * EtherTreeRightTargetChange). Bytes that no function in this file writes or
 * reads stay unmodeled.
 */
typedef struct EtherTreeRightData {
    unsigned char flags;
    unsigned char mode;
    unsigned char unmodeled_002[0x10 - 0x2];
    AlignedVector4 position; /* +0x10 */
    EtherTreeObjectData *object;
    short screenX;          /* +0x24 */
    short screenY;          /* +0x26 */
    unsigned int depth;     /* +0x28 */
    unsigned char color[4]; /* +0x2c */
    int counter;
    int height;                   /* +0x34 */
    unsigned char borderColor[4]; /* +0x38 */
    unsigned char unmodeled_3c[4];
} EtherTreeRightData;

/*
 * EtherTreeBlack is the fade-to-black slot: this unit provides the same
 * Set/ModeChange/Main/Draw family for it as for EtherTreeRight. mode drives
 * its animation and counter is the frame timer (EtherTreeBlackModeChange,
 * EtherTreeBlackMain); EtherTreeBlackSet resets both to idle. Bytes that no
 * function in this file writes or reads stay unmodeled.
 */
typedef struct EtherTreeBlackData {
    unsigned char unmodeled_00;
    unsigned char mode;
    short counter;
    EtherTreeRibbonPoint points[5]; /* +0x4 */
} EtherTreeBlackData;

typedef AlignedVector4 EtherTreeLine2Corner;

/* EtherTreeLineColorGet fills the four colour bytes at 0x10. */
typedef struct EtherTreeLine2Vertex {
    float x;
    float y;
    float z;
    unsigned char unmodeled_0c[0x04];
    unsigned char color[0x04];
    unsigned char unmodeled_14[0x0c];
} EtherTreeLine2Vertex;

typedef struct EtherTreeLine2Line {
    EtherTreeLine2Vertex from;
    EtherTreeLine2Vertex to;
} EtherTreeLine2Line;

/*
 * EtherTreeLine2 is the second lower-menu line control block, gated like
 * every function in this file by EtherTreeSystem->flags bit 0.
 * selectedIndex is the index EtherTreeLine2SelectChange last latched;
 * changing it replays EtherTreeLine2ModeChange(0) (close) before
 * EtherTreeLine2ModeChange(1) (open) on the new index. Bytes that no function
 * in this file writes or reads stay unmodeled.
 */
typedef struct EtherTreeLine2Data {
    unsigned char flags;
    unsigned char mode;
    unsigned char counter;
    unsigned char selectionType;
    int selectedIndex;
    unsigned char unmodeled_08[0x08];
    EtherTreeLine2Corner from[3];
    AlignedVector4 to[3];
    EtherTreeObjectData *object;
    unsigned char unmodeled_74[0x0c];
    EtherTreeLine2Line line[3];
} EtherTreeLine2Data;

struct EtherTreeLine2Data;

typedef struct EtherTreeMenuState {
    unsigned char unmodeled_00[3];
    unsigned char state;
    unsigned char unmodeled_04[0x1c];
    unsigned char flags;
    unsigned char unmodeled_21[0x11];
    signed char slotCursor;
    unsigned char unmodeled_33[0x0d];
    signed char chrNo;
    unsigned char unmodeled_41[3];
    signed char etherId;
    signed char slotEther;
    signed char targetChrNo;
    unsigned char unmodeled_47[9];
    int listSelect;
} EtherTreeMenuState;

/* The ether menu's view of MenuWork (menu_ether.c MenuEtherWork), as far as the tree reads it. */
_Static_assert(sizeof(EtherTreeMenuState) <= 0x80, "the view stays inside the 0x80-byte MenuWork");

extern const EtherTreeLineDrawMethods x1_lineDrawHandlers;
extern EtherTreeMenuState x1_MenuWork;
extern XglPadRecord x1_PadData[2];

extern void x1_endSpriteSet(void *sprite, int flags);
extern EtherTreeObjectData *x1_EtherTreeObjectWorkGet(void);

extern EtherTreeObjectData *x1_EtherTreeObjectGet(int id);

extern void x1_subEtherTreeRightMain(EtherTreeRightData *record);
extern void x1_EtherTreeLineColorGet(unsigned char *color, int colorIndex);
extern void x1_subLine2_DrawType_1(EtherTreeLine2Data *line2);

extern void x1_EtherTreeObjectDraw(void);
extern void x1_EtherTreeLineDraw(void);
extern void x1_EtherTreeCursolDraw(void);
extern void x1_EtherTreeRightDraw(void);
extern void x1_EtherTreeBlackDraw(void);
extern unsigned char *x1_WindowTexAddrGet(int index);
/* dataPlChaGet returns the overlay's character record, read here as PlayerRecord. */
extern struct PlCharacter *x1_dataPlChaGet(int characterId);
extern int x1_dataEtherLearnGet(int characterId, int etherId);
extern signed char x1_MenuEtherTypeGet(int etherId);
void x1_subPosSet3(void);
void x1_subJoutoPosSet(void);
void x1_subMoveSlide(float *position, float *target, float rate);
extern int x1_subLine2_OpenType_1(EtherTreeLine2Data *record);
/* The third argument is the selector of dataEtherTecSet, which dataEtherLearnSet does not read. */
extern void x1_dataEtherLearnSet(int characterId, int etherId, int selector);
void x1_subRightDraw(EtherTreeRightData *record);
void x1_EtherTreeLine2ModeChange(int mode);

EtherTreeObjectData *x1_EtherTreeObject = 0;

EtherTreeObjectData *x1_EtherTreeObjectP = 0;

EtherTreeSystemData *x1_EtherTreeSystem = 0;

static EtherTreeFirstDataEntry EtherTreeFirstData[7] = {{{27, 0, 0}, 0}, {{17, 0, 0}, 0}, {{1, 0, 0}, 0},
                                                        {{59, 0, 0}, 0}, {{72, 0, 0}, 0}, {{37, 43, 46}, 0},
                                                        {{49, 57, 0}, 0}};

EtherTreeLineData *x1_EtherTreeLine = 0;

struct EtherTreeLine2Data *x1_EtherTreeLine2 = 0;

struct EtherTreeRightData *x1_EtherTreeRight = 0;

EtherTreeBlackData *x1_EtherTreeBlack = 0;

/* Defined here, not with the data above: moving it before the functions that use it changes the original code or data
 * order. */
const struct EtherTreeColorTable x1_etherTreeLineColorTable __attribute__((aligned(16))) = {
    {{0x00, 0x00, 0x00, 0x00}, {0x40, 0x40, 0x40, 0x60}, {0x80, 0x80, 0x80, 0x80}, {0xa0, 0xa0, 0x40, 0x80}}};

/* Resets the border and fill colours to grey (border alpha 0) and returns the fill colour. */
static inline unsigned char *subRightPalettePrepare(EtherTreeRightData *record) {
    record->borderColor[3] = 0;
    record->borderColor[0] = record->borderColor[1] = record->borderColor[2] = record->color[0] = record->color[1] =
        record->color[2] = 128;
    return record->color;
}

static inline EtherTreeObjectData *subLine2ChildAtIndex(unsigned int selectedIndex, EtherTreeObjectData **children) {
    EtherTreeObjectData **selectedChild = children + selectedIndex;

    return *selectedChild;
}

static inline int subLine2SelectForY(EtherTreeLine2Data *line2, unsigned int *selection) {
    return *selection = line2->selectedIndex;
}

/*
 * Moves line2's second target height to the child and its third segment to the
 * child's position, shifted 28.5 units left, and sets counter to 3.
 */
static inline void subLine2SettleYAtChild(EtherTreeLine2Data *line2, int selectedIndex,
                                          EtherTreeObjectData **children) {
    EtherTreeObjectData *child = subLine2ChildAtIndex(selectedIndex, children);

    line2->to[1].y = child->position.y;
    line2->to[2] = child->position;
    line2->from[2] = line2->to[2];
    line2->from[2].x -= 28.5f;
    line2->to[2].x -= 28.5f;
    line2->counter = 3;
}

void x1_EtherTreeObjectGetClear(void) {
    x1_EtherTreeObjectP = x1_EtherTreeObject;
}

EtherTreeObjectData *x1_EtherTreeObjectWorkGet(void) {
    EtherTreeObjectData *object = x1_EtherTreeObjectP;

    x1_EtherTreeObjectP++;
    return object;
}

/*
 * Returns the EtherTreeFirstData entry selected by firstDataIndex (offset
 * 0x02, u16), which is 1-based.
 */
void *x1_EtherTreeFirstDataGet(void) {
    return &EtherTreeFirstData[x1_EtherTreeSystem->firstDataIndex - 1];
}

EtherTreeObjectData *x1_EtherTreeObjectGet(int id) {
    int i;

    for (i = 0; i < ETHER_TREE_OBJECT_COUNT; i++) {
        if (x1_EtherTreeObject[i].id == id)
            return &x1_EtherTreeObject[i];
    }
    return 0;
}

void x1_EtherTreeLineColorGet(unsigned char *color, int colorIndex) {
    struct EtherTreeColorTable colors = x1_etherTreeLineColorTable;
    int i;

    for (i = 0; i < 4; i++)
        color[i] = colors.colors[colorIndex][i];
}

/*
 * sub2ParentChildSet and subParentChildSet build the tree by id. For up to 3
 * children looked up through MenuEtherDataGet/EtherTreeFirstDataGet, a non-zero
 * id claims the next EtherTreeObjectWorkGet() record (id set, childCount
 * incremented,
 * stored into children[i]) and recurses; a zero id clears children[i].
 * sub2ParentChildSet also sets each child's parent back to itself; the root
 * built by subParentChildSet leaves its own children's parent unset.
 */
void x1_sub2ParentChildSet(EtherTreeObjectData *object) {
    int i;

    object->childCount = 0;
    object->flags |= 4;

    for (i = 0; i < 3; i++) {
        unsigned char id = x1_MenuEtherDataGet(object->id)[i];

        if (id != 0) {
            EtherTreeObjectData *child = x1_EtherTreeObjectWorkGet();

            child->id = id;
            object->children[i] = child;
            child->parent = object;
            object->childCount++;
            x1_sub2ParentChildSet(object->children[i]);
        } else {
            object->children[i] = 0;
        }
    }
}

void x1_subParentChildSet(void) {
    unsigned char *ids = x1_EtherTreeFirstDataGet();
    EtherTreeObjectData *root = x1_EtherTreeObjectWorkGet();
    int i;

    root->childCount = 0;
    root->flags = ETHER_TREE_OBJECT_ROOT;

    for (i = 0; i < 3; i++) {
        unsigned char id = ids[i];

        if (id != 0) {
            EtherTreeObjectData *child = x1_EtherTreeObjectWorkGet();

            child->id = id;
            root->children[i] = child;
            root->childCount++;
            x1_sub2ParentChildSet(child);
        } else {
            root->children[i] = 0;
        }
    }
}

/*
 * Lays out the subtree under object and returns its leaf count. Children sit 57
 * units right of their parent and one unit deeper; each node's y is pushed away
 * from 0 by 36 units per extra leaf below it.
 */
int x1_subPosSet(EtherTreeObjectData *object) {
    int total;
    int i;

    total = 0;
    if (object->childCount == 0) {
        total = 1;
    } else {
        for (i = 0; i < object->childCount; i++) {
            float childX = 57.0f;
            float childDepthStep = 1.0f;
            float twoChildLeft = -36.0f;
            float twoChildRight = 36.0f;
            float threeChildLeft = -72.0f;
            float threeChildRight = 72.0f;
            float childDepth;
            unsigned short childCount;
            EtherTreeObjectData *child = object->children[i];

            childCount = object->childCount;
            child->position.x = childX;
            childDepth = object->position.z;
            child->position.y = 0.0f;
            child->position.z = childDepth + childDepthStep;
            switch (childCount) {
            case 2:
                if (i == 0)
                    child->position.y = twoChildLeft;
                else
                    child->position.y = twoChildRight;
                break;
            case 3:
                if (i == 0)
                    child->position.y = threeChildLeft;
                else if (i == 2)
                    child->position.y = threeChildRight;
                break;
            }

            total += x1_subPosSet(child);
        }
    }

    if (object->position.y < 0.0f)
        object->position.y -= (float)(total - 1) * 36.0f;
    else if (object->position.y > 0.0f)
        object->position.y += (float)(total - 1) * 36.0f;

    if (x1_EtherTreeSystem->firstDataIndex == 6 && (object->flags & ETHER_TREE_OBJECT_ROOT))
        object->children[2]->position.y += 36.0f;

    return total;
}

/* Makes each position absolute by adding the parent's x and y, recursively. */
void x1_subPosSet2(EtherTreeObjectData *object, Vector4 *parentPosition) {
    AlignedVector4 position;
    int i;

    if (object == 0)
        return;

    position = object->position;
    if (parentPosition != 0) {
        position.x += parentPosition->x;
        position.y += parentPosition->y;
    }

    for (i = 0; i < object->childCount; i++)
        x1_subPosSet2(object->children[i], &position);

    object->position = position;
}

/* Sets each node with two or three children to the midpoint of its first and last child's y. */
void x1_subPosSet3(void) {
    float midpointScale = 0.5f;
    EtherTreeObjectData *object = x1_EtherTreeObject;
    int index;

    for (index = 0; index < ETHER_TREE_OBJECT_COUNT; index++) {
        switch (object->childCount) {
        case 2: {
            EtherTreeObjectData *first = object->children[0];
            EtherTreeObjectData *last = object->children[1];

            object->position.y = ((last->position.y - first->position.y) * midpointScale) + first->position.y;
            break;
        }
        case 3: {
            EtherTreeObjectData *first = object->children[0];
            EtherTreeObjectData *last = object->children[2];

            object->position.y = ((last->position.y - first->position.y) * midpointScale) + first->position.y;
            break;
        }
        }
        object++;
    }
}

/* Stores in *y the y of the last node reached by following last children. */
void x1_sub2JoutoYGet(EtherTreeObjectData *object, float *y) {
    if (object->childCount != 0)
        x1_sub2JoutoYGet(object->children[object->childCount - 1], y);
    else
        *y = object->position.y;
}

/*
 * Lays out the jouto objects in a grid of four columns, starting 72 units below
 * the bottom of the tree, and stores the grid's root in joutoObjects.
 */
void x1_subJoutoPosSet(void) {
    unsigned short firstDataIndex = x1_EtherTreeSystem->firstDataIndex;
    EtherTreeNodeTransform *node = &x1_EtherTreeSystem->node;
    float baseX = 57.0f;
    EtherTreeObjectData *root = x1_EtherTreeObjectWorkGet();
    EtherTreeObjectData *object;
    float columnSpacing = baseX;
    float baseY[4];
    int count = 0;
    int id = 1;

    x1_EtherTreeSystem->joutoObjects = root;
    x1_sub2JoutoYGet(x1_EtherTreeObject, baseY);
    object = root;
    baseY[0] += 72.0f;
    do {
        if (firstDataIndex != (unsigned short)x1_MenuEtherWhoCheck(id)) {
            if (X1_OVERLAY_CALL(1, x1_dataEtherLearnGet)(firstDataIndex, id)) {
                int row = count / 4;
                int column = count - row * 4;
                unsigned short objectId = id;

                object->flags |= 8;
                object->id = objectId;
                object->position.x = baseX + column * columnSpacing;
                object->position.y = baseY[0] + row * 72.0f;
                object->position.z = node->z;
                count++;
                object++;
            }
        }
    } while (++id < ETHER_TREE_OBJECT_COUNT);
    root->childCount = count;
}

/* Refreshes an object's set, dimmed and display-type flags from the menu data. Id 0 is skipped. */
void x1_EtherTreeParaSet(EtherTreeObjectData *object) {
    unsigned short firstDataIndex = x1_EtherTreeSystem->firstDataIndex;
    signed char type;

    if (object->id == 0)
        return;

    if (object->flags & 4)
        object->flags |= 8;

    if (x1_MenuEtherSetCheck(firstDataIndex, object->id)) {
        object->isSet = 1;
        object->flags |= 2;
        object->setValue = 8;
    } else {
        object->flags &= ~2;
    }

    if (X1_OVERLAY_CALL(1, x1_dataEtherLearnGet)(firstDataIndex, object->id) != 0) {
        object->flags = (object->flags | 9) & ~ETHER_TREE_OBJECT_DIMMED;
    } else if (object->flags & ETHER_TREE_OBJECT_CHILD) {
        object->flags |= ETHER_TREE_OBJECT_DIMMED;
    }

    type = x1_MenuEtherTypeGet(object->id);
    switch (type) {
    case 0: object->displayType = 0; break;
    case 1:
    case 2: object->displayType = 1; break;
    default: object->displayType = 2; break;
    }
}

/* Collect the active non-root object records into the line table. */
void x1_EtherTreeLineSet(void) {
    EtherTreeLineData *line = x1_EtherTreeLine;
    EtherTreeObjectData *object;
    int count;

    if (!(x1_EtherTreeSystem->flags & 1))
        return;

    object = x1_EtherTreeObject;
    count = ETHER_TREE_OBJECT_COUNT - 1;
    do {
        if ((object->flags & 4) && object->id != 0) {
            line->object = object;
            line++;
        }
        object++;
    } while (--count >= 0);
}

/*
 * Points the tree target at the object with the given id. targetNode takes the
 * object's negated x and y; with mode 1, node takes them too.
 */
void x1_EtherTreeTargetChange(int id, int mode) {
    EtherTreeObjectData *object = x1_EtherTreeObjectGet(id);
    float nodeX;
    float nodeY;

    if (!(x1_EtherTreeSystem->flags & 1))
        return;
    if (object == 0)
        return;

    nodeX = -object->position.x;
    x1_EtherTreeSystem->targetObject = object;
    x1_EtherTreeSystem->targetNode.x = nodeX;
    nodeY = -object->position.y;
    x1_EtherTreeSystem->targetNode.y = nodeY;
    if (mode == 1) {
        x1_EtherTreeSystem->node.x = nodeX;
        x1_EtherTreeSystem->node.y = nodeY;
    }
}

void x1_EtherTreeWorkClear(void) {
    memset(x1_EtherTreeSystem, 0, sizeof(*x1_EtherTreeSystem));
    memset(x1_EtherTreeObject, 0, ETHER_TREE_OBJECT_TABLE_SIZE);
    memset(x1_EtherTreeLine, 0, ETHER_TREE_LINE_TABLE_SIZE);
    memset(x1_EtherTreeLine2, 0, ETHER_TREE_LINE2_TABLE_SIZE);
    memset(x1_EtherTreeRight, 0, ETHER_TREE_RIGHT_TABLE_SIZE);
}

/*
 * Rebuilds the tree for firstDataIndex: clears the object and line tables, then
 * lays out the objects and points the target at the first entry. Returns after
 * the clears, without laying out, when all 16 learned-ether bytes of the
 * character record are zero.
 */
void x1_EtherTreeObjectSet(int firstDataIndex) {
    PlayerRecord *etherData;
    signed char *zeroRun;
    unsigned char *firstDataIds;
    int zeroCount;
    int i;

    memset(x1_EtherTreeObject, 0, ETHER_TREE_OBJECT_TABLE_SIZE);
    memset(x1_EtherTreeLine, 0, ETHER_TREE_LINE_TABLE_SIZE);
    memset(x1_EtherTreeLine2, 0, ETHER_TREE_LINE2_TABLE_SIZE);

    etherData = (PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(firstDataIndex);
    zeroRun = etherData->learnedEther;
    zeroCount = 0;
    if (zeroRun[0] == 0) {
        do {
            zeroCount++;
        } while ((++zeroRun, zeroCount < ETHER_TREE_LEARNED_BYTES && zeroRun[0] == 0));
    }

    if (zeroCount == ETHER_TREE_LEARNED_BYTES)
        return;

    x1_EtherTreeSystem->flags |= 1;
    x1_EtherTreeSystem->firstDataIndex = (unsigned short)firstDataIndex;
    x1_EtherTreeObjectGetClear();
    x1_subParentChildSet();
    x1_subPosSet(x1_EtherTreeObject);
    x1_subPosSet2(x1_EtherTreeObject, 0);
    x1_subPosSet3();
    x1_subJoutoPosSet();
    for (i = 0; i < ETHER_TREE_OBJECT_COUNT; i++)
        x1_EtherTreeParaSet(&x1_EtherTreeObject[i]);
    x1_EtherTreeLineSet();
    firstDataIds = x1_EtherTreeFirstDataGet();
    x1_EtherTreeTargetChange(firstDataIds[0], 1);
    x1_EtherTreeSystem->node.z = ETHER_TREE_NODE_Z;
    x1_EtherTreeSystem->node.scale = 1.0f;
}

/*
 * Moves the centre to (x, y) when the tree is active and every axis in axisMask
 * (bit 0 x, bit 1 y) is not yet at its target. Sets flags bit 1 on success.
 */
void x1_EtherTreeCenterSet(float x, float y, int axisMask) {
    EtherTreeSystemData *system = x1_EtherTreeSystem;

    if ((system->flags & 1) && (!(axisMask & 1) || system->center.x != system->targetCenter.x) &&
        (!(axisMask & 2) || system->center.y != system->targetCenter.y)) {
        system->center.x = x;
        system->center.y = y;
        system->flags |= 2;
    }
}

void x1_EtherTreeToCenterSet(float targetX, float targetY, int unused) {
    x1_EtherTreeSystem->targetCenter.x = targetX;
    x1_EtherTreeSystem->targetCenter.y = targetY;
}

/* Move a floating-point position toward its target without crossing it. */
void x1_subMoveSlide(float *position, float *target, float rate) {
    float difference = *position - *target;

    if (difference == 0.0f)
        return;

    if (*target < *position) {
        *position = *position - (difference * rate + 1.0f);
        if (*position < *target)
            *position = *target;
    } else {
        *position = *position - (difference * rate - 1.0f);
        if (*target < *position)
            *position = *target;
    }
}

/*
 * Slides the centre and the node toward their targets at rate 0.4 per call,
 * once the tree is active and the centre has been set (flags bits 0 and 1).
 */
void x1_EtherTreeCenterMove(void) {
    EtherTreeSystemData *system = x1_EtherTreeSystem;
    float *centerX = &system->center.x;
    float *targetCenterX = &system->targetCenter.x;
    float *targetNodeX;
    float *nodeX;

    nodeX = &system->node.x;
    targetNodeX = &system->targetNode.x;
    if (system->flags & 1) {
        if (system->flags & 2) {
            float rate = 0.4f;

            x1_subMoveSlide(centerX, targetCenterX, rate);
            x1_subMoveSlide(&system->center.y, &system->targetCenter.y, rate);
            x1_subMoveSlide(nodeX, targetNodeX, rate);
            x1_subMoveSlide(&system->node.y, &system->targetNode.y, rate);
        }
    }
}

/* Activates right-panel slot index on the object with the given id and resets its colours. */
void x1_EtherTreeRightSet(int id, int index) {
    EtherTreeRightData *record = &x1_EtherTreeRight[index];
    EtherTreeObjectData *object;
    unsigned char initialAlpha;
    unsigned char enabled = x1_EtherTreeSystem->flags & 1;

    if (!enabled)
        return;
    object = record->object = x1_EtherTreeObjectGet(id);
    if (object == 0)
        return;

    record->mode = 0;
    record->flags |= 1;
    record->counter = 0;
    record->position = object->position;
    initialAlpha = record->color[3] = 32;
    subRightPalettePrepare(record);
    record->height = initialAlpha;
}

/*
 * Requests an animation mode for right-panel slot index. While opening or open,
 * requests 1 and 2 are ignored; while closing, requests 3 and 0 are ignored.
 * An idle slot accepts any mode.
 */
void x1_EtherTreeRightModeChange(int mode, int index) {
    EtherTreeRightData *record = &x1_EtherTreeRight[index];
    unsigned char currentMode;

    if (x1_EtherTreeSystem->flags & 1) {
        if (record->flags & 1) {
            currentMode = record->mode;
            switch (currentMode) {
            case 1:
            case 2:
                if (mode == 1 || mode == 2)
                    break;
                record->mode = mode;
                break;
            case 3:
                if (mode == currentMode)
                    break;
                if (mode == 0)
                    break;
                record->mode = mode;
                break;
            case 0:
                if (currentMode == 0)
                    record->mode = mode;
                break;
            }
        }
    }
}

void x1_EtherTreeRightTargetChange(int id, int index) {
    EtherTreeRightData *record = &x1_EtherTreeRight[index];

    if (!(x1_EtherTreeSystem->flags & 1))
        return;
    if (record->flags & 1) {
        record->object = x1_EtherTreeObjectGet(id);
    }
}

/* Advances one right-panel slot's open/close animation by a frame. */
void x1_subEtherTreeRightMain(EtherTreeRightData *record) {
    if (x1_EtherTreeSystem->flags & 1) {
        if (record->flags & 1) {
            switch (record->mode) {
            case 0: break;
            case 1:
                record->counter += 8;
                if (record->counter < 48)
                    break;
                record->mode = 2;
                /* fall through */
            case 2: record->counter = 48; break;
            case 3:
                record->counter -= 8;
                if (record->counter <= 0) {
                    record->flags &= ~1;
                    record->mode = 0;
                    record->counter = 0;
                }
                break;
            }
        }
    }
}

void x1_EtherTreeRightMain(void) {
    int i;

    if (!(x1_EtherTreeSystem->flags & 1))
        return;

    for (i = 0; i < 2; i++) {
        x1_subEtherTreeRightMain(&x1_EtherTreeRight[i]);
    }
}

/* Eases each shown right-panel slot toward its object by a frame. A pass does this after the slots' counters
 * step, and the draw that follows shows the result. */
static void EtherTreeRightSlide(void) {
    int i;

    if (!(x1_EtherTreeSystem->flags & 1))
        return;
    for (i = 0; i < 2; i++) {
        EtherTreeRightData *record = &x1_EtherTreeRight[i];

        if ((record->flags & 1) && record->mode != 0) {
            x1_subMoveSlide(&record->position.x, &record->object->position.x, 0.2f);
            x1_subMoveSlide(&record->position.y, &record->object->position.y, 0.2f);
        }
    }
}

/* Draws the slot as a circle at the screen position of its place. */
void x1_subRightDraw(EtherTreeRightData *record) {
    EtherTreeSystemData *system = x1_EtherTreeSystem;
    float *positionX = &record->position.x;
    float *positionY = &record->position.y;
    EtherTreeNodeTransform *node;
    EtherTreeCoordinates *center;
    float screenX;
    float screenY;
    float depth;

    node = &system->node;
    center = &system->center;
    screenX = (*positionX + node->x) + center->x;
    screenY = (*positionY + node->y) + center->y;
    depth = node->z + 4.0f;
    record->screenX = (int)(screenX);
    record->screenY = (int)(screenY);
    record->depth = zgs_console_to_uint(depth);
    x1_endPrintExtFunc(0, END_PRINT_CMD_CIRCLE, &record->screenX);
}

void x1_EtherTreeRightDraw(void) {
    int i;

    if (!(x1_EtherTreeSystem->flags & 1))
        return;
    for (i = 0; i < 2; i++) {
        EtherTreeRightData *record = &x1_EtherTreeRight[i];

        if (record->flags & 1) {
            if (record->mode != 0)
                x1_subRightDraw(record);
        }
    }
}

void x1_EtherTreeBlackSet(void) {
    x1_EtherTreeBlack->counter = (x1_EtherTreeBlack->mode = 0);
}

/* Requests an animation mode for the black fade, with the rules of EtherTreeRightModeChange. */
void x1_EtherTreeBlackModeChange(int mode) {
    EtherTreeBlackData *record = x1_EtherTreeBlack;
    unsigned char currentMode;

    if (x1_EtherTreeSystem->flags & 1) {
        currentMode = record->mode;
        switch (currentMode) {
        case 1:
        case 2:
            if (mode == 1 || mode == 2)
                break;
            record->mode = mode;
            break;
        case 3:
            if (mode == currentMode)
                break;
            if (mode == 0)
                break;
            record->mode = mode;
            break;
        case 0:
            if (currentMode == 0)
                record->mode = mode;
            break;
        }
    }
    return;
}

/*
 * Draws the fade as a full-screen ribbon of four corners (512 x 448) at the node
 * depth plus 2, with alpha set to counter and black colour.
 */
void x1_EtherTreeBlackDraw(void) {
    EtherTreeSystemData *system = x1_EtherTreeSystem;
    EtherTreeBlackData *record = x1_EtherTreeBlack;
    EtherTreeRibbonPoint *points = record->points;
    unsigned int depth;

    if (system->flags & 1) {
        if (record->mode != 0) {
            EtherTreeRibbonPoint *lowerLeft = &record->points[1];
            EtherTreeRibbonPoint *upperRight = &record->points[2];
            EtherTreeRibbonPoint *lowerRight = &record->points[3];
            depth = zgs_console_to_uint(system->node.z + 2.0f);
            points[0].x = 0;
            points[0].y = 0;
            points[1].x = 0;
            points[1].y = 448;
            points[2].x = 512;
            points[2].y = 0;
            points[3].x = 512;
            points[3].y = 448;
            points[0].depth = lowerLeft->depth = upperRight->depth = lowerRight->depth = depth;
            points[0].color[2] = points[1].color[2] = points[2].color[2] = points[3].color[2] = 0;
            points[0].color[1] = points[1].color[1] = points[2].color[1] = points[3].color[1] = 0;
            points[0].color[0] = points[1].color[0] = points[2].color[0] = points[3].color[0] = 0;
            points[0].color[3] = points[1].color[3] = points[2].color[3] = points[3].color[3] = record->counter;
            points[4].depth = 0;
            {
                /* PORT: cover the whole widescreen picture rather than only the 4:3 centre. */
                int anchor = x1_frame_anchor();
                x1_frame_anchor_set(ZR_ANCHOR_FILL);
                x1_endPrintExtFunc(0, END_PRINT_CMD_RIBBON, points);
                x1_frame_anchor_set(anchor);
            }
        }
    }
}

/*
 * Steps the fade counter: mode 1 counts up by 8 to ETHER_TREE_FADE_MAX and holds
 * there, mode 3 counts down by 8 to 0 and then goes idle.
 */
void x1_EtherTreeBlackMain(void) {
    EtherTreeBlackData *record = x1_EtherTreeBlack;

    if (x1_EtherTreeSystem->flags & 1) {
        switch (record->mode) {
        case 0: break;
        case 1:
            record->counter += 8;
            if (record->counter < ETHER_TREE_FADE_MAX)
                break;
            record->mode = 2;
            /* fall through */
        case 2: record->counter = ETHER_TREE_FADE_MAX; break;
        case 3:
            record->counter -= 8;
            if (record->counter <= 0) {
                record->counter = 0;
                record->mode = 0;
            }
            break;
        }
    }
}

/*
 * Makes object id the source of the second line block and stores selectionType.
 * Each child slot's to and from corners take the object's position.
 */
void x1_EtherTreeLine2Set(int id, int selectionType) {
    EtherTreeLine2Data *record = x1_EtherTreeLine2;
    EtherTreeObjectData *object;
    EtherTreeObjectData *nextObject;
    int i;

    if (x1_EtherTreeSystem->flags & 1) {
        object = x1_EtherTreeObjectGet(id);
        record->object = object;
        for (i = 0; i < object->childCount; i++, object = nextObject) {
            record->to[i] = object->position;
            nextObject = record->object;
            record->from[i] = record->to[i];
        }
        record->selectionType = selectionType;
        record->mode = 0;
        record->flags |= 1;
        record->counter = 0;
    }
}

/*
 * Requests a mode for the second line block. Entering mode 1 resets the counter
 * and snaps the corners to the object's position. Requests 1 and 2 are ignored
 * while already open; request 3 is ignored while closing or idle.
 */
void x1_EtherTreeLine2ModeChange(int mode) {
    EtherTreeLine2Data *record = x1_EtherTreeLine2;
    int i;

    if (x1_EtherTreeSystem->flags & 1) {
        if (record->flags & 1) {
            switch (mode) {
            case 1:
            case 2:
                if (record->mode == 1 || record->mode == 2)
                    break;
                record->mode = mode;
                if (record->mode == 1) {
                    record->counter = 0;
                    for (i = 0; i < 3; i++) {
                        record->to[i] = record->object->position;
                        record->from[i] = record->to[i];
                    }
                }
                break;
            case 3:
                if (record->mode == 3 || record->mode == 0)
                    break;
                record->mode = mode;
                break;
            case 0: record->mode = mode; break;
            }
        }
    }
}

void x1_EtherTreeLine2SelectChange(int index) {
    EtherTreeLine2Data *record = x1_EtherTreeLine2;

    if (x1_EtherTreeSystem->flags & 1) {
        if (record->flags & 1) {
            if (record->selectedIndex != index) {
                record->selectedIndex = index;
                x1_EtherTreeLine2ModeChange(0);
            }
            x1_EtherTreeLine2ModeChange(1);
        }
    }
}

static inline float *line2EndpointY(EtherTreeLine2Data *line2, unsigned int index) {
    return &line2->to[index].y;
}

/*
 * Draws the block's three lines. Each runs from a corner of from[] to the
 * matching corner of to[], both offset by the tree node and the screen centre
 * and scaled by the node scale; both vertices sit at the node z minus 1. Both
 * vertices of a pair take line colour 3 before the pair goes to endPrintExtFunc.
 */
void x1_subLine2_DrawType_1(EtherTreeLine2Data *line2) {
    float *node = &x1_EtherTreeSystem->node.x;
    float *center = &x1_EtherTreeSystem->center.x;
    float *corner = &line2->to[0].y;
    EtherTreeLine2Line *line;
    int index = 0;

    do {
        line = &line2->line[index];
        line->from.x = ((corner[-13] + node[0]) + center[0]) * node[3];
        line->from.y = ((corner[-12] + node[1]) + center[1]) * node[3];
        line->from.z = node[2] - 1.0f;
        line->to.x = ((corner[-1] + node[0]) + center[0]) * node[3];
        line->to.y = ((corner[0] + node[1]) + center[1]) * node[3];
        line->to.z = node[2] - 1.0f;
        corner += 4;
        x1_EtherTreeLineColorGet(line->from.color, 3);
        x1_EtherTreeLineColorGet(line->to.color, 3);
        index += 1;
        x1_endPrintExtFunc(0, END_PRINT_CMD_ETHER_LINE, line);
    } while (index < 3);
}

void x1_EtherTreeLine2Draw(void) {
    EtherTreeLine2Data *line2 = x1_EtherTreeLine2;

    if (!(x1_EtherTreeSystem->flags & 1))
        return;
    if (!(line2->flags & 1))
        return;

    x1_subLine2_DrawType_1(line2);
}

/*
 * One open step for a line2 with a single child: moves to[0].x right by 4 per
 * call and returns 1 once it reaches the child's x.
 */
int x1_subLine2_OpenType_0(EtherTreeLine2Data *line2) {
    unsigned char counter = line2->counter;
    EtherTreeObjectData *object = line2->object;
    EtherTreeObjectData *firstChild;

    switch (counter) {
    case 0:
        line2->to[0] = object->position;
        line2->from[0] = line2->to[0];
        line2->counter = 1;
        /* fall through */
    case 1:
        firstChild = object->children[0];
        line2->to[0].x += 4.0f;
        if (line2->to[0].x < firstChild->position.x)
            return 0;

        line2->to[0].x = firstChild->position.x;
        return 1;

    default: return 0;
    }
}

/*
 * One open step for a line2 with two or three children. Returns 1 once the
 * last segment reaches the selected child, and 0 while the step is still running.
 */
int x1_subLine2_OpenType_1(EtherTreeLine2Data *line2) {
    EtherTreeObjectData *object = line2->object;
    EtherTreeObjectData **children;
    EtherTreeObjectData *child;
    unsigned int selectedIndex;
    float cornerX;

    switch (line2->counter) {
    case 0:
        line2->counter = 1;
        line2->to[0] = object->position;
        line2->from[0] = line2->to[0];
        /* fall through */
    case 1:
        line2->to[0].x += 4.0f;
        cornerX = (object->position.x + 19.0f) + 9.5f;
        if (line2->to[0].x < cornerX)
            return 0;
        line2->to[0].x = cornerX;
        line2->to[1] = object->position;
        line2->from[1] = line2->to[1];
        line2->from[1].x += 28.5f;
        line2->to[1].x += 28.5f;
        line2->counter = 2;
        /* fall through */
    case 2: {
        int ySelection = subLine2SelectForY(line2, &selectedIndex);

        /* Step to[1].y toward the selected child's height, then settle on that child. */
        if (ySelection == 0) {
            EtherTreeObjectData **directionChildren = children = object->children;
            EtherTreeObjectData *directionChild = directionChildren[0];
            float steppedY = line2->to[1].y - 8.0f;

            line2->to[1].y = steppedY;
            if (directionChild->position.y < steppedY)
                return 0;
        } else {
            EtherTreeObjectData **directionChildren = children = object->children;
            EtherTreeObjectData *directionChild = subLine2ChildAtIndex(ySelection, directionChildren);
            float steppedY = line2->to[1].y + 8.0f;

            line2->to[1].y = steppedY;
            if (directionChild->position.y > steppedY)
                return 0;
        }
        subLine2SettleYAtChild(line2, selectedIndex, children);
        break;
    }
    case 3:
        selectedIndex = line2->selectedIndex;
        children = object->children;
        break;
    default: goto pending;
    }
    child = subLine2ChildAtIndex(selectedIndex, children);
    line2->to[2].x += 4.0f;
    if (line2->to[2].x < child->position.x)
        return 0;
    line2->to[2].x = child->position.x;
    return 1;
pending:
    return 0;
}

/* Advances the second line block's open and close state machine by one frame. */
void x1_EtherTreeLine2Main(void) {
    EtherTreeLine2Data *record = x1_EtherTreeLine2;
    unsigned char flags;
    unsigned char mode;
    int childCount;

    if (x1_EtherTreeSystem->flags & 1) {
        flags = record->flags;
        if (flags & 1) {
            mode = record->mode;
            switch (mode) {
            case 0: break;
            case 1:
                childCount = record->object->childCount;
                switch (childCount) {
                case 0: record->mode = 2; break;
                case 1:
                    if (!x1_subLine2_OpenType_0(record))
                        break;
                    /* fall through */
                case 2:
                case 3:
                    if (x1_subLine2_OpenType_1(record))
                        record->mode = 2;
                    break;
                default: record->mode = 2; break;
                }
                break;
            case 2: break;
            case 3:
                record->mode = 0;
                record->flags = flags & ~1;
                break;
            }
        }
    }
}

/* Steps the lamp brightness of every shown set object, pulsing it between 0 and 128. */
static void EtherTreeLampStep(void) {
    int i;

    if (!(x1_EtherTreeSystem->flags & 1))
        return;
    for (i = 0; i < ETHER_TREE_OBJECT_COUNT; i++) {
        EtherTreeObjectData *object = &x1_EtherTreeObject[i];

        if ((object->flags & 8) && (object->flags & 2)) {
            object->lampBrightness += object->setValue;
            if (object->lampBrightness < 0) {
                object->lampBrightness = 0;
                object->setValue = -object->setValue;
            } else if (object->lampBrightness > 128) {
                object->lampBrightness = 128;
                object->setValue = -object->setValue;
            }
        }
    }
}

/* Draws the lamp beside the object's sprite at its brightness. */
void x1_sub2ObjectLampDraw(EtherTreeObjectData *object) {
    EtherTreeSprite *lamp = &object->lamp;
    EtherTreeNodeTransform *node = &x1_EtherTreeSystem->node;
    float sizeScale;
    float positionScale;
    float lampWidth;
    float lampHeight;
    float originX;

    object->lamp.uv = ETHER_TREE_UV_LAMP;
    x1_endSpriteSet(lamp, 255);
    lampWidth = object->lamp.width;
    sizeScale = node->scale;
    object->lamp.color[3] = object->lampBrightness;
    originX = object->sprite.x;
    positionScale = node->scale;
    lampHeight = object->lamp.height;
    object->lamp.width = (int)(lampWidth * sizeScale);
    object->lamp.height = (int)(lampHeight * sizeScale);
    object->lamp.depth = object->sprite.depth + 1;
    lamp->x = (int)((originX + positionScale * 27.0f) - 2.0f);
    object->lamp.y = (int)((object->sprite.y + positionScale) - 3.0f);
    x1_endPrintExtFunc(0, END_PRINT_CMD_SPRITE, lamp);
}

/*
 * Draws every object flagged 0x08: its sprite is placed from the node and centre,
 * dimmed when flagged 0x10, and its lamp is drawn when flagged 0x02.
 */
void x1_EtherTreeObjectDraw(void) {
    EtherTreeObjectData *objects = x1_EtherTreeObject;
    EtherTreeObjectData *object;
    EtherTreeSprite *sprite;
    const Vector4 *objectPosition;
    int i;
    const float fade = 0.4f;

    i = 0;
    do {
        object = &objects[i];
        sprite = &objects[i].sprite;
        objectPosition = &object->position;

        if (object->flags & 8) {
            EtherTreeSystemData *system = x1_EtherTreeSystem;
            EtherTreeNodeTransform *node = &system->node;
            EtherTreeCoordinates *center = &system->center;
            float translatedX = objectPosition->x + node->x;
            const unsigned short uvs[3] = {0x1200, 0x1201, 0x1202};
            Vector4 position;

            position.x = ((translatedX + center->x) - 19.0f) * node->scale;
            position.y = ((objectPosition->y + node->y + center->y) - 24.0f) * node->scale;
            position.z = node->z;
            object->sprite.uv = uvs[object->displayType];
            x1_endSpriteSet(sprite, 255);
            object->sprite.x = (int)position.x;
            object->sprite.y = (int)position.y;
            object->sprite.width = (int)(object->sprite.width * node->scale);
            object->sprite.height = (int)(object->sprite.height * node->scale);
            object->sprite.depth = (unsigned int)zgs_console_to_uint(position.z);
            {
                EtherTreeObjectData *dimmedObject = &objects[i];

                if (object->flags & 0x10) {
                    dimmedObject->sprite.color[0] = (unsigned int)zgs_console_to_uint(object->sprite.color[0] * fade);
                    objects[i].sprite.color[1] = (unsigned int)zgs_console_to_uint(object->sprite.color[1] * fade);
                    objects[i].sprite.color[2] = (unsigned int)zgs_console_to_uint(object->sprite.color[2] * fade);
                }
            }
            x1_endPrintExtFunc(0, END_PRINT_CMD_SPRITE, &objects[i].sprite.x);
            if (object->flags & 2)
                x1_sub2ObjectLampDraw(&objects[i]);
        }
        i++;
    } while (i < 80);
}

/*
 * Draws the segments of one tree line, transformed by the node and centre. The
 * count depends on the object's child count: none for 0, one for 1, five for 2
 * and six for 3.
 */
void x1_subTreeLineDraw(EtherTreeLineData *line, const int *colorIndices) {
    EtherTreeSystemData *system = x1_EtherTreeSystem;
    EtherTreeCoordinates *center = &system->center;
    EtherTreeNodeTransform *node = &system->node;
    int segmentsByChildCount[4] = {0, 1, 5, 6};
    int segmentIndex = 0;

    if (segmentsByChildCount[line->object->childCount] > 0) {
        do {
            EtherTreeLineDrawSegment *segment = &line->segments[segmentIndex];

            segment->from.x = ((segment->from.x + node->x) + center->x) * node->scale;
            segment->to.x = ((segment->to.x + node->x) + center->x) * node->scale;
            segment->from.y = ((segment->from.y + node->y) + center->y) * node->scale;
            segment->to.y = ((segment->to.y + node->y) + center->y) * node->scale;
            segment->from.z = node->z - 2.0f;
            segment->to.z = node->z - 2.0f;
            x1_EtherTreeLineColorGet(segment->fromColor, colorIndices[segmentIndex]);
            x1_EtherTreeLineColorGet(segment->toColor, colorIndices[segmentIndex]);
            x1_endPrintExtFunc(0, END_PRINT_CMD_ETHER_LINE, &segment->from.x);

            segmentIndex++;
        } while (segmentIndex < segmentsByChildCount[line->object->childCount]);
    }
}

/* Draw handler for line type 0, which draws nothing. */
void x1_subTreeLineDraw_type_0(EtherTreeLineData *line) {
    (void)line;
}

/* Draw handler for a one-child line: object to its child, coloured by the child's active flag. */
void x1_subTreeLineDraw_type_1(EtherTreeLineData *line) {
    EtherTreeObjectData *object = line->object;
    EtherTreeObjectData *child = object->children[0];
    int colorIndex;

    line->segments[0].from = object->position;
    line->segments[0].to = child->position;
    colorIndex = (child->flags & 1) ? 2 : 1;
    x1_subTreeLineDraw(line, &colorIndex);
}

/*
 * Draws the branching line for an object with two children: a horizontal stub,
 * then a vertical junction and a horizontal branch to each child. Colours follow
 * each child's active flag.
 */
void x1_subTreeLineDraw_type_2(EtherTreeLineData *line) {
    EtherTreeObjectData *object = line->object;
    int colorIndices[5];
    EtherTreeObjectData **colorChild;
    int *colorPair;
    int childCount;
    int activeColor;
    int inactiveColor;
    EtherTreeObjectData *geometryObject;
    EtherTreeObjectData **geometryChild;

    if (object->children[0]->flags & 1)
        colorIndices[0] = 2;
    else if (object->children[1]->flags & 1)
        colorIndices[0] = 2;
    else
        colorIndices[0] = 1;
    activeColor = 2;
    inactiveColor = 1;
    colorPair = &colorIndices[1];
    colorChild = object->children;
    childCount = 1;
    do {
        if ((*colorChild)->flags & 1)
            colorPair[0] = colorPair[1] = activeColor;
        else
            colorPair[0] = colorPair[1] = inactiveColor;
        colorChild++;
        colorPair += 2;
    } while (--childCount >= 0);

    geometryObject = line->object;
    line->segments[0].from = line->segments[0].to = geometryObject->position;
    line->segments[0].to.x += 28.5f;
    geometryChild = geometryObject->children;
    for (childCount = 0; childCount < 2; childCount++) {
        EtherTreeObjectData *child = *geometryChild;
        int verticalSegment = childCount * 2 + 1;
        float junctionX;

        line->segments[verticalSegment].from = line->segments[verticalSegment].to = line->segments[0].to;
        junctionX = line->segments[verticalSegment].to.x;
        line->segments[verticalSegment].to.y = child->position.y;
        line->segments[verticalSegment + 1].from = line->segments[verticalSegment + 1].to = child->position;
        line->segments[verticalSegment + 1].from.x = junctionX;
        geometryChild++;
    }
    x1_subTreeLineDraw(line, colorIndices);
}

/*
 * Draws the branching line for an object with three children: the stub and two
 * branches reach children 0 and 2, and a straight segment reaches child 1.
 */
void x1_subTreeLineDraw_type_3(EtherTreeLineData *line) {
    EtherTreeObjectData *object;
    int colorIndices[7];
    int childCount;
    EtherTreeObjectData **colorChild;
    int *colorPair;
    int activeColor;
    int inactiveColor;
    EtherTreeObjectData *geometryObject;
    EtherTreeObjectData *middleChild;
    float junctionX;

    colorIndices[0] = 1;
    for (childCount = 0; childCount < 3; childCount++) {
        object = line->object;
        if (object->children[0]->flags & 1) {
            colorIndices[0] = 2;
            break;
        }
    }
    activeColor = 2;
    inactiveColor = 1;
    colorPair = &colorIndices[1];
    colorChild = line->object->children;
    childCount = 2;
    do {
        if ((*colorChild)->flags & 1)
            colorPair[0] = colorPair[1] = activeColor;
        else
            colorPair[0] = colorPair[1] = inactiveColor;
        colorChild++;
        colorPair += 2;
    } while (--childCount >= 0);

    geometryObject = line->object;
    line->segments[0].from = line->segments[0].to = geometryObject->position;
    line->segments[0].to.x += 28.5f;
    for (childCount = 0; childCount < 2; childCount++) {
        EtherTreeObjectData *child = geometryObject->children[childCount * 2];
        int verticalSegment = childCount * 2 + 1;
        float branchX;

        line->segments[verticalSegment].from = line->segments[verticalSegment].to = line->segments[0].to;
        branchX = line->segments[verticalSegment].to.x;
        line->segments[verticalSegment].to.y = child->position.y;
        line->segments[verticalSegment + 1].from = line->segments[verticalSegment + 1].to = child->position;
        line->segments[verticalSegment + 1].from.x = branchX;
    }

    middleChild = geometryObject->children[1];
    junctionX = line->segments[0].to.x;
    line->segments[5].from = line->segments[5].to = middleChild->position;
    line->segments[5].from.x = junctionX;
    x1_subTreeLineDraw(line, colorIndices);
}

/* Draws each line record that has an object, through the handler for its child count. */
void x1_EtherTreeLineDraw(void) {
    EtherTreeLineData *records = x1_EtherTreeLine;
    EtherTreeLineDrawMethods methods = x1_lineDrawHandlers;
    int remaining = 15;
    EtherTreeLineData *line = records;

    do {
        if (line->object != 0)
            methods.byChildCount[line->object->childCount](line);
        line++;
    } while (--remaining >= 0);
}

/* Draws the cursor sprite on the target object, scaled by the node. */
void x1_EtherTreeCursolDraw(void) {
    EtherTreeSystemData *system = x1_EtherTreeSystem;
    EtherTreeSprite *x1_cursor = &system->x1_cursor;
    EtherTreeObjectData *target = system->targetObject;
    EtherTreeNodeTransform *node;
    EtherTreeCoordinates *center = &system->center;
    Vector4 *position;

    x1_cursor->uv = ETHER_TREE_UV_CURSOR;
    x1_endSpriteSet(x1_cursor, 255);
    node = &system->node;
    position = &target->position;
    x1_cursor->x = (int)((position->x - 23.0f) + (node->x + center->x));
    x1_cursor->y = (int)((position->y - 28.0f) + (node->y + center->y));
    x1_cursor->width = (int)(x1_cursor->width * node->scale);
    x1_cursor->height = (int)(x1_cursor->height * node->scale);
    x1_cursor->x = (int)(x1_cursor->x * node->scale);
    x1_cursor->y = (int)(x1_cursor->y * node->scale);
    x1_cursor->depth = (unsigned int)zgs_console_to_uint(node->z + 2.0f);
    x1_endPrintExtFunc(0, END_PRINT_CMD_SPRITE, x1_cursor);
}

/*
 * What the tree's pass moves by a step (main/step_loop.h): the centre and node, the right panels'
 * counters and places, the black fade, the moving ends of the second line block and the lamps.
 * The values before the step are kept, and the picture shows each on its way from them to the
 * values after the step, where the picture has reached.
 */
typedef struct EtherTreeShown {
    int valid;
    float centerX;
    float centerY;
    float nodeX;
    float nodeY;
    int rightCounter[2];
    float rightX[2];
    float rightY[2];
    short blackCounter;
    float line2X[3];
    float line2Y[3];
    short lamp[ETHER_TREE_OBJECT_COUNT];
} EtherTreeShown;

static EtherTreeShown etherTreeFrom;

static void EtherTreeShownRead(EtherTreeShown *out) {
    EtherTreeSystemData *system = x1_EtherTreeSystem;
    int i;

    out->valid = 1;
    out->centerX = system->center.x;
    out->centerY = system->center.y;
    out->nodeX = system->node.x;
    out->nodeY = system->node.y;
    for (i = 0; i < 2; i++) {
        out->rightCounter[i] = x1_EtherTreeRight[i].counter;
        out->rightX[i] = x1_EtherTreeRight[i].position.x;
        out->rightY[i] = x1_EtherTreeRight[i].position.y;
    }
    out->blackCounter = x1_EtherTreeBlack->counter;
    for (i = 0; i < 3; i++) {
        out->line2X[i] = x1_EtherTreeLine2->to[i].x;
        out->line2Y[i] = x1_EtherTreeLine2->to[i].y;
    }
    for (i = 0; i < ETHER_TREE_OBJECT_COUNT; i++)
        out->lamp[i] = x1_EtherTreeObject[i].lampBrightness;
}

static void EtherTreeShownWrite(const EtherTreeShown *in) {
    EtherTreeSystemData *system = x1_EtherTreeSystem;
    int i;

    system->center.x = in->centerX;
    system->center.y = in->centerY;
    system->node.x = in->nodeX;
    system->node.y = in->nodeY;
    for (i = 0; i < 2; i++) {
        x1_EtherTreeRight[i].counter = in->rightCounter[i];
        x1_EtherTreeRight[i].position.x = in->rightX[i];
        x1_EtherTreeRight[i].position.y = in->rightY[i];
    }
    x1_EtherTreeBlack->counter = in->blackCounter;
    for (i = 0; i < 3; i++) {
        x1_EtherTreeLine2->to[i].x = in->line2X[i];
        x1_EtherTreeLine2->to[i].y = in->line2Y[i];
    }
    for (i = 0; i < ETHER_TREE_OBJECT_COUNT; i++)
        x1_EtherTreeObject[i].lampBrightness = in->lamp[i];
}

/* The values between from and to at the part reached. */
static void EtherTreeShownMix(EtherTreeShown *out, const EtherTreeShown *from, const EtherTreeShown *to,
                              float reached) {
    int i;

    out->valid = 1;
    out->centerX = x1_StepBetweenF(from->centerX, to->centerX, reached);
    out->centerY = x1_StepBetweenF(from->centerY, to->centerY, reached);
    out->nodeX = x1_StepBetweenF(from->nodeX, to->nodeX, reached);
    out->nodeY = x1_StepBetweenF(from->nodeY, to->nodeY, reached);
    for (i = 0; i < 2; i++) {
        out->rightCounter[i] = x1_StepBetween(from->rightCounter[i], to->rightCounter[i], reached);
        out->rightX[i] = x1_StepBetweenF(from->rightX[i], to->rightX[i], reached);
        out->rightY[i] = x1_StepBetweenF(from->rightY[i], to->rightY[i], reached);
    }
    out->blackCounter = (short)x1_StepBetween(from->blackCounter, to->blackCounter, reached);
    for (i = 0; i < 3; i++) {
        out->line2X[i] = x1_StepBetweenF(from->line2X[i], to->line2X[i], reached);
        out->line2Y[i] = x1_StepBetweenF(from->line2Y[i], to->line2Y[i], reached);
    }
    for (i = 0; i < ETHER_TREE_OBJECT_COUNT; i++)
        out->lamp[i] = (short)x1_StepBetween(from->lamp[i], to->lamp[i], reached);
}

static void EtherTreeDrawAll(void) {
    x1_EtherTreeSystem->windowTexAddr = x1_WindowTexAddrGet(2);
    x1_endPrintExtFunc(0, END_PRINT_CMD_FONT_TEX_CHANGE, &x1_EtherTreeSystem->windowTexAddr);
    x1_EtherTreeObjectDraw();
    x1_EtherTreeLineDraw();
    x1_EtherTreeLine2Draw();
    x1_EtherTreeCursolDraw();
    x1_EtherTreeRightDraw();
    x1_EtherTreeBlackDraw();
    x1_endPrintExtFunc(0, END_PRINT_CMD_FONT_TEX_RELOAD, 0);
}

/* Draws the whole tree when it is active, its moving parts where the picture has reached. */
void x1_EtherTreeDraw(void) {
    if (!(x1_EtherTreeSystem->flags & 1))
        return;

    if (x1_StepDrawReached < 1.0f && etherTreeFrom.valid) {
        EtherTreeShown kept;
        EtherTreeShown shown;

        EtherTreeShownRead(&kept);
        EtherTreeShownMix(&shown, &etherTreeFrom, &kept, x1_StepDrawReached);
        EtherTreeShownWrite(&shown);
        EtherTreeDrawAll();
        EtherTreeShownWrite(&kept);
    } else {
        EtherTreeDrawAll();
    }
}

/*
 * Carves the tree's tables out of the arena at arenaBase, aligned to 16 bytes,
 * clears them and returns the first address past them.
 */
unsigned char *x1_EtherTreeInit(unsigned char *arenaBase) {
    unsigned char *addr = __builtin_align_up(arenaBase, ETHER_TREE_ARENA_ALIGN);

    x1_EtherTreeSystem = (EtherTreeSystemData *)addr;
    addr += sizeof(EtherTreeSystemData);
    x1_EtherTreeObject = (EtherTreeObjectData *)addr;
    addr += ETHER_TREE_OBJECT_TABLE_SIZE;
    x1_EtherTreeLine = (EtherTreeLineData *)addr;
    addr += ETHER_TREE_LINE_TABLE_SIZE;
    x1_EtherTreeLine2 = (EtherTreeLine2Data *)addr;
    addr += ETHER_TREE_LINE2_TABLE_SIZE;
    x1_EtherTreeRight = (EtherTreeRightData *)addr;
    addr += ETHER_TREE_RIGHT_TABLE_SIZE;
    x1_EtherTreeBlack = (EtherTreeBlackData *)addr;
    addr += sizeof(EtherTreeBlackData);
    x1_EtherTreeWorkClear();
    x1_EtherTreeBlackSet();
    return addr;
}

/* Non-zero for ether indices 13 to 16. */
static int RoboEtherCheck(int etherIndex) {
    return (unsigned int)(etherIndex - 13) < 4U;
}

/*
 * Per-frame driver of the tree. Maps MenuWork.state to the set-up, open/close
 * and transfer steps, then runs the centre, line, right-panel and fade
 * animations and draws the tree.
 */
void x1_EtherTreeMain(void) {
    unsigned char *modeFlag = &x1_EtherTreeSystem->panelFlags;

    /* A draw run (main/step_loop.h) only draws the tree where the last pass left it. */
    if (x1_StepDrawRun) {
        x1_EtherTreeDraw();
        return;
    }
    switch (x1_MenuWork.state) {
    /* Equip opens the tree panels on enter; the ether list closes them. */
    case ETHER_TREE_STATE_EQUIP:
    case ETHER_TREE_STATE_EPTS_LIST: {
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            int centerYPixels = 224;
            float centerY = centerYPixels;

            x1_EtherTreeObjectSet(x1_MenuWork.chrNo);
            x1_EtherTreeCenterSet(768.0f, centerY, 0);
            x1_EtherTreeToCenterSet(384.0f, centerY, 0);
            x1_EtherTreeTargetChange(x1_MenuWork.etherId, 1);
            *modeFlag &= (unsigned char)~1;
            if (x1_MenuWork.state == ETHER_TREE_STATE_EQUIP) {
                x1_EtherTreeBlackModeChange(ETHER_TREE_MODE_OPEN);
                x1_EtherTreeRightSet(x1_MenuWork.etherId, 0);
                x1_EtherTreeRightModeChange(ETHER_TREE_MODE_OPEN, 0);
            } else {
                x1_EtherTreeBlackModeChange(ETHER_TREE_MODE_CLOSE);
                x1_EtherTreeRightModeChange(ETHER_TREE_MODE_CLOSE, 0);
                x1_EtherTreeRightModeChange(ETHER_TREE_MODE_CLOSE, 1);
            }
        }
        {
            EtherTreeMenuState *activeMenu = &x1_MenuWork;

            if (RoboEtherCheck(activeMenu->etherId) == 0) {
                if (x1_EtherTreeSystem->firstDataIndex != activeMenu->chrNo) {
                    x1_EtherTreeObjectSet(activeMenu->chrNo);
                    x1_EtherTreeCenterSet(768.0f, 224.0f, 0);
                    x1_EtherTreeTargetChange(activeMenu->etherId, 1);
                }
                if (activeMenu->listSelect >= 0)
                    x1_EtherTreeTargetChange(activeMenu->etherId, 0);
                if (activeMenu->state == ETHER_TREE_STATE_EQUIP) {
                    x1_EtherTreeRightTargetChange(activeMenu->etherId, 0);
                    if (x1_PadData[0].pressed & PAD_CIRCLE)
                        x1_EtherTreeParaSet(x1_EtherTreeObjectGet(activeMenu->etherId));
                }
            }
        }
        break;
    }
    /* Evolve slot opens the line2 and right panels on the slot cursor. */
    case ETHER_TREE_STATE_EVOLVE_SLOT:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_EtherTreeLine2Set(x1_MenuWork.etherId, 0);
            x1_EtherTreeLine2SelectChange(x1_MenuWork.slotCursor);
            x1_EtherTreeRightSet(x1_MenuWork.etherId, 0);
            x1_EtherTreeRightModeChange(ETHER_TREE_MODE_OPEN, 0);
            x1_EtherTreeRightSet(x1_MenuWork.slotEther, 1);
            x1_EtherTreeRightModeChange(ETHER_TREE_MODE_OPEN, 1);
            x1_EtherTreeBlackModeChange(ETHER_TREE_MODE_OPEN);
        }
        x1_EtherTreeLine2SelectChange(x1_MenuWork.slotCursor);
        x1_EtherTreeTargetChange(x1_MenuWork.slotEther, 0);
        x1_EtherTreeRightTargetChange(x1_MenuWork.slotEther, 1);
        break;
    case ETHER_TREE_STATE_EPTS_ACTION:
        if (!(x1_MenuWork.flags & MENU_FLAG_ENTER))
            break;
        x1_EtherTreeTargetChange(x1_MenuWork.etherId, 0);
        /* Fall through: both states close the tree panels. */
    case ETHER_TREE_STATE_EVOLVE_DONE:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            *modeFlag |= 1;
            x1_EtherTreeBlackModeChange(ETHER_TREE_MODE_CLOSE);
            x1_EtherTreeRightModeChange(ETHER_TREE_MODE_CLOSE, 0);
            x1_EtherTreeRightModeChange(ETHER_TREE_MODE_CLOSE, 1);
            x1_EtherTreeLine2ModeChange(ETHER_TREE_MODE_CLOSE);
            if (x1_MenuWork.state == ETHER_TREE_STATE_EVOLVE_DONE) {
                int i;

                for (i = 0; i < ETHER_TREE_OBJECT_COUNT; ++i)
                    x1_EtherTreeParaSet(&x1_EtherTreeObject[i]);
                x1_EtherTreeLineSet();
            }
        }
        break;
    case ETHER_TREE_STATE_TRANSFER_TARGET:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            if (x1_EtherTreeSystem->firstDataIndex != x1_MenuWork.chrNo) {
                x1_EtherTreeObjectSet(x1_MenuWork.chrNo);
                x1_EtherTreeCenterSet(768.0f, 224.0f, 0);
                x1_EtherTreeToCenterSet(384.0f, 224.0f, 0);
                x1_EtherTreeTargetChange(x1_MenuWork.etherId, 1);
            }
            x1_EtherTreeBlackModeChange(ETHER_TREE_MODE_OPEN);
            x1_EtherTreeRightSet(x1_MenuWork.etherId, 0);
            x1_EtherTreeRightModeChange(ETHER_TREE_MODE_OPEN, 0);
        }
        break;
    /* Calls func_A194E0, rebuilds the target character's tree, then clears the ether's bit in its learnedEther. */
    case ETHER_TREE_STATE_TRANSFER_CONFIRM:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            PlayerRecord *character;
            int bitIndex;
            int byteIndex;

            X1_OVERLAY_CALL(1, x1_dataEtherLearnSet)(x1_MenuWork.targetChrNo, x1_MenuWork.etherId, 0);
            x1_EtherTreeObjectSet(x1_MenuWork.targetChrNo);
            character = (PlayerRecord *)X1_OVERLAY_CALL(1, x1_dataPlChaGet)(x1_MenuWork.targetChrNo);
            bitIndex = x1_MenuWork.etherId - 1;
            byteIndex = bitIndex;
            if (bitIndex < 0)
                byteIndex = x1_MenuWork.etherId + 6;
            byteIndex >>= 3;
            character->learnedEther[byteIndex] &= (unsigned char)~(1U << (bitIndex - byteIndex * 8));
            x1_EtherTreeCenterSet(768.0f, 224.0f, 0);
            x1_EtherTreeToCenterSet(384.0f, 224.0f, 0);
            x1_EtherTreeTargetChange(x1_MenuWork.etherId, 1);
            x1_EtherTreeRightSet(x1_MenuWork.etherId, 0);
            x1_EtherTreeRightModeChange(ETHER_TREE_MODE_OPEN, 0);
        }
        break;
    case ETHER_TREE_STATE_TRANSFER_DONE:
        if (x1_MenuWork.flags & MENU_FLAG_ENTER) {
            x1_EtherTreeBlackModeChange(ETHER_TREE_MODE_CLOSE);
            x1_EtherTreeRightModeChange(ETHER_TREE_MODE_CLOSE, 0);
        }
        break;
    case ETHER_TREE_STATE_EVOLVE_CONFIRM: break;
    default:
        x1_EtherTreeRightModeChange(ETHER_TREE_MODE_CLOSE, 0);
        x1_EtherTreeRightModeChange(ETHER_TREE_MODE_CLOSE, 1);
        x1_EtherTreeBlackModeChange(ETHER_TREE_MODE_CLOSE);
        x1_EtherTreeToCenterSet(768.0f, 224.0f, 0);
        break;
    }

    /* What the step below moves starts from these values. */
    if (x1_EtherTreeSystem->flags & 1)
        EtherTreeShownRead(&etherTreeFrom);
    else
        etherTreeFrom.valid = 0;
    x1_EtherTreeCenterMove();
    x1_EtherTreeLine2Main();
    x1_EtherTreeRightMain();
    EtherTreeRightSlide();
    x1_EtherTreeBlackMain();
    EtherTreeLampStep();
    x1_EtherTreeDraw();
}

/* Defined here, not with the data above: in the original object it follows data that the functions above emit into the
 * same section. */
const EtherTreeLineDrawMethods x1_lineDrawHandlers = {
    {x1_subTreeLineDraw_type_0, x1_subTreeLineDraw_type_1, x1_subTreeLineDraw_type_2, x1_subTreeLineDraw_type_3}};
