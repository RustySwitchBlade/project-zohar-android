package io.github.projectzohar.android;

import android.app.ActivityManager;
import android.content.Intent;
import android.os.Build;
import android.os.Bundle;
import android.os.Looper;
import android.os.SystemClock;
import android.util.Log;
import android.view.View;
import android.view.ViewGroup;
import android.view.Window;
import android.view.WindowManager;

import org.libsdl.app.SDLActivity;

import java.io.File;
import java.io.FileOutputStream;
import java.nio.charset.StandardCharsets;
import java.nio.file.Files;
import java.util.List;

/**
 * The program on Android: the launcher, or one game session when the activity was started with
 * arguments. The native code is the library libmain.so, whose main the platform library's
 * activity calls on a thread of its own.
 *
 * On the other systems the launcher starts the program again as a second process for every game
 * session. Android has no program file to start: the session is the activity ZoharGameActivity,
 * which the manifest puts in a process of its own, and the native code asks this class to start
 * it (base/infra/platform/zp.cpp: zp_spawn_self_start and the functions after it). The methods
 * it calls take one int and return one, and are called on the native code's thread.
 */
public class ZoharActivity extends SDLActivity {
    private static final String TAG = "zohar";
    /** The program's arguments, as an array of strings. */
    static final String EXTRA_ARGS = "args";
    /** The program's arguments in one string, separated by spaces: for a start from adb. */
    static final String EXTRA_LINE = "argline";
    /** The number of the start, which the one that started this activity waits under. */
    static final String EXTRA_TOKEN = "token";
    /** What programStatus answers while the other activity runs (zp.cpp: kAndroidRunning). */
    static final int RUNNING = -1000;
    /** The time an activity may take to come up in its process before its absence counts. */
    private static final long START_MS = 10000;

    private long mStartedAt;
    /** The gamepad on the screen, in a game session. Null in the launcher, whose screens are touched directly. */
    private TouchControls mTouchControls;
    /** The game's process was seen since the last start: once it is gone, the game has ended. */
    private boolean mSeenGame;
    /** This is a game session, not the launcher. */
    private boolean mGame;

    @Override
    protected String[] getLibraries() {
        return new String[] {"SDL3", "main"};
    }

    @Override
    protected String[] getArguments() {
        final Intent intent = getIntent();
        String[] args = intent.getStringArrayExtra(EXTRA_ARGS);
        if (args == null) {
            final String line = intent.getStringExtra(EXTRA_LINE);
            if (line != null && !line.trim().isEmpty())
                args = line.trim().split("\\s+");
        }
        return args != null ? args : new String[0];
    }

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        // Before the native libraries load, which is a place to crash of its own.
        CrashWatch.keepJavaCrashes(this);
        super.onCreate(savedInstanceState);
        boolean game = false;
        for (String arg : getArguments()) {
            if ("--game".equals(arg))
                game = true;
        }
        mGame = game;
        if (game && mLayout != null) {
            mTouchControls = new TouchControls(this);
            mLayout.addView(mTouchControls, new ViewGroup.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                    ViewGroup.LayoutParams.MATCH_PARENT));
        }
    }

    /**
     * The program covers the whole screen from its first moment to its last. The platform library's activity starts
     * with the system's bars and takes them away when the program makes its window. The gamepad on the screen lies
     * over the picture, and on some devices what is drawn there kept the size from the middle of that change: the
     * strip of the navigation bar stayed black.
     */
    @Override
    protected boolean sendCommand(int command, Object data) {
        if (command != COMMAND_CHANGE_WINDOW_STYLE)
            return super.sendCommand(command, data);
        // From onCreate, before the window has a size. Going through the library's own way would wait for one here,
        // on the thread that gives it.
        if (Looper.getMainLooper().isCurrentThread()) {
            coverScreen();
            return true;
        }
        return super.sendCommand(command, 1);
    }

    /** The flags the platform library's activity sets for a full screen, set at once. */
    @SuppressWarnings("deprecation")
    private void coverScreen() {
        final Window window = getWindow();
        // Also beside a camera on a long edge, which the theme's shortEdges leaves out. Before the window is shown,
        // so that it has its size from the first layout on.
        if (Build.VERSION.SDK_INT >= 30)
            window.getAttributes().layoutInDisplayCutoutMode =
                    WindowManager.LayoutParams.LAYOUT_IN_DISPLAY_CUTOUT_MODE_ALWAYS;
        window.addFlags(WindowManager.LayoutParams.FLAG_FULLSCREEN);
        window.clearFlags(WindowManager.LayoutParams.FLAG_FORCE_NOT_FULLSCREEN);
        window.getDecorView().setSystemUiVisibility(View.SYSTEM_UI_FLAG_FULLSCREEN
                | View.SYSTEM_UI_FLAG_HIDE_NAVIGATION | View.SYSTEM_UI_FLAG_IMMERSIVE_STICKY
                | View.SYSTEM_UI_FLAG_LAYOUT_FULLSCREEN | View.SYSTEM_UI_FLAG_LAYOUT_HIDE_NAVIGATION
                | View.SYSTEM_UI_FLAG_LAYOUT_STABLE);
        mFullscreenModeActive = true;
    }

    /** Called by the native code: the program's settings over the game are open (1) or closed (0). */
    public int menuState(final int open) {
        runOnUiThread(() -> {
            if (mTouchControls != null)
                mTouchControls.setMenuOpen(open != 0);
        });
        return 0;
    }

    /** Called by the native code once a second with the figures of the monitor on the screen. */
    public void perfStats(final int fpsTenths, final int cpuPercent, final int gpuHundredthsMs, final int memoryMib) {
        runOnUiThread(() -> {
            if (mTouchControls != null)
                mTouchControls.setFigures(fpsTenths / 10f, cpuPercent, gpuHundredthsMs / 100f, memoryMib);
        });
    }

    @Override
    protected void onStart() {
        super.onStart();
        if (mGame)
            CrashWatch.gameRuns(this, true);
    }

    @Override
    protected void onStop() {
        // In the background the system may end the game to make room, which is no crash.
        if (mGame)
            CrashWatch.gameRuns(this, false);
        super.onStop();
    }

    @Override
    protected void onResume() {
        super.onResume();
        // After a game that crashed the launcher comes to the front, before the system has written down why it ended.
        if (!mGame)
            getWindow().getDecorView().postDelayed(this::askAboutCrash, 1500);
    }

    /** Asks once about each end of the program that nobody asked for. */
    private void askAboutCrash() {
        if (isFinishing() || isDestroyed() || !CrashWatch.look(this, !gameProcessRuns()))
            return;
        new android.app.AlertDialog.Builder(this, android.R.style.Theme_DeviceDefault_Dialog_Alert).setTitle(R.string.crash_title).setMessage(R.string.crash_text)
                .setPositiveButton(R.string.crash_report, (dialog, which) -> openReport(true))
                .setNegativeButton(R.string.crash_not_now, null).show();
    }

    private void openReport(boolean crash) {
        startActivity(new Intent(this, ReportActivity.class).putExtra(ReportActivity.EXTRA_CRASH, crash));
    }

    /** Called by the native code: the screen that reports a problem, over the program. */
    public int reportProblem(int unused) {
        runOnUiThread(() -> openReport(false));
        return 1;
    }

    /** Called by the native code, for the play log: the heat and the battery in a few words. */
    public String deviceState() {
        return DeviceInfo.state(this);
    }

    @Override
    protected void onDestroy() {
        super.onDestroy();
        // The native code ran to its end and keeps what it set up: the next start gets a new process.
        if (isFinishing())
            System.exit(0);
    }

    private File statusFile(int token) {
        return new File(getCacheDir(), "program-" + token + ".status");
    }

    private boolean gameProcessRuns() {
        final ActivityManager manager = (ActivityManager) getSystemService(ACTIVITY_SERVICE);
        final List<ActivityManager.RunningAppProcessInfo> list = manager.getRunningAppProcesses();
        if (list == null)
            return false;
        final String name = getPackageName() + ":game";
        for (ActivityManager.RunningAppProcessInfo info : list) {
            if (name.equals(info.processName))
                return true;
        }
        return false;
    }

    /**
     * Starts the program again with these arguments: a game session (--game) as ZoharGameActivity,
     * anything else as the launcher. Returns the number of the start, or 0 when it failed.
     */
    public int startProgram(String[] args) {
        boolean game = false;
        for (String arg : args) {
            if ("--game".equals(arg))
                game = true;
        }
        final int token = (int) (SystemClock.elapsedRealtime() & 0x3fffffff) | 1;
        final Intent intent = new Intent(this, game ? ZoharGameActivity.class : ZoharActivity.class);
        intent.putExtra(EXTRA_ARGS, args);
        intent.putExtra(EXTRA_TOKEN, token);
        statusFile(token).delete();
        try {
            startActivity(intent);
        } catch (RuntimeException e) {
            Log.e(TAG, "the activity could not be started: " + e);
            return 0;
        }
        mStartedAt = SystemClock.elapsedRealtime();
        mSeenGame = false;
        return token;
    }

    /**
     * The status the activity of that start ended with, -1 when it ended without telling one (its
     * process is gone), or RUNNING.
     */
    public int programStatus(int token) {
        final File file = statusFile(token);
        if (file.exists()) {
            int status = -1;
            try {
                status = Integer.parseInt(new String(Files.readAllBytes(file.toPath()), StandardCharsets.UTF_8).trim());
            } catch (Exception e) {
                Log.w(TAG, "the status of the program could not be read: " + e);
            }
            file.delete();
            return status;
        }
        if (gameProcessRuns()) {
            mSeenGame = true;
            return RUNNING;
        }
        // Not there: it has not come up yet, or it ended without leaving a status.
        if (!mSeenGame && SystemClock.elapsedRealtime() - mStartedAt < START_MS)
            return RUNNING;
        return -1;
    }

    /** Leaves the status this activity's program ends with for the one that started it. */
    public int reportExitStatus(int status) {
        final int token = getIntent().getIntExtra(EXTRA_TOKEN, 0);
        if (token <= 0)
            return 0;
        final File file = statusFile(token);
        final File part = new File(file.getPath() + ".part");
        try (FileOutputStream out = new FileOutputStream(part)) {
            out.write(Integer.toString(status).getBytes(StandardCharsets.UTF_8));
        } catch (Exception e) {
            Log.w(TAG, "the status of the program could not be written: " + e);
            return 0;
        }
        return part.renameTo(file) ? 1 : 0;
    }

    /** 1 when the program itself started this activity (the launcher a session), 0 otherwise. */
    public int startedByProgram(int unused) {
        return getIntent().getIntExtra(EXTRA_TOKEN, 0) > 0 ? 1 : 0;
    }

    /** Ending the other activity from here: not done on Android. */
    public int endProgram(int token) {
        return 0;
    }
}
