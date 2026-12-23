package io.github.projectzohar.android;

import android.content.Context;
import android.graphics.Canvas;
import android.graphics.DashPathEffect;
import android.graphics.LinearGradient;
import android.graphics.Paint;
import android.graphics.Path;
import android.graphics.RadialGradient;
import android.graphics.RectF;
import android.graphics.Shader;
import android.graphics.Typeface;
import android.view.HapticFeedbackConstants;
import android.view.KeyEvent;
import android.view.MotionEvent;
import android.view.View;
import android.view.ViewConfiguration;

import org.libsdl.app.ZoharPadBridge;

import java.util.ArrayList;
import java.util.List;

/**
 * The gamepad on the screen, over the game's picture: a directional pad, two sticks, the four face
 * buttons, the shoulder buttons and triggers, Select and Start, and at the top a small Zohar that opens
 * the program's settings over the game. Drawn as instruments of the game's world: dark blue glass,
 * pale cyan light in broken rings and brackets, the gold of the Zohar.
 *
 * While the settings are open only the Zohar shows, and a finger anywhere works the settings: a touch
 * is a click, a finger moved up or down turns the list as a wheel does, one moved sideways drags (a
 * slider).
 */
public final class TouchControls extends View {
    private static final int CYAN = 0x8FE0FF, DEEP = 0x061026, LIT = 0x1B4C8C, GOLD = 0xE8C36A;

    private static final int KIND_BUTTON = 0, KIND_DPAD = 1, KIND_STICK = 2, KIND_TRIGGER = 3, KIND_MENU = 4, KIND_MONITOR = 5;

    private static final class Control {
        int kind;
        float cx, cy, r;      // place and reach, in pixels
        float w, h;           // a plate's size (0 for a round control)
        boolean right;        // a plate of the right hand: its slant mirrors
        int keycode;          // a button's key
        int axis;             // a stick's first axis, a trigger's axis
        String label;         // a plate's text
        int symbol;           // a face button's sign: 1 triangle, 2 circle, 3 cross, 4 square
        int pointer = -1;     // the finger on it
        float dx, dy;         // a stick's place, -1 to 1
        int held;             // a directional pad's held directions (bits: up 1, down 2, left 4, right 8)
    }

    private final List<Control> mControls = new ArrayList<>();
    private boolean mMenuOpen;
    private final Paint mFill = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mLine = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Paint mText = new Paint(Paint.ANTI_ALIAS_FLAG);
    private final Path mPath = new Path();
    private final RectF mRect = new RectF();
    private float mUnit;
    private final float mSlop;

    // A finger on the settings: where it came down, where it was last, and what it has become.
    private static final int FINGER_NONE = 0, FINGER_DOWN = 1, FINGER_SCROLL = 2, FINGER_DRAG = 3;
    private int mFinger = FINGER_NONE;
    private float mDownX, mDownY, mLastY;

    // The monitor: the last second's figures, and whether it shows all of them or the pictures a second only.
    private float mFps, mGpuMs;
    private int mCpu, mMemory;
    private boolean mMonitorWide;
    private Control mMonitor;

    public TouchControls(Context context) {
        super(context);
        mLine.setStyle(Paint.Style.STROKE);
        mLine.setStrokeJoin(Paint.Join.ROUND);
        mLine.setStrokeCap(Paint.Cap.BUTT);
        mText.setTypeface(Typeface.create("sans-serif-condensed", Typeface.BOLD));
        mText.setTextAlign(Paint.Align.CENTER);
        mSlop = ViewConfiguration.get(context).getScaledTouchSlop() * 1.5f;
        // The gamepad is made known to the program before the first touch: a press that arrives together
        // with the gamepad itself stays held in the program.
        postDelayed(ZoharPadBridge::add, 3000);
    }

    /** The program's settings over the game are open (true) or closed. */
    public void setMenuOpen(boolean open) {
        if (mMenuOpen == open)
            return;
        mMenuOpen = open;
        releaseAll();
        mFinger = FINGER_NONE;
        invalidate();
    }

    /** The figures of the last second: pictures a second, the processor's percent, the card's time, memory. */
    public void setFigures(float fps, int cpu, float gpuMs, int memory) {
        mFps = fps;
        mCpu = cpu;
        mGpuMs = gpuMs;
        mMemory = memory;
        invalidate();
    }

    private void layoutMonitor() {
        if (mMonitor == null)
            return;
        final float u = mUnit;
        mMonitor.w = (mMonitorWide ? 27f : 15f) * u;
        mMonitor.h = (mMonitorWide ? 19.5f : 5.4f) * u;
        mMonitor.cx = getWidth() * 0.5f + 9f * u + mMonitor.w / 2;
        mMonitor.cy = 1.6f * u + mMonitor.h / 2;
        mMonitor.r = Math.max(mMonitor.w, mMonitor.h);
    }

    private Control add(int kind, float cx, float cy, float r) {
        Control c = new Control();
        c.kind = kind;
        c.cx = cx;
        c.cy = cy;
        c.r = r;
        mControls.add(c);
        return c;
    }

    private void face(float cx, float cy, float r, int keycode, int symbol) {
        Control c = add(KIND_BUTTON, cx, cy, r);
        c.keycode = keycode;
        c.symbol = symbol;
    }

    private void plate(int kind, float cx, float cy, float w, float h, boolean right, int keycode, int axis,
            String label) {
        Control c = add(kind, cx, cy, Math.max(w, h) * 0.58f);
        c.w = w;
        c.h = h;
        c.right = right;
        c.keycode = keycode;
        c.axis = axis;
        c.label = label;
    }

    @Override
    protected void onSizeChanged(int w, int h, int oldw, int oldh) {
        releaseAll();
        mControls.clear();
        final float u = Math.min(w, h) / 100f;
        mUnit = u;
        // Left hand: the directional pad at the edge, the left stick below it and toward the middle.
        add(KIND_DPAD, 18f * u, 45f * u, 14f * u);
        add(KIND_STICK, 45f * u, 79f * u, 13f * u).axis = 0;
        // Right hand: the face buttons at the edge, the right stick below them and toward the middle.
        final float fx = w - 19.5f * u, fy = 45f * u, step = 10.6f * u, r = 6.8f * u;
        face(fx, fy - step, r, KeyEvent.KEYCODE_BUTTON_Y, 1);
        face(fx + step, fy, r, KeyEvent.KEYCODE_BUTTON_B, 2);
        face(fx, fy + step, r, KeyEvent.KEYCODE_BUTTON_A, 3);
        face(fx - step, fy, r, KeyEvent.KEYCODE_BUTTON_X, 4);
        add(KIND_STICK, w - 45f * u, 79f * u, 13f * u).axis = 2;
        // The shoulders in a column at each upper corner: the trigger above, the button below.
        final float pw = 20f * u, ph = 9.2f * u;
        plate(KIND_TRIGGER, 12f * u, 6.6f * u, pw, ph, false, 0, 4, "L2");
        plate(KIND_BUTTON, 12f * u, 17.6f * u, pw, ph, false, KeyEvent.KEYCODE_BUTTON_L1, 0, "L1");
        plate(KIND_TRIGGER, w - 12f * u, 6.6f * u, pw, ph, true, 0, 5, "R2");
        plate(KIND_BUTTON, w - 12f * u, 17.6f * u, pw, ph, true, KeyEvent.KEYCODE_BUTTON_R1, 0, "R1");
        // Select and Start in the lower corners.
        plate(KIND_BUTTON, 11f * u, 93f * u, 18f * u, 7.6f * u, false, KeyEvent.KEYCODE_BUTTON_SELECT, 0, "SELECT");
        plate(KIND_BUTTON, w - 11f * u, 93f * u, 18f * u, 7.6f * u, true, KeyEvent.KEYCODE_BUTTON_START, 0, "START");
        // The Zohar at the top: the program's settings.
        add(KIND_MENU, 0.5f * w, 6.6f * u, 5.6f * u);
        // The monitor beside it: a touch opens it out or folds it.
        mMonitor = add(KIND_MONITOR, 0, 0, 0);
        layoutMonitor();
    }

    // ---- Touches on the gamepad ----

    private Control at(float x, float y) {
        Control best = null;
        float bestDistance = Float.MAX_VALUE;
        for (Control c : mControls) {
            if (mMenuOpen && c.kind != KIND_MENU && c.kind != KIND_MONITOR)
                continue;
            final float reach = c.kind == KIND_STICK ? c.r * 1.3f : c.r * 1.15f;
            final float d = (float) Math.hypot(x - c.cx, y - c.cy);
            final boolean inside = c.w > 0 ? Math.abs(x - c.cx) <= c.w * 0.56f && Math.abs(y - c.cy) <= c.h * 0.6f
                    : d <= reach;
            if (inside && d < bestDistance && c.pointer < 0) {
                best = c;
                bestDistance = d;
            }
        }
        return best;
    }

    private Control held(int pointer) {
        for (Control c : mControls) {
            if (c.pointer == pointer)
                return c;
        }
        return null;
    }

    private void setDirections(Control c, int now) {
        final int[] keys = {KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_DPAD_DOWN, KeyEvent.KEYCODE_DPAD_LEFT,
                KeyEvent.KEYCODE_DPAD_RIGHT};
        for (int i = 0; i < 4; i++) {
            final int bit = 1 << i;
            if ((now & bit) != (c.held & bit))
                ZoharPadBridge.button(keys[i], (now & bit) != 0);
        }
        c.held = now;
    }

    private void move(Control c, float x, float y) {
        final float dx = (x - c.cx) / c.r, dy = (y - c.cy) / c.r;
        if (c.kind == KIND_STICK) {
            final float length = (float) Math.hypot(dx, dy);
            final float scale = length > 1f ? 1f / length : 1f;
            c.dx = dx * scale;
            c.dy = dy * scale;
            ZoharPadBridge.axis(c.axis, c.dx);
            ZoharPadBridge.axis(c.axis + 1, c.dy);
        } else if (c.kind == KIND_DPAD) {
            int now = 0;
            if (Math.hypot(dx, dy) > 0.2) {
                // Eight ways: a direction holds within 67.5 degrees of its axis.
                final double angle = Math.atan2(dy, dx);
                final double limit = Math.cos(Math.toRadians(67.5));
                if (Math.sin(angle) < -limit) now |= 1;
                if (Math.sin(angle) > limit) now |= 2;
                if (Math.cos(angle) < -limit) now |= 4;
                if (Math.cos(angle) > limit) now |= 8;
            }
            setDirections(c, now);
        }
    }

    private void press(Control c, int pointer, float x, float y) {
        c.pointer = pointer;
        performHapticFeedback(HapticFeedbackConstants.VIRTUAL_KEY);
        if (c.kind == KIND_BUTTON)
            ZoharPadBridge.button(c.keycode, true);
        else if (c.kind == KIND_TRIGGER)
            ZoharPadBridge.axis(c.axis, 1f);
        else if (c.kind == KIND_MENU)
            ZoharPadBridge.escape();
        else if (c.kind == KIND_MONITOR) {
            mMonitorWide = !mMonitorWide;
            layoutMonitor();
        } else
            move(c, x, y);
    }

    private void release(Control c) {
        c.pointer = -1;
        if (c.kind == KIND_BUTTON)
            ZoharPadBridge.button(c.keycode, false);
        else if (c.kind == KIND_TRIGGER)
            ZoharPadBridge.axis(c.axis, -1f);
        else if (c.kind == KIND_STICK) {
            c.dx = c.dy = 0f;
            ZoharPadBridge.axis(c.axis, 0f);
            ZoharPadBridge.axis(c.axis + 1, 0f);
        } else if (c.kind == KIND_DPAD)
            setDirections(c, 0);
    }

    private void releaseAll() {
        for (Control c : mControls) {
            if (c.pointer >= 0)
                release(c);
        }
    }

    // ---- A finger on the settings ----

    private boolean settingsTouch(MotionEvent event) {
        final float x = event.getX(), y = event.getY();
        switch (event.getActionMasked()) {
        case MotionEvent.ACTION_DOWN:
            mFinger = FINGER_DOWN;
            mDownX = x;
            mDownY = mLastY = y;
            ZoharPadBridge.pointerMove(x, y);
            break;
        case MotionEvent.ACTION_MOVE:
            if (mFinger == FINGER_DOWN) {
                final float dx = Math.abs(x - mDownX), dy = Math.abs(y - mDownY);
                if (dy > mSlop && dy >= dx) {
                    mFinger = FINGER_SCROLL;
                    mLastY = y;
                } else if (dx > mSlop) {
                    mFinger = FINGER_DRAG;
                    ZoharPadBridge.pointerButton(true, mDownX, mDownY);
                }
            }
            if (mFinger == FINGER_SCROLL) {
                // The list follows the finger: a notch of the wheel for every few rows of pixels.
                ZoharPadBridge.wheel((y - mLastY) / (mUnit * 4.5f));
                mLastY = y;
            } else if (mFinger == FINGER_DRAG) {
                ZoharPadBridge.pointerMove(x, y);
            }
            break;
        case MotionEvent.ACTION_UP:
            if (mFinger == FINGER_DOWN) {
                ZoharPadBridge.pointerButton(true, mDownX, mDownY);
                ZoharPadBridge.pointerButton(false, mDownX, mDownY);
            } else if (mFinger == FINGER_DRAG) {
                ZoharPadBridge.pointerButton(false, x, y);
            }
            mFinger = FINGER_NONE;
            break;
        case MotionEvent.ACTION_CANCEL:
            if (mFinger == FINGER_DRAG)
                ZoharPadBridge.pointerButton(false, x, y);
            mFinger = FINGER_NONE;
            break;
        default:
            break;
        }
        return true;
    }

    @Override
    public boolean onTouchEvent(MotionEvent event) {
        final int action = event.getActionMasked();
        final int index = event.getActionIndex();
        // With the settings open every finger works them, but one that comes down on the Zohar.
        if (mMenuOpen && (mFinger != FINGER_NONE || (action == MotionEvent.ACTION_DOWN && at(event.getX(), event.getY()) == null)))
            return settingsTouch(event);
        switch (action) {
        case MotionEvent.ACTION_DOWN:
        case MotionEvent.ACTION_POINTER_DOWN: {
            final Control c = at(event.getX(index), event.getY(index));
            if (c == null) {
                // A first finger beside every control goes on to the program.
                if (action == MotionEvent.ACTION_DOWN)
                    return false;
                break;
            }
            press(c, event.getPointerId(index), event.getX(index), event.getY(index));
            break;
        }
        case MotionEvent.ACTION_MOVE:
            for (int i = 0; i < event.getPointerCount(); i++) {
                final Control c = held(event.getPointerId(i));
                if (c != null && (c.kind == KIND_STICK || c.kind == KIND_DPAD))
                    move(c, event.getX(i), event.getY(i));
            }
            break;
        case MotionEvent.ACTION_UP:
        case MotionEvent.ACTION_POINTER_UP: {
            final Control c = held(event.getPointerId(index));
            if (c != null)
                release(c);
            break;
        }
        case MotionEvent.ACTION_CANCEL:
            releaseAll();
            break;
        default:
            break;
        }
        invalidate();
        return true;
    }

    // ---- Drawing ----

    private static int argb(int alpha, int rgb) {
        return (alpha << 24) | rgb;
    }

    /** A line drawn twice: wide and faint below, thin and bright above, as light that spreads. */
    private void glow(Canvas canvas, Path path, int rgb, int alpha, float width) {
        mLine.setPathEffect(null);
        mLine.setColor(argb(alpha / 5, rgb));
        mLine.setStrokeWidth(width * 3.6f);
        canvas.drawPath(path, mLine);
        mLine.setColor(argb(alpha, rgb));
        mLine.setStrokeWidth(width);
        canvas.drawPath(path, mLine);
    }

    private void glowCircle(Canvas canvas, float cx, float cy, float r, int rgb, int alpha, float width) {
        mPath.rewind();
        mPath.addCircle(cx, cy, r, Path.Direction.CW);
        glow(canvas, mPath, rgb, alpha, width);
    }

    /** A ring broken into arcs, turned by a start angle. */
    private void brokenRing(Canvas canvas, float cx, float cy, float r, int parts, float gapDegrees, float start,
            int rgb, int alpha, float width) {
        mRect.set(cx - r, cy - r, cx + r, cy + r);
        mLine.setPathEffect(null);
        mLine.setColor(argb(alpha, rgb));
        mLine.setStrokeWidth(width);
        final float sweep = 360f / parts - gapDegrees;
        for (int i = 0; i < parts; i++)
            canvas.drawArc(mRect, start + i * 360f / parts + gapDegrees / 2, sweep, false, mLine);
    }

    private void glass(Canvas canvas, float cx, float cy, float r, boolean pressed) {
        mFill.setShader(new RadialGradient(cx, cy - r * 0.35f, r * 1.25f,
                argb(pressed ? 0x9A : 0x52, pressed ? LIT : 0x12305E), argb(pressed ? 0x70 : 0x46, DEEP),
                Shader.TileMode.CLAMP));
        canvas.drawCircle(cx, cy, r, mFill);
        mFill.setShader(null);
    }

    private void drawFace(Canvas canvas, Control c) {
        final boolean pressed = c.pointer >= 0;
        final float u = mUnit;
        glass(canvas, c.cx, c.cy, c.r * 0.88f, pressed);
        glowCircle(canvas, c.cx, c.cy, c.r * 0.88f, CYAN, pressed ? 0xF0 : 0x8C, u * 0.24f);
        // An outer ring in three arcs, and a short mark toward the middle of the four.
        brokenRing(canvas, c.cx, c.cy, c.r * 1.06f, 3, 34f, c.symbol * 90f - 150f, CYAN, pressed ? 0xE0 : 0x58, u * 0.3f);
        // The console's four signs, in its colours paled toward the interface's light.
        final int[] colours = {0, 0x7FF0CC, 0xFF8FA3, 0x8FBCFF, 0xEDA8F5};
        final int rgb = colours[c.symbol];
        final float s = c.r * 0.40f;
        mPath.rewind();
        switch (c.symbol) {
        case 1:
            mPath.moveTo(c.cx, c.cy - s * 1.1f);
            mPath.lineTo(c.cx + s * 1.1f, c.cy + s * 0.8f);
            mPath.lineTo(c.cx - s * 1.1f, c.cy + s * 0.8f);
            mPath.close();
            break;
        case 2:
            mPath.addCircle(c.cx, c.cy, s, Path.Direction.CW);
            break;
        case 3:
            mPath.moveTo(c.cx - s * 0.88f, c.cy - s * 0.88f);
            mPath.lineTo(c.cx + s * 0.88f, c.cy + s * 0.88f);
            mPath.moveTo(c.cx - s * 0.88f, c.cy + s * 0.88f);
            mPath.lineTo(c.cx + s * 0.88f, c.cy - s * 0.88f);
            break;
        default:
            mPath.addRect(c.cx - s * 0.86f, c.cy - s * 0.86f, c.cx + s * 0.86f, c.cy + s * 0.86f, Path.Direction.CW);
            break;
        }
        glow(canvas, mPath, rgb, pressed ? 0xFF : 0xC8, u * 0.5f);
    }

    /** A slanted plate with a bright bar on its outer side and a corner bracket. */
    private void drawPlate(Canvas canvas, Control c) {
        final boolean pressed = c.pointer >= 0;
        final float u = mUnit, left = c.cx - c.w / 2, right = c.cx + c.w / 2, top = c.cy - c.h / 2,
                bottom = c.cy + c.h / 2, slant = c.h * 0.36f, m = c.right ? -1f : 1f;
        // The plate leans away from its edge of the screen.
        final float ax = c.right ? right : left, bx = c.right ? left : right;
        mPath.rewind();
        mPath.moveTo(ax, top);
        mPath.lineTo(bx - m * slant, top);
        mPath.lineTo(bx, top + slant);
        mPath.lineTo(bx, bottom);
        mPath.lineTo(ax + m * slant, bottom);
        mPath.lineTo(ax, bottom - slant);
        mPath.close();
        mFill.setShader(new LinearGradient(0, top, 0, bottom, argb(pressed ? 0x9A : 0x58, pressed ? LIT : 0x12305E),
                argb(pressed ? 0x70 : 0x46, DEEP), Shader.TileMode.CLAMP));
        canvas.drawPath(mPath, mFill);
        mFill.setShader(null);
        glow(canvas, mPath, CYAN, pressed ? 0xF0 : 0x80, u * 0.24f);
        // The bar of light on the outer side, and three short marks beside the text.
        mFill.setColor(argb(pressed ? 0xFF : 0xB0, CYAN));
        final float bar = c.h * 0.14f;
        canvas.drawRect(Math.min(ax, ax + m * bar), top + slant * 0.2f, Math.max(ax, ax + m * bar),
                bottom - slant * 1.2f, mFill);
        mLine.setColor(argb(pressed ? 0xD0 : 0x60, CYAN));
        mLine.setStrokeWidth(u * 0.2f);
        for (int i = 0; i < 3; i++) {
            final float x = bx - m * (slant * 0.5f + c.h * 0.16f * (i + 1));
            canvas.drawLine(x, bottom - c.h * 0.2f, x + m * c.h * 0.1f, bottom - c.h * 0.34f, mLine);
        }
        mText.setColor(argb(pressed ? 0xFF : 0xC0, 0xD8F4FF));
        mText.setTextSize(c.h * (c.label.length() > 2 ? 0.40f : 0.50f));
        mText.setLetterSpacing(0.16f);
        canvas.drawText(c.label, c.cx + m * c.h * 0.05f, c.cy - (mText.ascent() + mText.descent()) / 2, mText);
    }

    private void drawDpad(Canvas canvas, Control c) {
        final float u = mUnit, arm = c.r, half = c.r * 0.30f, inner = c.r * 0.30f;
        // A ring in four arcs behind the arms, as of a sight.
        brokenRing(canvas, c.cx, c.cy, c.r * 1.08f, 4, 46f, 45f, CYAN, 0x50, u * 0.26f);
        final float[][] ways = {{0, -1}, {0, 1}, {-1, 0}, {1, 0}};
        for (int i = 0; i < 4; i++) {
            final boolean on = (c.held & (1 << i)) != 0;
            final float wx = ways[i][0], wy = ways[i][1], px = -wy, py = wx; // along the arm, and across it
            // An arm: a plate from the core outward whose outer end comes to a blunt point.
            mPath.rewind();
            mPath.moveTo(c.cx + wx * inner + px * half, c.cy + wy * inner + py * half);
            mPath.lineTo(c.cx + wx * arm * 0.82f + px * half, c.cy + wy * arm * 0.82f + py * half);
            mPath.lineTo(c.cx + wx * arm + px * half * 0.45f, c.cy + wy * arm + py * half * 0.45f);
            mPath.lineTo(c.cx + wx * arm - px * half * 0.45f, c.cy + wy * arm - py * half * 0.45f);
            mPath.lineTo(c.cx + wx * arm * 0.82f - px * half, c.cy + wy * arm * 0.82f - py * half);
            mPath.lineTo(c.cx + wx * inner - px * half, c.cy + wy * inner - py * half);
            mPath.lineTo(c.cx + wx * inner * 0.55f, c.cy + wy * inner * 0.55f);
            mPath.close();
            mFill.setColor(argb(on ? 0x9A : 0x4C, on ? LIT : 0x0C2148));
            canvas.drawPath(mPath, mFill);
            glow(canvas, mPath, CYAN, on ? 0xF0 : 0x80, u * 0.24f);
            // Two chevrons that point outward.
            for (int k = 0; k < 2; k++) {
                final float at = arm * (0.52f + 0.17f * k), t = half * 0.5f;
                mPath.rewind();
                mPath.moveTo(c.cx + wx * (at - t * 0.7f) + px * t, c.cy + wy * (at - t * 0.7f) + py * t);
                mPath.lineTo(c.cx + wx * at, c.cy + wy * at);
                mPath.lineTo(c.cx + wx * (at - t * 0.7f) - px * t, c.cy + wy * (at - t * 0.7f) - py * t);
                glow(canvas, mPath, on ? 0xFFFFFF : CYAN, on ? 0xFF : (k == 0 ? 0x70 : 0xB0), u * 0.32f);
            }
        }
        // The core: a small diamond.
        mPath.rewind();
        mPath.moveTo(c.cx, c.cy - inner * 0.42f);
        mPath.lineTo(c.cx + inner * 0.42f, c.cy);
        mPath.lineTo(c.cx, c.cy + inner * 0.42f);
        mPath.lineTo(c.cx - inner * 0.42f, c.cy);
        mPath.close();
        mFill.setColor(argb(c.held != 0 ? 0xF0 : 0x90, CYAN));
        canvas.drawPath(mPath, mFill);
    }

    private void drawStick(Canvas canvas, Control c) {
        final boolean pressed = c.pointer >= 0;
        final float u = mUnit;
        mFill.setShader(null);
        mFill.setColor(argb(0x2C, DEEP));
        canvas.drawCircle(c.cx, c.cy, c.r, mFill);
        // The well: an outer ring in arcs, a dashed ring inside it, and marks at the four ways.
        brokenRing(canvas, c.cx, c.cy, c.r, 4, 18f, 45f, CYAN, pressed ? 0xC0 : 0x70, u * 0.3f);
        mLine.setPathEffect(new DashPathEffect(new float[] {u * 0.5f, u * 1.1f}, 0));
        mLine.setColor(argb(0x58, CYAN));
        mLine.setStrokeWidth(u * 0.22f);
        canvas.drawCircle(c.cx, c.cy, c.r * 0.78f, mLine);
        mLine.setPathEffect(null);
        for (int i = 0; i < 4; i++) {
            final double a = Math.PI / 2 * i;
            final float x = (float) Math.cos(a), y = (float) Math.sin(a);
            mLine.setColor(argb(0xA0, CYAN));
            mLine.setStrokeWidth(u * 0.3f);
            canvas.drawLine(c.cx + x * c.r * 0.90f, c.cy + y * c.r * 0.90f, c.cx + x * c.r * 1.08f, c.cy + y * c.r * 1.08f, mLine);
        }
        // Where the stick is pushed, the ring lights up over a quarter.
        if (pressed && Math.hypot(c.dx, c.dy) > 0.15) {
            final float angle = (float) Math.toDegrees(Math.atan2(c.dy, c.dx));
            mRect.set(c.cx - c.r, c.cy - c.r, c.cx + c.r, c.cy + c.r);
            mLine.setColor(argb(0x40, CYAN));
            mLine.setStrokeWidth(u * 1.4f);
            canvas.drawArc(mRect, angle - 40f, 80f, false, mLine);
            mLine.setColor(argb(0xFF, 0xFFFFFF));
            mLine.setStrokeWidth(u * 0.36f);
            canvas.drawArc(mRect, angle - 40f, 80f, false, mLine);
        }
        // The knob: glass, a ring, an inner ring in arcs that turns with the push, a point of light.
        final float kx = c.cx + c.dx * c.r * 0.58f, ky = c.cy + c.dy * c.r * 0.58f, kr = c.r * 0.47f;
        glass(canvas, kx, ky, kr, pressed);
        glowCircle(canvas, kx, ky, kr, CYAN, pressed ? 0xF0 : 0xA0, u * 0.28f);
        brokenRing(canvas, kx, ky, kr * 0.64f, 3, 40f, c.dx * 120f - 90f, CYAN, pressed ? 0xD0 : 0x70, u * 0.24f);
        mFill.setColor(argb(pressed ? 0xFF : 0xB0, 0xD8F4FF));
        canvas.drawCircle(kx, ky, kr * 0.13f, mFill);
    }

    /** The Zohar: an upright golden plate with rounded shoulders, a slit and a stone at its heart. */
    private void drawZohar(Canvas canvas, Control c) {
        final boolean lit = c.pointer >= 0 || mMenuOpen;
        final float h = c.r * 1.9f, w = h * 0.56f;
        final float left = c.cx - w / 2, top = c.cy - h / 2, right = c.cx + w / 2, bottom = c.cy + h / 2;
        mPath.rewind();
        mPath.moveTo(c.cx - w * 0.22f, top);
        mPath.lineTo(c.cx + w * 0.22f, top);
        mPath.lineTo(right, top + h * 0.20f);
        mPath.lineTo(right, top + h * 0.42f);
        mPath.lineTo(c.cx + w * 0.30f, top + h * 0.52f);
        mPath.lineTo(c.cx + w * 0.30f, bottom - h * 0.10f);
        mPath.lineTo(c.cx, bottom);
        mPath.lineTo(c.cx - w * 0.30f, bottom - h * 0.10f);
        mPath.lineTo(c.cx - w * 0.30f, top + h * 0.52f);
        mPath.lineTo(left, top + h * 0.42f);
        mPath.lineTo(left, top + h * 0.20f);
        mPath.close();
        mFill.setShader(new LinearGradient(0, top, 0, bottom, argb(lit ? 0xD0 : 0x60, 0xFFE9A8),
                argb(lit ? 0xB0 : 0x48, 0xB8862B), Shader.TileMode.CLAMP));
        canvas.drawPath(mPath, mFill);
        mFill.setShader(null);
        glow(canvas, mPath, GOLD, lit ? 0xFF : 0x90, mUnit * 0.24f);
        mLine.setColor(argb(lit ? 0xFF : 0x90, GOLD));
        mLine.setStrokeWidth(mUnit * 0.24f);
        canvas.drawLine(c.cx, top + h * 0.10f, c.cx, top + h * 0.24f, mLine);
        canvas.drawLine(c.cx, top + h * 0.44f, c.cx, bottom - h * 0.14f, mLine);
        mFill.setColor(argb(lit ? 0xFF : 0xA0, 0xBFF2FF));
        canvas.drawCircle(c.cx, top + h * 0.33f, w * 0.13f, mFill);
        mLine.setColor(argb(lit ? 0xE0 : 0x70, CYAN));
        canvas.drawCircle(c.cx, top + h * 0.33f, w * 0.21f, mLine);
    }

    /** The monitor: one line folded (pictures a second), four rows with bars opened out. */
    private void drawMonitor(Canvas canvas, Control c) {
        final float u = mUnit, left = c.cx - c.w / 2, top = c.cy - c.h / 2, right = c.cx + c.w / 2,
                bottom = c.cy + c.h / 2, cut = u * 1.6f;
        mPath.rewind();
        mPath.moveTo(left, top);
        mPath.lineTo(right - cut, top);
        mPath.lineTo(right, top + cut);
        mPath.lineTo(right, bottom);
        mPath.lineTo(left + cut, bottom);
        mPath.lineTo(left, bottom - cut);
        mPath.close();
        mFill.setShader(null);
        mFill.setColor(argb(0x86, DEEP));
        canvas.drawPath(mPath, mFill);
        glow(canvas, mPath, CYAN, 0x70, u * 0.2f);
        mText.setLetterSpacing(0.06f);
        mText.setTextAlign(Paint.Align.LEFT);
        if (!mMonitorWide) {
            mText.setTextSize(u * 3.0f);
            mText.setColor(argb(0xE6, 0xD8F4FF));
            canvas.drawText(String.format(java.util.Locale.US, "%.0f FPS", mFps), left + u * 1.6f,
                    c.cy - (mText.ascent() + mText.descent()) / 2, mText);
        } else {
            final String[] names = {"FPS", "CPU", "GPU", "RAM"};
            final String[] values = {String.format(java.util.Locale.US, "%.1f", mFps), mCpu + " %",
                    mGpuMs > 0 ? String.format(java.util.Locale.US, "%.1f ms", mGpuMs) : "-", mMemory + " MB"};
            // Each bar against a full scale: 60 pictures, one core, a 33 ms picture, 2 GB.
            final float[] parts = {mFps / 60f, mCpu / 100f, mGpuMs / 33.3f, mMemory / 2048f};
            final float row = (c.h - u * 2.2f) / 4f;
            for (int i = 0; i < 4; i++) {
                final float y = top + u * 1.1f + row * i + row / 2;
                mText.setTextSize(u * 2.5f);
                mText.setColor(argb(0xB0, CYAN));
                canvas.drawText(names[i], left + u * 1.6f, y - (mText.ascent() + mText.descent()) / 2, mText);
                mText.setColor(argb(0xF0, 0xE6F8FF));
                canvas.drawText(values[i], left + u * 8.4f, y - (mText.ascent() + mText.descent()) / 2, mText);
                final float bx = left + u * 18.2f, bw = right - u * 1.8f - bx, bh = u * 0.9f;
                mFill.setColor(argb(0x40, CYAN));
                canvas.drawRect(bx, y - bh / 2, bx + bw, y + bh / 2, mFill);
                mFill.setColor(argb(0xE0, i == 0 ? 0x7FF0CC : CYAN));
                canvas.drawRect(bx, y - bh / 2, bx + bw * Math.max(0f, Math.min(1f, parts[i])), y + bh / 2, mFill);
            }
        }
        mText.setTextAlign(Paint.Align.CENTER);
    }

    @Override
    protected void onDraw(Canvas canvas) {
        for (Control c : mControls) {
            if (c.kind == KIND_MENU)
                drawZohar(canvas, c);
            else if (c.kind == KIND_MONITOR)
                drawMonitor(canvas, c);
            else if (mMenuOpen)
                continue;
            else if (c.kind == KIND_DPAD)
                drawDpad(canvas, c);
            else if (c.kind == KIND_STICK)
                drawStick(canvas, c);
            else if (c.symbol != 0)
                drawFace(canvas, c);
            else
                drawPlate(canvas, c);
        }
    }
}
