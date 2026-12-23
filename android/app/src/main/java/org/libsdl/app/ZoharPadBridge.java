package org.libsdl.app;

import android.view.KeyEvent;

/**
 * The on-screen gamepad as a joystick of the platform library, which then tells the program of it as
 * of any gamepad: the program's bindings, button symbols and profiles work as for a real one. In this
 * package because the library's entry points for joysticks are visible in it only.
 */
public final class ZoharPadBridge {
    /** An id no device of the system has (theirs are small numbers). */
    private static final int DEVICE = 0x5A4F4852;
    private static boolean sAdded;

    private ZoharPadBridge() {
    }

    /** Makes the joystick known, once the program runs. Further calls do nothing. */
    public static void add() {
        if (sAdded)
            return;
        sAdded = true;
        // The buttons of a standard gamepad without the guide button (bits as SDL_GamepadButton), and
        // six axes: left stick, right stick, left and right trigger.
        final int buttons = 0x7FDF;
        SDLControllerManager.nativeAddJoystick(DEVICE, "Zohar Touch Controls", "zohar-touch-controls", 0, 0,
                buttons, 6, 0x3F, 0, false, false);
        // A trigger's axis runs from -1 (let go) to 1 (pulled): at 0 the library takes it as half pulled.
        SDLControllerManager.onNativeJoy(DEVICE, 4, -1f);
        SDLControllerManager.onNativeJoy(DEVICE, 5, -1f);
    }

    public static void button(int keycode, boolean down) {
        add();
        android.util.Log.d("zohar", "touch pad: key " + keycode + (down ? " down" : " up"));
        if (down)
            SDLControllerManager.onNativePadDown(DEVICE, keycode);
        else
            SDLControllerManager.onNativePadUp(DEVICE, keycode);
    }

    /** axis: 0 and 1 the left stick, 2 and 3 the right stick, 4 and 5 the triggers (-1 let go, 1 pulled). */
    public static void axis(int axis, float value) {
        add();
        SDLControllerManager.onNativeJoy(DEVICE, axis, value);
    }

    /** The pointer of a mouse at a place of the window: the settings' pages follow it. */
    public static void pointerMove(float x, float y) {
        SDLActivity.onNativeMouse(0, android.view.MotionEvent.ACTION_HOVER_MOVE, x, y, false);
    }

    /** The mouse's first button pressed or let go at a place of the window. */
    public static void pointerButton(boolean down, float x, float y) {
        SDLActivity.onNativeMouse(down ? android.view.MotionEvent.BUTTON_PRIMARY : 0,
                down ? android.view.MotionEvent.ACTION_DOWN : android.view.MotionEvent.ACTION_UP, x, y, false);
    }

    /** A turn of the mouse's wheel, positive upward, in notches (parts of one count). */
    public static void wheel(float notches) {
        SDLActivity.onNativeMouse(0, android.view.MotionEvent.ACTION_SCROLL, 0f, notches, false);
    }

    /** A press and release of Escape, which opens and closes the program's settings over the game. */
    public static void escape() {
        SDLActivity.onNativeKeyDown(KeyEvent.KEYCODE_ESCAPE);
        SDLActivity.onNativeKeyUp(KeyEvent.KEYCODE_ESCAPE);
    }
}
