package io.github.projectzohar.android;

import java.nio.charset.StandardCharsets;
import java.util.Locale;

/**
 * Reads what a report needs from the record Android keeps of a crash in native code: the signal, the message of
 * an abort and the stack of the thread that crashed. The record is a protocol buffer (tombstone.proto of the
 * Android sources); the numbers below are those of its fields.
 */
final class Tombstone {
    private static final int FRAMES = 32;

    private final byte[] mData;
    private int mAt;
    private final int mEnd;
    // The field that next() came to: its number, and its value or the place of its bytes.
    private int mField;
    private long mValue;
    private int mFrom, mTo;

    private Tombstone(byte[] data, int from, int to) {
        mData = data;
        mAt = from;
        mEnd = to;
    }

    static String describe(byte[] data) {
        final StringBuilder out = new StringBuilder();
        final Tombstone all = new Tombstone(data, 0, data.length);
        long crashed = 0;
        String signal = "", abort = "", stack = "";
        // The crashed thread's number (6) comes before the threads (16).
        while (all.next()) {
            if (all.mField == 6)
                crashed = all.mValue;
            else if (all.mField == 10)
                signal = signal(all.inside());
            else if (all.mField == 14)
                abort = all.text();
            else if (all.mField == 16 && stack.isEmpty())
                stack = thread(all.inside(), crashed);
        }
        out.append(signal);
        if (!abort.isEmpty())
            out.append("Abort message: ").append(abort).append('\n');
        return out.append(stack).toString();
    }

    private static String signal(Tombstone in) {
        String name = "", code = "";
        long address = 0;
        boolean has = false;
        while (in.next()) {
            if (in.mField == 2)
                name = in.text();
            else if (in.mField == 4)
                code = in.text();
            else if (in.mField == 8)
                has = in.mValue != 0;
            else if (in.mField == 9)
                address = in.mValue;
        }
        return name + " (" + code + ")" + (has ? String.format(Locale.ROOT, " at address 0x%x", address) : "") + "\n";
    }

    /** An entry of the map of threads: its number (1) and the thread (2). Empty when it is another thread. */
    private static String thread(Tombstone entry, long wanted) {
        long number = 0;
        Tombstone thread = null;
        while (entry.next()) {
            if (entry.mField == 1)
                number = entry.mValue;
            else if (entry.mField == 2)
                thread = entry.inside();
        }
        if (thread == null || number != wanted)
            return "";
        final StringBuilder out = new StringBuilder();
        String name = "";
        int count = 0;
        while (thread.next()) {
            if (thread.mField == 2)
                name = thread.text();
            else if (thread.mField == 4 && count < FRAMES)
                out.append(frame(thread.inside(), count++));
        }
        return "Thread " + name + "\n" + out;
    }

    private static String frame(Tombstone in, int number) {
        long pc = 0, offset = 0;
        String function = "", file = "", build = "";
        while (in.next()) {
            switch (in.mField) {
            case 1: pc = in.mValue; break;
            case 4: function = in.text(); break;
            case 5: offset = in.mValue; break;
            case 6: file = in.text(); break;
            case 8: build = in.text(); break;
            default: break;
            }
        }
        final String name = file.substring(file.lastIndexOf('/') + 1);
        if (function.length() > 90)
            function = function.substring(0, 90) + "...";
        // The version of the program's own library, to find the line of the source by.
        final String version = name.equals("libmain.so") && build.length() >= 12 ? " [" + build.substring(0, 12) + "]" : "";
        return String.format(Locale.ROOT, "  #%02d %08x %s%s%s\n", number, pc, name, version,
                function.isEmpty() ? "" : " " + function + "+" + offset);
    }

    private Tombstone inside() {
        return new Tombstone(mData, mFrom, mTo);
    }

    private String text() {
        return new String(mData, mFrom, mTo - mFrom, StandardCharsets.UTF_8).trim();
    }

    private long number() {
        long value = 0;
        for (int shift = 0; shift < 64 && mAt < mEnd; shift += 7) {
            final byte b = mData[mAt++];
            value |= (long) (b & 0x7f) << shift;
            if (b >= 0)
                break;
        }
        return value;
    }

    /** Goes to the next field. False at the end, or where the bytes make no sense. */
    private boolean next() {
        if (mAt >= mEnd)
            return false;
        final long key = number();
        mField = (int) (key >>> 3);
        mValue = 0;
        mFrom = mTo = mAt;
        switch ((int) (key & 7)) {
        case 0: mValue = number(); return true;
        case 1: mAt += 8; return mAt <= mEnd;
        case 5: mAt += 4; return mAt <= mEnd;
        case 2:
            final long length = number();
            if (length < 0 || length > mEnd - mAt)
                return false;
            mFrom = mAt;
            mAt += (int) length;
            mTo = mAt;
            return true;
        default: return false;
        }
    }
}
