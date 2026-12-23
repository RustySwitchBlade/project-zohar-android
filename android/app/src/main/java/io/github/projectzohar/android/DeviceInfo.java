package io.github.projectzohar.android;

import android.app.ActivityManager;
import android.content.Context;
import android.content.Intent;
import android.content.IntentFilter;
import android.content.pm.FeatureInfo;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.hardware.display.DisplayManager;
import android.os.BatteryManager;
import android.os.Build;
import android.os.PowerManager;
import android.os.StatFs;
import android.view.Display;

import java.io.BufferedReader;
import java.io.File;
import java.io.FileReader;
import java.util.Locale;

/**
 * What a report of a problem says of the device: its model, chip, memory, screen and versions. Nothing that
 * tells one owner's device from another's: no serial number, no identifier, no account, no network, no place.
 */
final class DeviceInfo {
    private DeviceInfo() {
    }

    /** The program's version, as the package has it. */
    static String version(Context context) {
        try {
            final PackageInfo info = context.getPackageManager().getPackageInfo(context.getPackageName(), 0);
            return info.versionName + " (" + info.getLongVersionCode() + ")";
        } catch (PackageManager.NameNotFoundException e) {
            return "unknown";
        }
    }

    /** One fact a line. */
    static String describe(Context context) {
        final StringBuilder out = new StringBuilder();
        out.append("App: ").append(version(context)).append('\n');
        out.append("Phone: ").append(Build.MANUFACTURER).append(' ').append(Build.MODEL).append(" (")
                .append(Build.DEVICE).append(")\n");
        out.append("Android: ").append(Build.VERSION.RELEASE).append(" (API ").append(Build.VERSION.SDK_INT)
                .append("), security patch ").append(Build.VERSION.SECURITY_PATCH).append('\n');
        out.append("Chip: ").append(chip()).append(", ").append(Runtime.getRuntime().availableProcessors())
                .append(" cores").append(coreSpeeds()).append(", ").append(String.join(" ", Build.SUPPORTED_ABIS))
                .append('\n');
        out.append("Graphics: ").append(graphics(context)).append('\n');
        final ActivityManager.MemoryInfo memory = new ActivityManager.MemoryInfo();
        final ActivityManager manager = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        manager.getMemoryInfo(memory);
        out.append(String.format(Locale.ROOT, "Memory: %.1f GB, %.1f GB free%s\n", memory.totalMem / 1e9,
                memory.availMem / 1e9, memory.lowMemory ? " (low)" : ""));
        final File files = context.getExternalFilesDir(null);
        if (files != null) {
            try {
                final StatFs disk = new StatFs(files.getPath());
                out.append(String.format(Locale.ROOT, "Storage: %.0f GB, %.1f GB free\n", disk.getTotalBytes() / 1e9,
                        disk.getAvailableBytes() / 1e9));
            } catch (IllegalArgumentException ignored) {
                // The storage is not there just now.
            }
        }
        final DisplayManager displays = (DisplayManager) context.getSystemService(Context.DISPLAY_SERVICE);
        final Display display = displays.getDisplay(Display.DEFAULT_DISPLAY);
        if (display != null) {
            final Display.Mode mode = display.getMode();
            out.append(String.format(Locale.ROOT, "Screen: %d x %d at %.0f Hz\n", mode.getPhysicalWidth(),
                    mode.getPhysicalHeight(), mode.getRefreshRate()));
        }
        out.append("Now: ").append(state(context)).append('\n');
        return out.toString();
    }

    private static String chip() {
        if (Build.VERSION.SDK_INT >= 31 && !Build.UNKNOWN.equals(Build.SOC_MODEL))
            return Build.SOC_MANUFACTURER + " " + Build.SOC_MODEL;
        return Build.HARDWARE + " (" + Build.BOARD + ")";
    }

    /** The highest clock of each kind of core, as " (4 x 1.7, 4 x 2.4 GHz)". Empty where the system hides it. */
    private static String coreSpeeds() {
        final java.util.TreeMap<Long, Integer> kinds = new java.util.TreeMap<>();
        for (int i = 0; i < Runtime.getRuntime().availableProcessors(); i++) {
            try (BufferedReader in = new BufferedReader(
                    new FileReader("/sys/devices/system/cpu/cpu" + i + "/cpufreq/cpuinfo_max_freq"))) {
                final long khz = Long.parseLong(in.readLine().trim());
                if (khz <= 0)
                    return "";
                kinds.merge(khz, 1, Integer::sum);
            } catch (java.io.IOException | RuntimeException e) {
                return "";
            }
        }
        final StringBuilder out = new StringBuilder();
        for (java.util.Map.Entry<Long, Integer> kind : kinds.entrySet())
            out.append(out.length() == 0 ? " (" : ", ")
                    .append(String.format(Locale.ROOT, "%d x %.1f", kind.getValue(), kind.getKey() / 1e6));
        return out.append(" GHz)").toString();
    }

    /** The versions of the graphics interfaces. The name of the graphics chip comes from the program's log. */
    private static String graphics(Context context) {
        String vulkan = "no Vulkan";
        for (FeatureInfo feature : context.getPackageManager().getSystemAvailableFeatures()) {
            if (PackageManager.FEATURE_VULKAN_HARDWARE_VERSION.equals(feature.name))
                vulkan = "Vulkan " + (feature.version >> 22) + "." + ((feature.version >> 12) & 0x3ff) + "."
                        + (feature.version & 0xfff);
        }
        final ActivityManager manager = (ActivityManager) context.getSystemService(Context.ACTIVITY_SERVICE);
        final String adapter = Logs.graphicsChip(context);
        return (adapter.isEmpty() ? "" : adapter + ", ") + vulkan + ", OpenGL ES "
                + manager.getDeviceConfigurationInfo().getGlEsVersion();
    }

    /** The heat and the battery, for a line of the play log. */
    static String state(Context context) {
        final StringBuilder out = new StringBuilder();
        final Intent battery = context.registerReceiver(null, new IntentFilter(Intent.ACTION_BATTERY_CHANGED));
        if (battery != null) {
            final int level = battery.getIntExtra(BatteryManager.EXTRA_LEVEL, -1);
            final int scale = battery.getIntExtra(BatteryManager.EXTRA_SCALE, 100);
            out.append(String.format(Locale.ROOT, "battery %d %% at %.1f C, %s", level * 100 / Math.max(1, scale),
                    battery.getIntExtra(BatteryManager.EXTRA_TEMPERATURE, 0) / 10f,
                    battery.getIntExtra(BatteryManager.EXTRA_PLUGGED, 0) != 0 ? "charging" : "not charging"));
        }
        final PowerManager power = (PowerManager) context.getSystemService(Context.POWER_SERVICE);
        final String[] heat = {"none", "light", "moderate", "severe", "critical", "emergency", "shutdown"};
        final int status = power.getCurrentThermalStatus();
        out.append(out.length() == 0 ? "" : ", ").append("heat ")
                .append(status >= 0 && status < heat.length ? heat[status] : String.valueOf(status));
        if (power.isPowerSaveMode())
            out.append(", battery saver on");
        return out.toString();
    }
}
