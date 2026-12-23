/* The question of the U-TIC Card on a return visit to the U-TIC battleship (entry C2 of ORIGINAL_DEFECTS.txt).
 *
 * The script of the first visit, ST1050, ends the question with a wait for a button and a close. The script of the
 * return visit, ST1059, leaves both out: the window never closes, its Yes and No never open, and the player can do
 * nothing more. */
#ifndef X1_UTIC_QUESTION_H
#define X1_UTIC_QUESTION_H

#include "main/jni.h"

#ifdef __cplusplus
extern "C" {
#endif

struct TComponent;

/* Called by Window.print(String[], int) after it has printed the count strings. When the caller is the method of
 * ST1059 that asks the question and no string closes the window, prints the missing wait and close with
 * game.x1.fix.utic_card_question on, and reports C2 with it off. Does nothing for any other caller. */
void x1_utic_question_printed(const JThread *thread, struct TComponent *window, const zref *strings,
                              unsigned int count);

#ifdef __cplusplus
}
#endif

#endif
