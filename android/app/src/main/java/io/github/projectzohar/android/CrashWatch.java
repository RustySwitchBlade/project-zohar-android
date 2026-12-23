package io.github.projectzohar.android;

import android.app.ActivityManager;
import android.app.ApplicationExitInfo;
import android.content.Context;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.os.Build;

import java.io.File;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.PrintWriter;
import java.io.StringWriter;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;

/**
 * Notices that the program ended without being asked to, and keeps what is known of it for a report: the
 * system's own record of why each process ended (Android 11 and later, with the stack of a crash in native code
 * from Android 12 on), the stack of a crash in the Java part, and the end of that run's log. On Android 10 a
 * marker that a game session leaves behind says that it did not end by itself.
 */
final class CrashWatch {
    private static final String PREFERENCES = "crash_watch";
    private static final String SEEN = "seen_until";
    /** The exit status of the hang watchdog (base/runtime/zrt_watchdog.cpp). */
    private static final int STATUS_HANG = 3;

    private CrashWatch() {
    }

    /** The last crash that was found, kept until the next one. */
    static File file(Context context) {
        return new File(context.getFilesDir(), "last-crash.txt");
    }

    private static File javaStack(Context context) {
        return new File(context.getFilesDir(), "java-crash.txt");
    }

    private static File marker(Context context) {
        return new File(context.getFilesDir(), "game-runs");
    }

    static void write(File file, String text) {
        try (FileOutputStream out = new FileOutputStream(file)) {
            out.write(text.getBytes(StandardCharsets.UTF_8));
        } catch (IOException ignored) {
            // A report without it is still a report.
        }
    }

    /** Keeps the stack of an exception that ends the process. The system's own handling follows. */
    static void keepJavaCrashes(Context context) {
        final Context application = context.getApplicationContext();
        final Thread.UncaughtExceptionHandler system = Thread.getDefaultUncaughtExceptionHandler();
        Thread.setDefaultUncaughtExceptionHandler((thread, error) -> {
            final StringWriter text = new StringWriter();
            error.printStackTrace(new PrintWriter(text));
            write(javaStack(application), "thread " + thread.getName() + "\n" + text);
            if (system != null)
                system.uncaughtException(thread, error);
        });
    }

    /** A game session starts, comes to the front or leaves it, or ends by itself (Android 10 only). */
    static void gameRuns(Context context, boolean runs) {
        if (Build.VERSION.SDK_INT >= 30)
            return;
        if (runs)
            write(marker(context), "1");
        else
            marker(context).delete();
    }

    /**
     * Looks for an end that was not asked for since the last look, and keeps what is known of it in file().
     * True when there is a new one. gameEnded: no game session runs now.
     */
    static boolean look(Context context, boolean gameEnded) {
        if (Build.VERSION.SDK_INT < 30) {
            if (!gameEnded || !marker(context).isFile())
                return false;
            final long when = marker(context).lastModified();
            marker(context).delete();
            keep(context, "The game ended without closing.", ":game", System.currentTimeMillis(), when);
            return true;
        }
        final SharedPreferences seen = context.getSharedPreferences(PREFERENCES, Context.MODE_PRIVATE);
        long until = seen.getLong(SEEN, 0);
        if (until == 0) {
            // The first look: what ended before this version was installed is not its fault.
            try {
                until = context.getPackageManager().getPackageInfo(context.getPackageName(), 0).lastUpdateTime;
            } catch (PackageManager.NameNotFoundException e) {
                until = System.currentTimeMillis();
            }
        }
        final ActivityManager manager = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        final List<ApplicationExitInfo> ends =
                manager.getHistoricalProcessExitReasons(context.getPackageName(), 0, 8);
        ApplicationExitInfo crash = null;
        long newest = until;
        for (ApplicationExitInfo end : ends) {
            if (end.getTimestamp() <= until)
                continue;
            newest = Math.max(newest, end.getTimestamp());
            if (crash == null && why(end) != null && !end.getProcessName().endsWith(":report"))
                crash = end;
        }
        seen.edit().putLong(SEEN, newest).apply();
        if (crash == null)
            return false;
        final StringBuilder text = new StringBuilder(why(crash)).append('\n');
        if (crash.getDescription() != null)
            text.append("Android says: ").append(crash.getDescription()).append('\n');
        text.append(String.format(Locale.ROOT, "Reason %d, status %d%s\n", crash.getReason(), crash.getStatus(),
                crash.getRss() > 0 ? ", memory " + crash.getRss() / 1024 + " MB" : ""));
        text.append(trace(context, crash));
        keep(context, text.toString(), crash.getProcessName(), crash.getTimestamp(), crash.getTimestamp());
        return true;
    }

    /** In words, why the process ended, or null when the player or the system had a reason of their own. */
    private static String why(ApplicationExitInfo end) {
        final boolean inFront = end.getImportance() <= ActivityManager.RunningAppProcessInfo.IMPORTANCE_FOREGROUND;
        switch (end.getReason()) {
        case ApplicationExitInfo.REASON_CRASH: return "The app crashed (Java).";
        case ApplicationExitInfo.REASON_CRASH_NATIVE: return "The app crashed (native code).";
        case ApplicationExitInfo.REASON_ANR: return "The app stopped responding.";
        case ApplicationExitInfo.REASON_INITIALIZATION_FAILURE: return "The app could not start.";
        case ApplicationExitInfo.REASON_LOW_MEMORY:
            return inFront ? "Android closed the app because the memory ran out." : null;
        case ApplicationExitInfo.REASON_EXCESSIVE_RESOURCE_USAGE:
            return inFront ? "Android closed the app because it used too much." : null;
        case ApplicationExitInfo.REASON_SIGNALED:
            return inFront ? "The app was ended by signal " + end.getStatus() + "." : null;
        case ApplicationExitInfo.REASON_EXIT_SELF:
            return end.getStatus() == STATUS_HANG ? "The game stopped responding and was closed." : null;
        default: return null;
        }
    }

    /** The stack of the crash, as far as the system or the program kept it. */
    private static String trace(Context context, ApplicationExitInfo end) {
        if (end.getReason() == ApplicationExitInfo.REASON_CRASH) {
            final String stack = Logs.read(javaStack(context));
            javaStack(context).delete();
            return stack;
        }
        try (InputStream in = end.getTraceInputStream()) {
            if (in == null)
                return "";
            final byte[] bytes = Logs.bytes(in);
            if (end.getReason() == ApplicationExitInfo.REASON_CRASH_NATIVE)
                return Tombstone.describe(bytes);
            final String text = new String(bytes, StandardCharsets.UTF_8);
            final int main = text.indexOf("\"main\"");
            final String from = main > 0 ? text.substring(main) : text;
            return from.substring(0, Math.min(from.length(), 3000)) + "\n";
        } catch (IOException | RuntimeException e) {
            return "";
        }
    }

    /** What the libraries wrote to the error stream in the last run that started before that time. */
    private static String lastWords(File file, long when) {
        String found = "";
        for (String run : Logs.read(file).split("(?m)^--- run ")) {
            final int end = run.indexOf('\n');
            if (end <= 0)
                continue;
            try {
                if (Long.parseLong(run.substring(0, end).trim()) * 1000 <= when)
                    found = run.substring(end + 1);
            } catch (NumberFormatException ignored) {
                // Not the start of a run.
            }
        }
        return found.length() > 3000 ? found.substring(found.length() - 3000) : found;
    }

    private static void keep(Context context, String what, String process, long when, long logTime) {
        final StringBuilder text = new StringBuilder(what);
        if (text.length() > 0 && text.charAt(text.length() - 1) != '\n')
            text.append('\n');
        final boolean game = process.endsWith(":game");
        final File log = Logs.ofRun(context, game ? "zohar" : "launcher", logTime);
        text.insert(0, new SimpleDateFormat("yyyy-MM-dd HH:mm", Locale.ROOT).format(new Date(when))
                + (game ? ", in the game\n" : ", in the launcher\n"));
        final String words = lastWords(new File(Logs.folder(context), (game ? "zohar" : "launcher") + ".errors.txt"), when);
        if (!words.trim().isEmpty())
            text.append("\nIts last words:\n").append(words);
        if (log != null) {
            final String[] lines = Logs.read(log).split("\n");
            text.append("\nThe end of that run's log:\n");
            for (int i = Math.max(0, lines.length - 200); i < lines.length; i++)
                text.append(lines[i]).append('\n');
        }
        write(file(context), text.toString());
    }
}
