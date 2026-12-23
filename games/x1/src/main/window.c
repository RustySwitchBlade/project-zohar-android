#include "common.h"
#include "shared.h"
#include "main/init_vm.h"
#include "main/jni.h"
#include "main/tslider_create.h"
#include "main/twsys_init.h"
#include "x1_script_mem.h"
#include "x1_utic_question.h"

/*
 * The natives of xeno/util/Window. Every native receives the calling script thread, the
 * argument slots and the result slot (include/main/jni.h). For an instance method
 * arguments[0] is the window and the declared parameters follow.
 *
 * A Window object is the record of a text window of the toolkit itself (TComponent,
 * main/twsys_init.h): Window.create takes a record from the toolkit and writes the class
 * word into it. The toolkit keeps its records in the game's range, so a slot holds the
 * record's reference.
 *
 * The original followed a null window in every native but the two print forms. Here a
 * native that is called on a null window, or on a reference that names no window record,
 * does nothing.
 */

/* Window.create(int) kind: which layout initialiser (TWIN_initCF or TWIN_initScene) prepares the window. */
#define WINDOW_KIND_CF 0
#define WINDOW_KIND_SCENE 1
#define WINDOW_BUFFER_SIZE 0x40 /* command string built for MSG_print2 */

const char x1_windowClearCommand[] = "/[clear()]";

const char x1_windowCloseCommand[] = "/[close()]";

const char x1_windowWaitKeyCommandFormat[] = "/[waitkey(%d)]";

const char x1_windowWaitCommandFormat[] = "/[wait(%d)]";

const char x1_windowCloseWaitKeyCommand[] = "/[waitkey(0);close()]";

/* The window record of the Window object in a slot. */
static TComponent *windowOf(const VMSlot *slot) {
    return x1_JNI_objectFromRef(x1_slotRef(slot), sizeof(TComponent));
}

/* Returns the window's close state and clears it. */
void x1_Java_xeno_util_Window_getSignal__(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);
    short signal;

    if (window == 0) {
        result[0].i = 0;
        return;
    }
    signal = (short)window->closeState;
    window->closeState = 0;
    result[0].i = signal;
}

/* Window.signal(int): stores the low halfword of the value as the window's close state. */
void x1_Java_xeno_util_Window_signal__I(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);

    if (window != 0) {
        window->closeState = arguments[1].c;
    }
}

void x1_Java_xeno_util_Window_clear__(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);

    if (window != 0) {
        x1_MSG_print2(window, x1_windowClearCommand, -1);
    }
}

void x1_Java_xeno_util_Window_close__(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);

    if (window != 0) {
        x1_MSG_print2(window, x1_windowCloseCommand, -1);
    }
}

void x1_Java_xeno_util_Window_waitkey__I(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);
    char buffer[WINDOW_BUFFER_SIZE];

    if (window != 0) {
        snprintf(buffer, sizeof(buffer), x1_windowWaitKeyCommandFormat, arguments[1].i);
        x1_MSG_print2(window, buffer, -1);
    }
}

void x1_Java_xeno_util_Window_wait__I(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);
    char buffer[WINDOW_BUFFER_SIZE];

    if (window != 0) {
        snprintf(buffer, sizeof(buffer), x1_windowWaitCommandFormat, arguments[1].i);
        x1_MSG_print2(window, buffer, -1);
    }
}

/*
 * Window.create(int kind): takes a text window from the toolkit, makes it an instance of
 * xeno/util/Window, initialises its layout for `kind`, and returns it. Null when the
 * toolkit has no window left, where the original wrote the class word through null.
 */
void x1_Java_xeno_util_Window_create__I(JThread *thread, VMSlot *arguments, VMSlot *result) {
    int kind = arguments[0].i;
    TComponent *window;
    zref reference;

    window = x1_TWIN_create2(-1);
    if (window == 0) {
        result[0].i = 0;
        return;
    }
    reference = x1_JNI_bindRecord(window, x1_classJava_xeno_util_Window);
    switch (kind) {
    case WINDOW_KIND_CF: x1_TWIN_initCF(window); break;
    case WINDOW_KIND_SCENE: x1_TWIN_initScene(window); break;
    }
    x1_slotSetRef(&result[0], reference);
}

/* Window.setSize(int, int): the low byte of the first value is the line count and that of
 * the second the layout offset. */
void x1_Java_xeno_util_Window_setSize__II(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);
    unsigned char second;

    if (window == 0) {
        return;
    }
    second = arguments[2].b;
    window->layout_offset = second;
    window->line_count = arguments[1].b;
    x1_TWIN_init2(window);
}

/* Moves the window to the integer position (x, y) and clears its follow-owner flag. */
void x1_Java_xeno_util_Window_setLocation__II(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);

    if (window == 0) {
        return;
    }
    window->flags &= ~TCOMP_FLAG_FOLLOW_OWNER;
    window->x = (float)arguments[1].i;
    window->y = (float)arguments[2].i;
}

/* Window.print(String): prints the bytes of the string, which carry their count. */
void x1_Java_xeno_util_Window_print__Ljava_lang_String_(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);
    zref string = x1_slotRef(&arguments[1]);

    if (window != 0 && string != 0) {
        int length;
        const char *bytes = x1_JNI_getStringBytes(string, &length);

        if (bytes != 0) {
            x1_MSG_print2(window, bytes, length);
        }
    }
}

/* Window.print(String[], int): prints each string of the array to the window, in order. The
 * int is not used. A null element, which the original followed, is passed over. */
void x1_Java_xeno_util_Window_print__aLjava_lang_String_I(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);
    VMArrayHeader *array = x1_JNI_objectFromRef(x1_slotRef(&arguments[1]), sizeof(VMArrayHeader));
    const zref *elements;
    unsigned int index;

    if (window == 0 || array == 0 || array->length <= 0) {
        return;
    }
    elements = x1_script_ref(array->data, (size_t)array->length * sizeof(zref));
    if (elements == 0) {
        return;
    }
    for (index = 0; index < (unsigned int)array->length; index++) {
        int length;
        const char *bytes = elements[index] != 0 ? x1_JNI_getStringBytes(elements[index], &length) : 0;

        if (bytes != 0) {
            x1_MSG_print2(window, bytes, length);
        }
    }
    /* PORT: an optional fix (ORIGINAL_DEFECTS.txt, C2). */
    x1_utic_question_printed(thread, window, elements, (unsigned int)array->length);
}

/* Empty native: does nothing. */
void x1_Java_xeno_util_Window_setName__Ljava_lang_String_(JThread *thread, VMSlot *arguments, VMSlot *result) {}

void x1_Java_xeno_util_Window_closeWaitKey__(JThread *thread, VMSlot *arguments, VMSlot *result) {
    TComponent *window = windowOf(&arguments[0]);

    if (window != 0) {
        x1_MSG_print2(window, x1_windowCloseWaitKeyCommand, -1);
    }
}
