#include "common.h"
#include "main/textPacketWrite.h"
#include "x3_original_defect.h"

#include <stdlib.h>
#include <string.h>

/*
 * The markup reader of the message windows: it turns a range of text with its tags into a text for the font queue
 * (a "packet" in the names of the original, though it holds font codes and inline commands, not data for the
 * hardware), runs the reveal of a text step and holds small helpers that scan a text.
 *
 * Changes for the port: positions in a text are pointers everywhere (the original passed them as 32-bit integers),
 * the tag list that the reveal fills is an array of this file instead of a fixed place of the scratchpad, the code
 * strings are byte strings instead of words, and two library calls that the original made under other names
 * (strchr and atoi) are called by their names.
 */

/* Returns 1 for the box edges 1 and 2 (any mode other than 0 and 3), else 0: they choose the alternate tail texture
 * column. */
int x3_balloonTailEdgeIsRightOrBottom(int balloonMode) {
    if (balloonMode != 3 && balloonMode != 0) {
        return 1;
    }
    return 0;
}

extern s8 x3_gTextBalloonMode;

/* Stores balloonMode in gTextBalloonMode (1 for a balloon, 0 for a screen window): a nonzero value selects the balloon
 * text header and tag templates. */
void x3_textSetBalloonMode(s8 balloonMode) {
    x3_gTextBalloonMode = balloonMode;
}

extern s8 x3_gTextInactiveTint;

/* Stores inactive in gTextInactiveTint. When it is nonzero the drawing functions append the grey tint code
 * (textInactiveTintPacket) of an inactive speaker. */
void x3_textSetInactiveTint(s8 inactive) {
    x3_gTextInactiveTint = inactive;
}

/* The first c in text, or the terminator for c = 0. The original called strchr, which gives a null pointer when text
 * holds no c: the callers then read through it. */
static char *textFindCharOrEnd(const char *text, int c) {
    char *found = strchr((const char *)text, c);

    if (found == 0) {
        /* B9: a text without the closing ']' or '>' its tag needs made strchr return null and the
         * caller read through it. The port goes on at the end of the text. */
        X3_ORIGINAL_DEFECT(B9, "a text tag has no closing character");
        found = (char *)text + strlen((const char *)text);
    }
    return (char *)found;
}

/* The number at text + 2, after the two characters that open a tag such as <w12> (the original's atoi). */
static s32 tagNumber(const char *text) {
    return atoi((const char *)text + 2);
}

/* The font codes that begin a text of a message window: reset, the proportional style, the shadow effect, the scale
 * 16 by 16, the line height 27 and the blend of the text, then the shadow, the ruby rise, proportional spacing and the
 * fixed cell 0 as inline commands. The balloon form has the scale 18 and the ruby rise 5. */
static const char textHeaderPacket[64] = "\x0B" "\x19\x02" "\x0D\x02" "\x12\x10\x10" "\x15\x02\x01\x1B" "\x0F\x44\x01\x80"
                                         "$shadow+2,+3,000000;$rubyy-4;$prop1;$xx3,0;";
static const char textHeaderPacketBalloon[64] = "\x0B" "\x19\x02" "\x0D\x02" "\x12\x12\x12" "\x15\x02\x01\x1B"
                                                "\x0F\x44\x01\x80" "$shadow+2,+3,000000;$rubyy-5;$prop1;$xx3,0;";
/* The colour of an inactive speaker's text. */
static const char textInactiveTintPacket[8] = "\x0C\x50\x50\x70";
/* The blend of the text with the full alpha, which ends a text. */
static const char textTrailerPacket[8] = "\x0F\x44\x01\x80";
/* The blends of the three newest steps of the reveal, faintest first in textWindowTagStrings. */
static const char textWindowTagStrC[8] = "\x0F\x44\x01\x30";
static const char textWindowTagStrB[8] = "\x0F\x44\x01\x48";
static const char textWindowTagStrA[8] = "\x0F\x44\x01\x60";
/* The codes that begin a bracketed tag text: reset, proportional style, shadow, scale 17 and the colour 0x30 0x68
 * 0x68, then the shadow, proportional spacing and the fixed cell 0. The balloon form is only the colour. */
static const char textTemplatePacket[48] = "\x0B" "\x19\x02" "\x0D\x02" "\x12\x11\x11" "\x0C\x30\x68\x68"
                                           "$shadow+2,+1,000000;$prop1;$xx3,0;";
static const char textTemplatePacketBalloon[8] = "\x0C\x28\xA8\x80";
static const char textDebugIdTemplate[8] = "\x0C\x20\x20\x48";
/* The colour of a marked row of a selection box, and the grey that ends it. */
static const char textMarkerOpenPacket[8] = "\x0C\x40\x60\xB0";
static const char textMarkerClosePacket[8] = "\x0C\xC0\xC0\xC0";
/* The space that a keyword label leaves for its picture: the blank glyph is made as wide as the step (255 pixels, or
 * the rest of the width in the last step), a space is drawn, and the blank glyph is given its width of 4 again. The
 * button and shoulder button forms leave 16 and 21 pixels. */
static const char textWidthStepPacket[16] = "\x15\x02\x02\xFF" " " "\x15\x02\x02\x04";
static const char textWidthEndPacket[16] = "\x15\x02\x02\x01" " " "\x15\x02\x02\x04";
static const char textSymbolPacket[16] = "\x15\x02\x02\x10" " " "\x15\x02\x02\x04";
static const char textLRPacket[16] = "\x15\x02\x02\x15" " " "\x15\x02\x02\x04";

const char *x3_xglFontCopyTextUnit(char *textUnitBuffer, const char *text, int *length);
static char *textWindowTagWrite(char *packetOut, const char *windowBegin, const char *windowEnd, const char *window);
static char *textWriteKTag(char *packetOut, const char *text);
static char *textWriteSymbolPacket(char *packetOut);
static char *textWriteLRPacket(char *packetOut);

/* The size of a code string copied whole: the 60 bytes of a header, the 47 of a tag template, the 10 of a width step
 * and so on, as the original copied them. */
#define TEXT_HEADER_BYTES 60
#define TEXT_TEMPLATE_BYTES 47
#define TEXT_SHORT_BYTES 5
#define TEXT_MARKER_BYTES 4
#define TEXT_WIDTH_BYTES 10
/* A width step is 9 bytes: the next one starts on the terminator of the one before. */
#define TEXT_WIDTH_STEP 9

/* Writes the text from textCursor to textEnd as the text of the font queue: the header codes, then the characters with
 * the tags handled by the helpers below, then the trailer. window holds the fade bytes of the reveal, or is null. */
void x3_textDrawPacket(char *packetOut, const char *textCursor, const char *textEnd, const char *window) {
    int unitLength;

    if ((unsigned char)x3_gTextBalloonMode == 0) {
        memcpy(packetOut, textHeaderPacket, TEXT_HEADER_BYTES);
    } else {
        memcpy(packetOut, textHeaderPacketBalloon, TEXT_HEADER_BYTES);
    }
    if ((unsigned char)x3_gTextInactiveTint != 0) {
        strcat(packetOut, textInactiveTintPacket);
    }
    packetOut = (char *)textFindCharOrEnd((char *)packetOut, 0);
    while (textCursor < textEnd) {
        if (*textCursor == '\\' && textCursor[1] == 'n') {
            *packetOut = '\n';
            packetOut++;
            textCursor += 2;
            continue;
        }
        if (*textCursor == '<') {
            if (textCursor[1] == 'k') {
                packetOut = textWriteKTag(packetOut, textCursor);
            } else if (((u8)textCursor[1] == 0xA1 && (u8)textCursor[2] == 0xFB) || ((u8)textCursor[1] == 0xA1 && (u8)textCursor[2] == 0xDF) ||
                       ((u8)textCursor[1] == 0xA2 && (u8)textCursor[2] == 0xA4) || ((u8)textCursor[1] == 0xA2 && (u8)textCursor[2] == 0xA2)) {
                packetOut = textWriteSymbolPacket(packetOut);
            } else if ((textCursor[1] == 'L' && textCursor[2] == '1') || (textCursor[1] == 'L' && textCursor[2] == '2') ||
                       (textCursor[1] == 'R' && textCursor[2] == '1') || (textCursor[1] == 'R' && textCursor[2] == '2')) {
                packetOut = textWriteLRPacket(packetOut);
            }
            textCursor = x3_textSkipTag((char *)textCursor);
            continue;
        }
        if (window != 0) {
            packetOut = (char *)textWindowTagWrite(packetOut, textCursor, textEnd, window);
        }
        x3_xglFontCopyTextUnit(0, (const char *)textCursor, &unitLength);
        memcpy(packetOut, textCursor, unitLength);
        textCursor += unitLength;
        packetOut += unitLength;
    }
    memcpy(packetOut, textTrailerPacket, TEXT_SHORT_BYTES);
}

/* Writes a bracketed text tag: the template codes, the grey of an inactive speaker when it is set, then the text up to
 * ']' (the byte at ']' is replaced by 0 for the copy and restored). */
void x3_textDrawBracketTag(char *packetOut, char *text) {
    char *closeBracket;
    s8 savedByte;

    if ((unsigned char)x3_gTextBalloonMode == 0) {
        memcpy(packetOut, textTemplatePacket, TEXT_TEMPLATE_BYTES);
    } else {
        memcpy(packetOut, textTemplatePacketBalloon, TEXT_SHORT_BYTES);
    }
    if ((unsigned char)x3_gTextInactiveTint != 0) {
        strcat(packetOut, textDebugIdTemplate);
    }
    closeBracket = x3_textFindCloseBracket(text);
    savedByte = *closeBracket;
    *closeBracket = 0;
    strcat(packetOut, (const char *)text);
    *closeBracket = savedByte;
}

/* Copies the text from textBegin to textEnd as the text of the font queue. At marker it writes the colour of the marked
 * row and keeps it open; the next newline writes the grey and closes it. A byte with the 0x80 bit set is copied with the
 * byte after it. */
void x3_textCopyMarked(char *packetOut, const char *textBegin, const char *textEnd, const char *marker) {
    const char *textCursor;
    int markerOpen;

    memcpy(packetOut, textHeaderPacket, TEXT_HEADER_BYTES);
    packetOut = (char *)textFindCharOrEnd((char *)packetOut, 0);
    markerOpen = 0;
    textCursor = textBegin;
    while (textCursor < textEnd) {
        if (textCursor == marker) {
            memcpy(packetOut, textMarkerOpenPacket, TEXT_MARKER_BYTES);
            markerOpen = 1;
            packetOut += TEXT_MARKER_BYTES;
        }
        if (*textCursor == '\\' && textCursor[1] == 'n') {
            *packetOut = '\n';
            packetOut++;
            textCursor += 2;
            if (markerOpen != 0) {
                memcpy(packetOut, textMarkerClosePacket, TEXT_MARKER_BYTES);
                packetOut += TEXT_MARKER_BYTES;
                markerOpen = 0;
            }
            continue;
        }
        if (*(const unsigned char *)textCursor & 0x80) {
            *packetOut++ = *textCursor++;
        }
        *packetOut++ = *textCursor++;
    }
    *packetOut = 0;
}

/* Returns the text after a leading [...] group. Without a leading '[' it returns text itself. */
char *x3_textSkipBracketGroup(char *text) {
    char *closeBracket;
    char *afterGroup;

    afterGroup = text;
    if (*text != '[') {
        return afterGroup;
    }
    closeBracket = textFindCharOrEnd(text, ']');
    afterGroup = closeBracket;
    if (*closeBracket != 0) {
        afterGroup = closeBracket + 1;
    }
    return afterGroup;
}

/* Advances text past newlineCount literal \n sequences and stops at the terminator. */
char *x3_textSkipNewlines(char *text, s8 newlineCount) {
    if (newlineCount <= 0) {
        return text;
    }
    for (;;) {
        if (*text == 0) {
            return text;
        }
        if (*text == '\\' && text[1] == 'n') {
            text += 2;
            newlineCount--;
            if (newlineCount == 0) {
                break;
            }
        } else {
            text++;
        }
    }
    return text;
}

/* Returns the number of literal \n sequences in text. */
int x3_textCountNewlines(const char *text) {
    int newlineCount;

    newlineCount = 0;
    while (*text != 0) {
        if (*text == '\\') {
            if (text[1] == 'n') {
                newlineCount++;
            }
        }
        text++;
    }
    return newlineCount;
}

/* Copies the body of a <k...> tag from tagSource into tagBodyOut (0-terminated). Returns 1 when tagSource starts with
 * <k, else 0. */
int x3_textCopyKTag(char *tagBodyOut, const char *tagSource) {
    if (tagSource[0] != '<' || tagSource[1] != 'k') {
        return 0;
    }
    tagSource += 2;
    while (*tagSource != '>') {
        *tagBodyOut++ = *tagSource++;
    }
    *tagBodyOut = 0;
    return 1;
}

/* Ages the 7 window bytes by one step: each positive (signed) byte is decremented. */
void x3_textAgeWindow(TextReveal *window) {
    s32 i;

    for (i = 0; i < 7; i++) {
        if ((s8)window->fade[i] > 0) {
            window->fade[i] = window->fade[i] - 1;
        }
    }
}

/* The tag list of the reveal. */
static TextPacketEntry textPacketList[TEXT_PACKET_LIST_ENTRIES];

TextPacketEntry *x3_textPacketListArea(void) {
    return textPacketList;
}

/* Where textScanTags writes the next tag, or null while no list is being filled. */
static TextPacketEntry *packetWriteCursor;

/* Makes writeCursor the current write position and clears its kind. A null cursor is stored as is. */
void x3_packetBufferSetCurrent(TextPacketEntry *writeCursor) {
    packetWriteCursor = writeCursor;
    if (writeCursor != 0) {
        writeCursor->packetKind = 0;
    }
}

static char *packetSpanAdvance(char *cursor, char *textEnd, TextReveal *window, s32 advance);

/* Advances the reveal with packetSpanAdvance and updates the 7 window bytes: speed 0 clears them; otherwise, when the
 * position moved, they shift down by half the span and the vacated tail becomes 3. Returns the new position. */
char *x3_packetSpanUpdate(char *position, char *textEnd, TextReveal *window, s32 advance) {
    s32 windowShift;
    u8 *windowStart;
    s32 spanLength;
    char *limit;
    char *startPosition;

    windowStart = window->fade;
    startPosition = position;
    window->requestedRows = 0;
    limit = packetSpanAdvance(position, textEnd, window, advance);
    if (window->speed == 0 || advance == 3) {
        memset(windowStart, 0, 7);
    } else if (startPosition < limit) {
        spanLength = (s32)(limit - startPosition);
        windowShift = spanLength >> 1;
        if (windowShift < 7) {
            memmove(windowStart, windowStart + windowShift, 7 - windowShift);
            memset((windowStart - windowShift) + 7, 3, windowShift);
        } else {
            memset(windowStart, 3, 7);
        }
    }
    return limit;
}

/* Returns the position after the next '>' (or the terminator when there is none). */
char *x3_textSkipTag(char *text) {
    char *cursor;

    for (cursor = text;; cursor++) {
        if (*cursor == 0) {
            return cursor;
        }
        if (*cursor == '>') {
            break;
        }
    }
    return cursor + 1;
}

/* Appends a button tag (kind 2) with its position and button number and clears the kind of the entry after it. Does
 * nothing while no list is being filled. */
static void packetAppendTagEntry(const char *tag, s32 buttonNumber) {
    if (packetWriteCursor != 0) {
        packetWriteCursor->packetKind = 2;
        packetWriteCursor->textPosition = tag;
        packetWriteCursor->buttonNumber = buttonNumber;
        packetWriteCursor++;
        packetWriteCursor->packetKind = 0;
    }
}

/* Returns 1 when text starts with a literal \n sequence, else 0. */
s32 x3_textIsNewlineEscape(const char *text) {
    if (text[0] == '\\') {
        if (text[1] == 'n') {
            return 1;
        }
    }
    return 0;
}

/* Returns text + 2, the place after a literal \n. */
char *x3_packetSlotAfterHeader(char *text) {
    return text + 2;
}

/* Returns text + 1 when text starts with '[', else null. */
char *x3_textSkipOpenBracket(char *text) {
    return *text != '[' ? 0 : text + 1;
}

/* Returns the position of the first '>' in text. */
char *x3_textFindCloseAngle(char *text) {
    return textFindCharOrEnd(text, '>');
}

/* The blend codes that fade the newest characters in, by the window byte (0 for none, then the faintest first). */
static const char *const textWindowTagStrings[6] = {"", textWindowTagStrA, textWindowTagStrB, textWindowTagStrC,
                                                    textWindowTagStrC, 0};

/* Writes the blend code that the window byte of the character at windowBegin selects: the half distance to windowEnd
 * picks the byte. Returns packetOut + 4 after a write, packetOut when nothing is written. */
static char *textWindowTagWrite(char *packetOut, const char *windowBegin, const char *windowEnd, const char *window) {
    s32 windowIndex;
    s8 windowTag;

    windowIndex = (s32)(windowEnd - windowBegin + 1) >> 1;
    if (windowIndex <= 0) {
        return (char *)packetOut;
    }
    if (windowIndex >= 7) {
        return (char *)packetOut;
    }
    windowIndex = 7 - windowIndex;
    windowTag = window[windowIndex];
    if (windowTag <= 0) {
        return (char *)packetOut;
    }
    strcpy(packetOut, textWindowTagStrings[windowTag]);
    return (char *)packetOut + 4;
}

/* Returns the position of the first ']' in text. */
char *x3_textFindCloseBracket(char *text) {
    return textFindCharOrEnd(text, ']');
}

int x3_xglFontGetStringWidth(const char *text);

/* The longest keyword label the measuring copy holds: the header codes and the label. */
#define TEXT_K_TAG_BYTES 0x100

/* Writes the space of the <k...> tag at text: the label is measured after the header codes, in the place where the
 * width steps are written next, and the steps leave its width plus 19 pixels. Returns the place after the last step.
 * PORT: the label is measured in a buffer of its own. The original measured it in the output after the 4 bytes of a
 * step, which the steps then wrote over. */
static char *textWriteKTag(char *packetOut, const char *text) {
    char measured[TEXT_K_TAG_BYTES];
    const char *tagBody;
    const char *tagBodyEnd;
    char *tagNameEnd;
    s32 length;

    tagBody = text + 2;
    tagBodyEnd = tagBody;
    if (*tagBody != '>') {
        do {
            tagBodyEnd = (const char *)x3_xglFontCopyTextUnit(0, (const char *)tagBodyEnd, 0);
        } while (*tagBodyEnd != '>');
    }
    memcpy(measured, textHeaderPacket, TEXT_HEADER_BYTES);
    tagNameEnd = (char *)textFindCharOrEnd((char *)measured, 0);
    length = (s32)(tagBodyEnd - tagBody);
    if (length > (s32)(sizeof(measured) - 1 - (size_t)(tagNameEnd - measured))) {
        length = (s32)(sizeof(measured) - 1 - (size_t)(tagNameEnd - measured));
    }
    memcpy(tagNameEnd, tagBody, length);
    tagNameEnd += length;
    *tagNameEnd = 0;
    length = x3_xglFontGetStringWidth(measured) + 19;
    while (length >= 256) {
        memcpy(packetOut, textWidthStepPacket, TEXT_WIDTH_BYTES);
        packetOut += TEXT_WIDTH_STEP;
        length -= 255;
    }
    memcpy(packetOut, textWidthEndPacket, TEXT_WIDTH_BYTES);
    packetOut[3] = length;
    return packetOut + TEXT_WIDTH_STEP;
}

/* Writes the space of a button symbol and returns its terminator. */
static char *textWriteSymbolPacket(char *packetOut) {
    memcpy(packetOut, textSymbolPacket, TEXT_WIDTH_BYTES);
    return (char *)textFindCharOrEnd((char *)packetOut, 0);
}

/* Writes the space of a shoulder button and returns its terminator. */
static char *textWriteLRPacket(char *packetOut) {
    memcpy(packetOut, textLRPacket, TEXT_WIDTH_BYTES);
    return (char *)textFindCharOrEnd((char *)packetOut, 0);
}

static char *textScanTags(char *scanText, char *scanEnd, TextReveal *window, s32 scanMode);
static s32 packetTableGet(s32 packetTableKey);

/* What the reveal takes off its budget each frame: 20 normally, 60 while CIRCLE is held and 20 on a press. */
static const s32 gPacketSpanStepTable[4] = {20, 60, 20, 0};

/* Advances the text cursor over one step of the reveal: skips <w> tags, takes text units and returns the stop
 * position. The budget is reduced by gPacketSpanStepTable[advance]. */
static char *packetSpanAdvance(char *cursor, char *textEnd, TextReveal *window, s32 advance) {
    s32 currentChar;

    if (window->stopped != 0) {
        return cursor;
    }
    if (cursor >= textEnd) {
        window->budget = 0;
        return textEnd;
    }
    window->budget -= (unsigned short)gPacketSpanStepTable[advance];
    if ((advance == 2 || advance == 3) && window->budget > 0) {
        window->budget = 0;
    }
    if (advance != 3 && window->speed != 0 && window->budget > 0) {
        return cursor;
    }
    if (*cursor == 0) {
        window->budget = 0;
        return cursor;
    }
    do {
        currentChar = *cursor;
        if (currentChar == '<') {
            if (cursor[1] == 'w') {
                cursor = x3_textSkipTag(cursor);
            }
        }
        if (currentChar != '<' || *cursor != currentChar) {
            cursor = (char *)x3_xglFontCopyTextUnit(0, (const char *)cursor, 0);
            window->budget += packetTableGet(window->speed);
        }
        cursor = textScanTags(cursor, textEnd, window, advance);
        if (cursor >= textEnd || *cursor == 0) {
            window->budget = 0;
            return cursor >= textEnd ? textEnd : cursor;
        }
    } while ((advance == 3 && window->stopped == 0) || window->speed == 0 ||
             (window->budget <= 0 && window->stopped == 0));
    if ((advance == 2 || advance == 3) && window->budget > 0) {
        window->budget = 0;
    }
    return cursor;
}

static void packetEntryAppend(const char *tag);

/* Reads the <...> tags at scanText, up to the first plain character or the end. <w> (mode 0) sets the budget to its
 * number times 20 and returns at once; <s>, <f>, <k> and <l> set the reveal fields or append a keyword label; the
 * button tags (the four button symbols and L1, L2, R1, R2) append the button numbers 0 to 7. \n and $ commands are
 * stepped over. Returns the position where the scan stopped. */
static char *textScanTags(char *scanText, char *scanEnd, TextReveal *window, s32 scanMode) {
    s8 tagCode;

    while (*scanText != 0 && scanText < scanEnd) {
        if (*scanText == '<') {
            tagCode = scanText[1];
            if (tagCode == 'w') {
                if (scanMode == 0) {
                    window->budget = tagNumber(scanText) * 20;
                    return scanText;
                }
            } else if (tagCode == 's') {
                window->speed = tagNumber(scanText);
            } else if (tagCode == 'f') {
                window->stopped = 1;
            } else if (tagCode == 'k') {
                packetEntryAppend(scanText);
            } else if (tagCode == 'l') {
                window->requestedRows = tagNumber(scanText);
            } else if ((u8)scanText[1] == 0xA1 && (u8)scanText[2] == 0xFB) {
                packetAppendTagEntry(scanText, 0);
            } else if ((u8)scanText[1] == 0xA1 && (u8)scanText[2] == 0xDF) {
                packetAppendTagEntry(scanText, 1);
            } else if ((u8)scanText[1] == 0xA2 && (u8)scanText[2] == 0xA4) {
                packetAppendTagEntry(scanText, 2);
            } else if ((u8)scanText[1] == 0xA2 && (u8)scanText[2] == 0xA2) {
                packetAppendTagEntry(scanText, 3);
            } else if (scanText[1] == 'L' && scanText[2] == '1') {
                packetAppendTagEntry(scanText, 4);
            } else if (scanText[1] == 'L' && scanText[2] == '2') {
                packetAppendTagEntry(scanText, 5);
            } else if (scanText[1] == 'R' && scanText[2] == '1') {
                packetAppendTagEntry(scanText, 6);
            } else if (scanText[1] == 'R' && scanText[2] == '2') {
                packetAppendTagEntry(scanText, 7);
            }
            scanText = x3_textSkipTag(scanText);
        } else if (*scanText == '\\' && scanText[1] == 'n') {
            scanText += 2;
        } else if (*scanText == '$') {
            scanText = (char *)x3_xglFontCopyTextUnit(0, (const char *)scanText, 0);
        } else {
            break;
        }
    }
    return scanText;
}

/* The budget one revealed unit adds, by the speed of <s>. */
#define PACKET_WINDOW_STEPS 10
static const s32 gPacketWindowStepTable[PACKET_WINDOW_STEPS] = {1, 1, 3, 6, 10, 15, 20, 30, 45, 150};

/* Returns gPacketWindowStepTable[key]. A negative key uses index 1. A key of 9 or more used index 0x96 in the original,
 * past the 10 entries of the table. */
static s32 packetTableGet(s32 packetTableKey) {
    if (packetTableKey < 0) {
        packetTableKey = 1;
    }
    if (packetTableKey >= 9) {
        /* B10: a speed of 9 or more in <s> read word 0x96 of the table, past its end. The port takes the
         * last entry, which the speed 9 names. */
        X3_ORIGINAL_DEFECT(B10, "a reveal speed of 9 or more read past its table");
        packetTableKey = PACKET_WINDOW_STEPS - 1;
    }
    return gPacketWindowStepTable[packetTableKey];
}

/* Appends a keyword label (kind 1) with its position and clears the kind of the entry after it. Does nothing while no
 * list is being filled. */
static void packetEntryAppend(const char *tag) {
    if (packetWriteCursor != 0) {
        packetWriteCursor->packetKind = 1;
        packetWriteCursor->textPosition = tag;
        packetWriteCursor++;
        packetWriteCursor->packetKind = 0;
    }
}

s8 x3_gTextBalloonMode = 0;
s8 x3_gTextInactiveTint = 0;
short x3_gTextDrawStateShort = 0;
s32 x3_gTextDrawStateWord = 0;

