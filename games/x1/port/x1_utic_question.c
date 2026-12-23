/* See x1_utic_question.h. */
#include "x1_utic_question.h"

#include <string.h>

#include "main/msg_init.h"
#include "x1_options.h"
#include "x1_original_defect.h"
#include "x1_script_debug.h"

/* ST1059.DefaultMenu opens a window, prints its argument, waits for the window to close and only then opens Yes and
 * No. The question of the card is the one text that the class gives it. */
static int asks_the_question(const JThread *thread) {
    const JavaMethod *caller = thread != 0 ? x1_script_debug_current_method(thread, 0) : 0;

    return caller != 0 && strcmp(x1_script_debug_class_name(caller), "ST1059") == 0 &&
           strcmp(x1_script_debug_method_name(caller), "DefaultMenu") == 0;
}

/* The tag is ASCII in every release, alone or after another one: /[close()], /[waitkey(0);close()]. The bytes of a
 * string carry their count. */
static int closes_window(zref string) {
    static const char tag[] = "close(";
    const int size = (int)sizeof(tag) - 1;
    int length = 0;
    int at;
    const char *bytes = string != 0 ? x1_JNI_getStringBytes(string, &length) : 0;

    if (bytes == 0)
        return 0;
    for (at = 0; at + size <= length; at++) {
        if (memcmp(bytes + at, tag, (size_t)size) == 0)
            return 1;
    }
    return 0;
}

void x1_utic_question_printed(const JThread *thread, struct TComponent *window, const zref *strings,
                              unsigned int count) {
    unsigned int index;

    if (window == 0 || strings == 0 || !asks_the_question(thread))
        return;
    for (index = 0; index < count; index++) {
        if (closes_window(strings[index]))
            return;
    }
    if (!x1_option(X1_OPTION_FIX_UTIC_CARD_QUESTION)) {
        X1_ORIGINAL_DEFECT(C2, "ST1059 prints the question of the U-TIC Card without its wait and close");
        return;
    }
    x1_MSG_print2(window, "/[waitkey(64)]/[close()]", -1); /* as ST1050 ends it */
}
