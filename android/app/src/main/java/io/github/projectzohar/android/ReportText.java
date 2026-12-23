package io.github.projectzohar.android;

import android.net.Uri;

import java.util.ArrayList;
import java.util.List;

/** The text of a report, and the address that opens it as a new issue on GitHub. */
final class ReportText {
    static final String PROJECT = "https://github.com/RustySwitchBlade/project-zohar-android";
    /** The most of an address that browsers and GitHub take safely, signing in on the way included. */
    private static final int ADDRESS_MOST = 6000;
    private static final int COMMENT_MOST = 2500;

    String kind = "", title = "", comment = "";
    /** Empty where the player left them out. */
    String device = "", crash = "", play = "";

    /** The whole report. */
    String full() {
        return head() + section("Phone", device) + section("Crash", crash) + section("Log", play);
    }

    private String head() {
        return "**" + kind + "**\n\n" + (comment.trim().isEmpty() ? "(no comment)" : comment.trim()) + "\n";
    }

    private static String section(String name, String text) {
        // A text in a block of code: nothing in it means anything to GitHub, a name with an @ included.
        return text.trim().isEmpty() ? "" : "\n### " + name + "\n```\n" + text.trim().replace("```", "'''") + "\n```\n";
    }

    /**
     * The address of GitHub's page for a new issue with this report in it. An address holds little: the comment and
     * the device go first, then the start of the crash, then as many of the last lines of the log as there is room for.
     */
    Uri address() {
        String said = comment.trim();
        if (said.length() > COMMENT_MOST)
            said = said.substring(0, COMMENT_MOST) + " …";
        final ReportText part = new ReportText();
        part.kind = kind;
        part.comment = said;
        part.device = device;
        final String about = title.trim().isEmpty() ? kind : title.trim();
        for (String line : crash.split("\n")) {
            final String before = part.crash;
            part.crash = before + line + "\n";
            if (length(about, part.full()) > ADDRESS_MOST * 3 / 4) {
                part.crash = before;
                break;
            }
        }
        final List<String> lines = new ArrayList<>(List.of(play.split("\n")));
        while (!lines.isEmpty()) {
            final String before = part.play;
            part.play = lines.remove(lines.size() - 1) + "\n" + before;
            if (length(about, part.full()) > ADDRESS_MOST) {
                part.play = before;
                break;
            }
        }
        return build(about, part.full());
    }

    private static int length(String title, String body) {
        return build(title, body).toString().length();
    }

    private static Uri build(String title, String body) {
        return Uri.parse(PROJECT + "/issues/new").buildUpon().appendQueryParameter("title", title)
                .appendQueryParameter("body", body).build();
    }
}
