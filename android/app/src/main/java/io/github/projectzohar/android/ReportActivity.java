package io.github.projectzohar.android;

import android.app.Activity;
import android.content.ActivityNotFoundException;
import android.content.ClipData;
import android.content.ClipboardManager;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.graphics.Typeface;
import android.net.Uri;
import android.os.Bundle;
import android.os.Environment;
import android.provider.MediaStore;
import android.text.InputType;
import android.view.View;
import android.view.ViewGroup;
import android.widget.Button;
import android.widget.CheckBox;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.RadioButton;
import android.widget.RadioGroup;
import android.widget.ScrollView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.File;
import java.io.IOException;
import java.io.OutputStream;
import java.nio.charset.StandardCharsets;
import java.text.SimpleDateFormat;
import java.util.Date;
import java.util.List;
import java.util.Locale;
import java.util.zip.ZipEntry;
import java.util.zip.ZipOutputStream;

/**
 * Reports a problem: the player says what happened, sees everything that would go with it, and opens it as a new
 * issue on the project's page on GitHub, in the browser. Nothing is sent from here: the package has no permission to
 * use the network, and the player signs in and sends the report on GitHub's own page. In a process of its own, so
 * that it opens when the program cannot start. It is reached from the program's menus, from the icon (a long press)
 * and from the question after a crash.
 */
public final class ReportActivity extends Activity {
    /** The start is about the crash that was just found. */
    static final String EXTRA_CRASH = "crash";

    private static final int ID_KIND = 1, ID_TITLE = 2, ID_COMMENT = 3, ID_DEVICE = 4, ID_CRASH = 5, ID_PLAY = 6;
    private static final int KIND_CRASH = 100;
    private static final int[] KINDS = {R.string.report_kind_crash, R.string.report_kind_bug, R.string.report_kind_slow,
            R.string.report_kind_other};
    /** GitHub takes at most 65,536 characters in an issue. */
    private static final int COPY_MOST = 60000;

    private RadioGroup mKind;
    private EditText mTitle, mComment;
    private CheckBox mWithDevice, mWithCrash, mWithPlay;
    private TextView mPreview;
    private Button mShow;
    private String mDevice = "", mCrash = "", mPlay = "";

    @Override
    protected void onCreate(Bundle state) {
        super.onCreate(state);
        mDevice = DeviceInfo.describe(this);
        mCrash = Logs.read(CrashWatch.file(this));
        final StringBuilder play = new StringBuilder();
        for (File log : Logs.latest(this)) {
            final List<String> lines = Logs.important(Logs.read(log));
            if (lines.isEmpty())
                continue;
            play.append(log.getName()).append(":\n");
            for (String line : lines.subList(Math.max(0, lines.size() - 120), lines.size()))
                play.append(line).append('\n');
        }
        mPlay = play.toString();

        final LinearLayout list = new LinearLayout(this);
        list.setOrientation(LinearLayout.VERTICAL);
        final int edge = dp(20);
        list.setPadding(edge, edge, edge, edge);
        final ScrollView scroll = new ScrollView(this);
        scroll.addView(list);
        scroll.setOnApplyWindowInsetsListener((view, insets) -> {
            view.setPadding(insets.getSystemWindowInsetLeft(), insets.getSystemWindowInsetTop(),
                    insets.getSystemWindowInsetRight(), insets.getSystemWindowInsetBottom());
            return insets;
        });
        setContentView(scroll);

        text(list, R.string.report_title, 22, true);
        text(list, R.string.report_about, 14, false);

        mKind = new RadioGroup(this);
        mKind.setId(ID_KIND);
        for (int i = 0; i < KINDS.length; i++) {
            final RadioButton button = new RadioButton(this);
            button.setId(KIND_CRASH + i);
            button.setText(KINDS[i]);
            mKind.addView(button);
        }
        mKind.check(KIND_CRASH + (getIntent().getBooleanExtra(EXTRA_CRASH, false) ? 0 : 1));
        list.addView(mKind);

        mTitle = field(list, ID_TITLE, R.string.report_field_title, 1);
        mComment = field(list, ID_COMMENT, R.string.report_field_comment, 5);

        text(list, R.string.report_with, 16, true);
        mWithDevice = box(list, ID_DEVICE, R.string.report_with_device, !mDevice.isEmpty());
        mWithCrash = box(list, ID_CRASH, R.string.report_with_crash, !mCrash.isEmpty());
        mWithPlay = box(list, ID_PLAY, R.string.report_with_play, !mPlay.isEmpty());

        mShow = button(list, R.string.report_show, view -> showPreview(mPreview.getVisibility() != View.VISIBLE));
        mPreview = new TextView(this);
        mPreview.setTypeface(Typeface.MONOSPACE);
        mPreview.setTextSize(11);
        mPreview.setTextIsSelectable(true);
        mPreview.setVisibility(View.GONE);
        list.addView(mPreview);

        button(list, R.string.report_open, view -> openOnGitHub());
        text(list, R.string.report_open_about, 13, false);
        button(list, R.string.report_save, view -> save());
        text(list, R.string.report_save_about, 13, false);
        button(list, R.string.report_known, view -> open(Uri.parse(ReportText.PROJECT + "/issues")));
        button(list, R.string.report_close, view -> finish());
    }

    @Override
    protected void onRestoreInstanceState(Bundle state) {
        super.onRestoreInstanceState(state);
        showPreview(state.getBoolean("preview"));
    }

    @Override
    protected void onSaveInstanceState(Bundle state) {
        super.onSaveInstanceState(state);
        state.putBoolean("preview", mPreview.getVisibility() == View.VISIBLE);
    }

    private int dp(int size) {
        return Math.round(size * getResources().getDisplayMetrics().density);
    }

    private void text(LinearLayout list, int words, int size, boolean head) {
        final TextView view = new TextView(this);
        view.setText(words);
        view.setTextSize(size);
        if (head)
            view.setTypeface(Typeface.DEFAULT_BOLD);
        view.setPadding(0, dp(head ? 12 : 4), 0, dp(8));
        list.addView(view);
    }

    private EditText field(LinearLayout list, int id, int hint, int lines) {
        final EditText view = new EditText(this);
        view.setId(id);
        view.setHint(hint);
        view.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_FLAG_CAP_SENTENCES
                | (lines > 1 ? InputType.TYPE_TEXT_FLAG_MULTI_LINE : 0));
        view.setMinLines(lines);
        view.setGravity(android.view.Gravity.TOP);
        list.addView(view, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        return view;
    }

    private CheckBox box(LinearLayout list, int id, int words, boolean has) {
        final CheckBox view = new CheckBox(this);
        view.setId(id);
        view.setText(words);
        view.setChecked(has);
        view.setVisibility(has ? View.VISIBLE : View.GONE);
        view.setOnClickListener(clicked -> showPreview(mPreview.getVisibility() == View.VISIBLE));
        list.addView(view);
        return view;
    }

    private Button button(LinearLayout list, int words, View.OnClickListener then) {
        final Button view = new Button(this);
        view.setText(words);
        view.setAllCaps(false);
        view.setOnClickListener(then);
        list.addView(view, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.WRAP_CONTENT));
        return view;
    }

    private ReportText report() {
        final ReportText report = new ReportText();
        final int kind = Math.max(0, Math.min(KINDS.length - 1, mKind.getCheckedRadioButtonId() - KIND_CRASH));
        report.kind = getString(KINDS[kind]);
        report.title = mTitle.getText().toString();
        report.comment = mComment.getText().toString();
        report.device = mWithDevice.isChecked() ? mDevice : "";
        report.crash = mWithCrash.isChecked() ? mCrash : "";
        report.play = mWithPlay.isChecked() ? mPlay : "";
        return report;
    }

    private void showPreview(boolean show) {
        mPreview.setText(show ? report().full() : "");
        mPreview.setVisibility(show ? View.VISIBLE : View.GONE);
        mShow.setText(show ? R.string.report_hide : R.string.report_show);
    }

    private void openOnGitHub() {
        final ReportText report = report();
        final String full = report.full();
        final ClipboardManager clipboard = (ClipboardManager) getSystemService(Context.CLIPBOARD_SERVICE);
        clipboard.setPrimaryClip(ClipData.newPlainText("Project Zohar",
                full.substring(0, Math.min(full.length(), COPY_MOST))));
        if (open(report.address()))
            Toast.makeText(this, R.string.report_copied, Toast.LENGTH_LONG).show();
    }

    private boolean open(Uri address) {
        try {
            startActivity(new Intent(Intent.ACTION_VIEW, address).addCategory(Intent.CATEGORY_BROWSABLE));
            return true;
        } catch (ActivityNotFoundException e) {
            Toast.makeText(this, R.string.report_no_browser, Toast.LENGTH_LONG).show();
            return false;
        }
    }

    /** Writes the report and the whole logs to a zip file in the phone's Downloads folder. */
    private void save() {
        final String name = "project-zohar-report-"
                + new SimpleDateFormat("yyyyMMdd-HHmmss", Locale.ROOT).format(new Date()) + ".zip";
        final ContentValues values = new ContentValues();
        values.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
        values.put(MediaStore.MediaColumns.MIME_TYPE, "application/zip");
        values.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS);
        final Uri place = getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values);
        boolean written = false;
        if (place != null) {
            try (OutputStream file = getContentResolver().openOutputStream(place);
                    ZipOutputStream zip = new ZipOutputStream(file)) {
                put(zip, "report.md", report().full());
                if (mWithPlay.isChecked()) {
                    for (File log : Logs.latest(this))
                        put(zip, log.getName(), Logs.read(log));
                }
                written = true;
            } catch (IOException | RuntimeException e) {
                getContentResolver().delete(place, null, null);
            }
        }
        Toast.makeText(this, written ? getString(R.string.report_saved, name) : getString(R.string.report_not_saved),
                Toast.LENGTH_LONG).show();
    }

    private static void put(ZipOutputStream zip, String name, String text) throws IOException {
        zip.putNextEntry(new ZipEntry(name));
        zip.write(text.getBytes(StandardCharsets.UTF_8));
        zip.closeEntry();
    }
}
