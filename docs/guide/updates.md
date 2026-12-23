# Updates

The launcher can ask GitHub whether a newer release of Project Zohar is out. When one is, it names the version and offers to open the release's page, where the archive is downloaded by hand. The launcher downloads and installs nothing, and it works the same on Windows, Linux, the Steam Deck and macOS.

The check is on by default and can be turned off in Settings. When it is off, the program contacts nothing unless the user presses Check for updates now.

[Running the program](running.md) covers the launcher as a whole.

[← Back to the index](../README.md)

## Checking

Two rows in the section Updates of the Advanced tab of the Settings screen control the check:

| Row | What it does |
| --- | --- |
| Check for updates at start | When on, the launcher asks at each start, in the background (`launcher.check_updates`, on by default) |
| Check for updates now | Asks at once and shows the answer: a newer release, "You have the newest version", or why GitHub could not be asked |

`--no-update-check` stops the check at a start even when the setting is on. The launcher does not check either when it is started for a test or a picture (`--launcher-open`, `--launcher-frames`, `--hidden`), or for an automatic conversion.

## The question

When the newest release is newer than the running program, the launcher shows "Project Zohar X.Y.Z is out. You have A.B.C." with three buttons:

| Button | What it does |
| --- | --- |
| Open release page | Opens the release's page on GitHub in the browser |
| Later | Closes the dialog. A check at the next start asks again |
| Skip this version | Closes the dialog, and checks at the start do not ask about this version again (`launcher.update_skipped`). A newer release is asked about as before, and Check for updates now always shows the answer |

The question of a check at the start waits while another dialog or screen of the launcher is open. The check runs only in the launcher, never over a running game.

## What is sent

The check makes one request: a HEAD request over HTTPS to `https://github.com/OpokXeno/project-zohar/releases/latest`. GitHub answers with a redirect to the page of the newest release, `.../releases/tag/X.Y.Z`, which the launcher reads without following it. Drafts and pre-releases are left out by GitHub. A tag that is no version is not offered.

The request carries the program's name and version in its User-Agent (`ProjectZohar/0.2.1`) and nothing else: no cookie, no identifier, nothing of the user's data or settings. It does not use GitHub's API, so the API's limit of requests per address does not apply.

## Without a network

When there is no network, GitHub does not answer within ten to twenty seconds, or the answer is no release, a check at the start shows nothing and writes one line to the launcher's log (`data/logs/launcher.log`). Check for updates now shows the reason.

On Windows the request goes through WinHTTP, part of the system. On Linux, the Steam Deck and macOS the launcher loads the system's libcurl (`libcurl.so.4`, `libcurl-gnutls.so.4`, `libcurl.so` or `libcurl.4.dylib`) when the first check runs. Without it, or with a libcurl that cannot be limited to HTTPS, the check says "libcurl is not installed" (or why it cannot be used) and the launcher goes on. Nothing of libcurl is shipped.

## For developers

| File | What it holds |
| --- | --- |
| `app/update/update_core.h` | The versions and the reading of the redirect's address. No network, tested by `test_update` |
| `app/update/update_http.h` | The one HEAD request: WinHTTP on Windows, libcurl loaded by name elsewhere |
| `app/update/update.h` | The check on a thread of its own, whose state the launcher reads each frame |
| `app/launcher/launcher.cpp` | The setting, Check for updates now, and the dialog |

The program `zohar.exe` needs `winhttp.dll` for this request. `tools/ci/legal_scan.py` allows that library for the program alone; every other network library or import stays refused, and the achievements module stays the only part that talks to RetroAchievements.

`--update-source FILE` tests the check without GitHub: the first line of `FILE` is taken as the address the redirect would give, for example `https://github.com/OpokXeno/project-zohar/releases/tag/9.9.9`. With `--launcher-open update=page`, `update=later` or `update=skip` a hidden run with `--launcher-frames N` checks and answers the question at once (`page` writes the address to the log instead of opening the browser). Give such a run its own `--data-dir`.
