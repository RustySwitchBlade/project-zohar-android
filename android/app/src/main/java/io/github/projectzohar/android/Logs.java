package io.github.projectzohar.android;

import android.content.Context;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.IOException;
import java.io.RandomAccessFile;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;

/** The program's log files (app/debug/problem_report.cpp: log_file_start), read for a report. */
final class Logs {
    /** The most of a file that is read: its end. */
    private static final int MOST = 512 * 1024;

    private Logs() {
    }

    static File folder(Context context) {
        return new File(context.getExternalFilesDir(null), "data/logs");
    }

    /** The end of a text file, from the start of a line. Empty when it cannot be read. */
    static String read(File file) {
        try (RandomAccessFile in = new RandomAccessFile(file, "r")) {
            final long length = in.length();
            final int size = (int) Math.min(length, MOST);
            in.seek(length - size);
            final byte[] bytes = new byte[size];
            in.readFully(bytes);
            String text = new String(bytes, StandardCharsets.UTF_8);
            if (size < length)
                text = text.substring(text.indexOf('\n') + 1);
            return text;
        } catch (IOException e) {
            return "";
        }
    }

    /** The log of the run that ended about that time: a start renames the logs before it, so the time decides. */
    static File ofRun(Context context, String name, long endedAt) {
        File best = null;
        final File[] files = folder(context).listFiles();
        if (files != null) {
            for (File file : files) {
                if (!file.getName().startsWith(name + ".") || !file.getName().endsWith(".log"))
                    continue;
                if (best == null || Math.abs(file.lastModified() - endedAt) < Math.abs(best.lastModified() - endedAt))
                    best = file;
            }
        }
        return best;
    }

    /** The logs of the last game session and of the launcher. */
    static List<File> latest(Context context) {
        final List<File> out = new ArrayList<>();
        for (String name : new String[] {"zohar.log", "launcher.log"}) {
            final File file = new File(folder(context), name);
            if (file.isFile())
                out.add(file);
        }
        return out;
    }

    /** The lines that tell of trouble or of the play: warnings, errors, problems, the play log, the hang watchdog. */
    static List<String> important(String log) {
        final List<String> out = new ArrayList<>();
        for (String line : log.split("\n")) {
            // What the graphics library says of every phone.
            if (line.contains("ownlevel"))
                continue;
            if (line.contains("[warn]") || line.contains("[error]") || line.contains("] play: ")
                    || line.contains("] problem: ") || line.contains("] watchdog: ") || line.contains("cheats on:"))
                out.add(line.trim());
        }
        return out;
    }

    /** The name of the graphics chip, from the line the renderer writes when it starts. */
    static String graphicsChip(Context context) {
        for (File file : latest(context)) {
            for (String line : read(file).split("\n")) {
                final int at = line.indexOf("gpu: adapter: ");
                if (at >= 0) {
                    final String rest = line.substring(at + "gpu: adapter: ".length());
                    final int end = rest.indexOf(", ");
                    return end > 0 ? rest.substring(0, end) : rest;
                }
            }
        }
        return "";
    }

    static byte[] bytes(java.io.InputStream in) throws IOException {
        final ByteArrayOutputStream out = new ByteArrayOutputStream();
        final byte[] buffer = new byte[16384];
        for (int n = in.read(buffer); n > 0 && out.size() < 4 * 1024 * 1024; n = in.read(buffer))
            out.write(buffer, 0, n);
        return out.toByteArray();
    }
}
