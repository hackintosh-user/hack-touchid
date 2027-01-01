# Changelog

All notable changes to the Hackintosh-TouchID fingerprint authentication project are documented here.

---
## Unreleased | branch `active-development` (v2.1.0)

<!-- Newest first: add new groups and new bullets at the top. -->

### Unlock statistics

- New, experimental: the VFS5011 and Metallica MIS daemons keep a local count of matches and misses (Metallica also logs how long the sensor takes to open). `--stats` shows the last 7 days and `--report` includes it. Nothing is sent anywhere. Redeploy to start counting.

### Main menu privacy

- The `Fingers` row now shows only how many are enrolled, not their names.
- New: `[V] View Enrolled Prints` under Sensor tools asks for the stored password before listing the names.

### Tester tools

- New: `--report` saves a zip on the Desktop with system info and, for sensors that have one, the probe log. It removes your user name, home path and serial lines, and uploads nothing (`scripts/report.sh`). The report includes the full `VERSION.txt`.
- The `--debug` hints now use `script -q` instead of `| tee`, which could hide prompts.

### ELAN 04f3:0c4c and 0c00 (test disabled)

- `--test-0c4c` is disabled: after a test run, Windows Hello stopped accepting a tester's finger (#16). The cause is not known yet. The probes still work.

### Goodix 27c6:5125

- Fixed: the probe now claims the interface that holds the bulk endpoints (#22).

### VFS7552 (138a:0092), pairing follow-up

- New, experimental: `--upload-fw-7552` uploads the sensor firmware (#5).
- New: `--identify-7552` reads the sensor type, read-only (#5).
- New, experimental: `--calibrate-7552` calibrates and saves the results to files (#5).
- New, experimental: `--capture-7552` captures one finger after calibration. The image stays on the sensor and nothing is enrolled (#5). Not yet confirmed on hardware.

### BCM5880 and FPC1022

- New, experimental: `--session-bcm5880` opens an encrypted session (#21). Not yet tested on hardware.
- New, experimental: `--session-fpc` opens a TLS session (#31). Not yet tested on hardware.
- Both builds now need OpenSSL.

### Enrollment

- Fixed: leftover letters from a longer message stayed on the enrollment progress line.

### VFS5011

- Fixed: the daemon only loaded 8 templates in total, so with two or more fingers enrolled some were partly or fully ignored. All enrolled fingers are now loaded.

### Automatic updates

- The update result now shows in the menu bar app (menu items and a notification) instead of a dialog.
- New, experimental: a background updater checks your branch every 6 hours. It builds in a root only folder, redeploys, rolls back if the deploy fails and tells you the result. On by default on `main`; development branches need their own switch. Turn it off in the preference pane or Settings `[AU]`. It is installed by the next Deploy.
- New: `update-blacklist.txt` lists builds with known problems. Listed builds are not installed.

### First launch walkthrough

- New: a step by step setup (sensor, pair and calibrate where the sensor needs it, enroll, verify, deploy, settings). It is offered once on a Mac with nothing deployed, and runs again with `[W]` or `--stage-expo`. It remembers where you stopped.

### VFS7552 (138a:0092)

- `--probe-7552` now also detects `138a:00ab` (HP EliteBook 1030 x360 G3, #13). Read-only; pairing is still `0092` only.
- New, experimental: `--pair-7552` factory resets and pairs the sensor, after you type `ERASE`. It removes every print on the sensor, including Windows Hello. Not yet tested on hardware.

### ELAN 04f3:0c6e

- New, experimental: `./elan_match_test` enrolls one finger in memory and verifies it, using the elanpress matcher. Nothing is saved and there is no unlock yet.

### ELAN 04f3:0c4c and 0c00

- New, experimental: `--test-0c4c` enrolls one finger on the sensor, after you type `ENROLL`, and verifies it. It never deletes or wipes prints. Not yet tested on hardware.

### Chipsailing CS9711

- New, experimental: `--capture-cs9711` reads three touches and prints image statistics. Nothing is saved, and there is no enroll or unlock yet.

### Client and updater

- Updater: "What's new" on development branches now shows the newest Unreleased entries, with their group headings.
- Client: the argument list passed through the sudo re-exec now has room for 40 entries (it was 32, which was close to full).
- Updater: "What's new" now shows the Unreleased entries on development branches instead of reporting that there are none.
- Client: the banner now shows only the version. The build number and branch have their own rows at the bottom of the main menu, under the macOS version.

### PAM (sudo and su)

- New: fingerprint for `sudo` and `su` in any terminal, through a PAM module (`shared/pam/`). `pam_hacktouchid.so` sits in front of the password (`auth sufficient`), never touches the sensor and asks the root fingerprint daemon over a root-only unix socket (`/var/run/hack-touchid-pam.sock`). A match approves the command, anything else (no match, timeout, daemon off, sensor busy) falls through to the normal password prompt. It is skipped when there is no terminal (`sudo -n`, scripts) and inside SSH sessions.
- The daemon gets a new `TRIGGER_PAM` episode that reuses the lock screen capture and match loop. It only answers yes or no, the stored login password is never read for it, and the lock screen takes over if the screen locks during a request.
- Only users listed in `/usr/local/libexec/hack-touchid/pam_users.conf` (root owned, not writable by others) are accepted. `hack-touchid-pam-install.sh install|uninstall|status` builds and installs the module, writes that file and adds the line to `/etc/pam.d/sudo_local` (macOS 14+, survives updates), plus `--service NAME` for other services such as `su`.
- Build and test: `scripts/build_pam.sh` (`--universal`, `--test` runs `shared/pam/pam_selftest.c`, an end-to-end test of module and socket with a fake sensor). Confirmed working on a Tahoe Hackintosh with the VFS5011 sensor.
- Client: Deploy now installs the PAM module automatically when it is missing (never fails Deploy), the main menu status checklist has a `Sudo` row, and Settings `[P]` installs, reinstalls, turns it ON or OFF and uninstalls it.
- PAM: the sudo and su prompt now reads "HackTouchID or Password (wait for the password prompt)", which fits both swipe and touch sensors.

### Metallica MIS

- Metallica MIS (Prometheus): the Metallica agent now has the same PAM socket and `TRIGGER_PAM` episode, so sudo and su work with that sensor too. The sensor's own match is the verdict, the stored password is never read. Not yet tested on a Metallica unit.
- Metallica MIS (Prometheus): when the agent gives up after 4 failed touches it now forgets its kept calibration, so the next sensor session calibrates again. A bad baseline (taken with a finger on the sensor or right after wake) used to stay until the agent restarted, which made every touch fail.
- Metallica MIS agent log: new `[timing]` lines show how long each part of opening the sensor took (device, session including any reset, print list, calibration), and the wake line shows how many ms after wake the sensor came back, so slow first unlocks can be traced.
- Fixed: the System Settings sidebar scrollbar jittering while the Metallica MIS or VFS5011 daemon runs (issue #33). The password field search now skips sidebars and tables.
- Metallica MIS: faster sensor open after a stale TLS session. After the reset, the sensor is now checked every 100 ms instead of waiting a fixed 2 seconds, to shorten the delay before it lights up.

### New sensors

- New sensor, probe only: EGIS ETU905A80-E (`1c7a:05a1`, GitHub issue #15). `sudo hack-touchid --probe-egis --debug` finds the sensor, prints its USB descriptors, claims interface 0, sends the IN-direction start-up reads and four fixed query commands in the EGIS packet framing, and prints what came back. It never enrolls, verifies or wipes anything, never writes to the sensor, and only counts the enrolled prints instead of showing their identifiers. The result tells us whether this sensor speaks the same protocol as libfprint's egismoc driver or needs an SDCP step first. The sources are in their own LGPL 2.1 folder, `egis/`.
- Build: new `egis` sensor family (libusb only). `./prep_and_build.sh --sensor egis` includes the probe, other builds print a "rebuild with" hint. The sensor is detected by the client, but Enroll, Verify and Deploy stay unavailable until the backend exists.
- New sensor, probe only: ELAN WBF / ELAN:ARM-M4 (`04f3:0c4c`, GitHub issue #16). `sudo hack-touchid --probe-0c4c --debug` finds the sensor, prints its USB descriptors, claims interface 0 and sends two short read-only queries in the framing of the Linux elanmoc2 driver: the firmware version and the number of enrolled fingers. It never enrolls, verifies, deletes or wipes anything, never resets the device, and never reads the identifiers of enrolled fingers. The first hardware log showed the version reply is 2 bare bytes with no `0x40` prefix (`03 03`, equal to bcdDevice `0x0303`), so the probe now prints it as version 3.3, accepts replies without the prefix and goes on to the finger count query; only a USB error or a timeout stops it. The result tells us whether the sensor answers the same way on macOS as it does on Linux. The sources are in their own LGPL 2.1 folder, `elanmoc2/`.
- ELAN WBF `04f3:0c00` (GitHub issue #26) is now detected as the same `elanmoc2` family as `04f3:0c4c`: it has its own row in the sensor table and `sudo hack-touchid --probe-0c4c --debug` accepts either ID. Still probe only, Enroll and Verify are not available yet.
- ELAN WBF probe, new flag `--probe-0c4c-fingers` (`sudo hack-touchid --probe-0c4c-fingers --debug`): runs the same read-only probe and then asks the sensor for the stored user ID of each enrolled finger slot, with the same finger info query the Linux driver uses to list prints. It says whether each ID starts with `FP` (made by libfprint) or not (made by something else such as Windows Hello), which tells us whether Verify can use prints that already exist on the sensor. A user ID is a label, not biometric data, and the output reminds testers to check it before posting. Nothing is written to the sensor, no finger is touched or verified, and the plain `--probe-0c4c` still never reads identifiers. Some units answer this query with a short reply until a finger has been verified once, the probe reports that instead of failing.
- Build: new `elanmoc2` sensor family (libusb only). `./prep_and_build.sh --sensor elanmoc2` includes the probe, other builds print a "rebuild with" hint. The sensor is detected by the client, but Enroll, Verify and Deploy stay unavailable until the backend exists.
- New sensor, probe only: Goodix USB fingerprint reader (`27c6:5125`, GitHub issue #22). `sudo hack-touchid --probe-goodix --debug` finds the reader, prints its USB descriptors, claims interface 0, does one standard GET_STATUS read and then only listens on the bulk IN endpoint for half a second. It sends nothing to the sensor, never resets it and never writes to it. The result tells us whether macOS lets libusb open and claim this reader, what its endpoints look like and whether it stays quiet when idle. The sources are in their own LGPL 2.1 folder, `goodix/`, written from scratch (the Linux reference for this reader is GPL, nothing was copied from it).
- New sensor, probe only: Chipsailing CS9711 (`2541:0236`, GitHub issue #24). `sudo hack-touchid --probe-cs9711 --debug` finds the dongle (the Linux driver also lists `2541:9711`, so either ID is accepted), prints its USB descriptors, claims interface 0 and sends exactly one command, the 8 byte state query that the Linux libfprint driver sends first, then reads the 8 byte answer. It never sends the reset or scan command, never captures an image and never writes to the sensor. The sources are in their own LGPL 2.1 folder, `cs9711/`.
- Build: new `goodix` and `cs9711` sensor families (libusb only). `./prep_and_build.sh --sensor goodix` and `--sensor cs9711` include the probes, other builds print a "rebuild with" hint. Both sensors are detected by the client, but Enroll, Verify and Deploy stay unavailable until a backend exists.
- UPEK/AuthenTec TouchStrip (`147e:2016`): Enroll `[1]` and Verify `[2]` now work with this sensor. They use the same swipe capture, minutiae extraction and template volume as the VFS5011, on top of the capture backend a tester confirmed on real hardware. Deploy `[3]` (the lock screen service) is not available for UPEK yet and says so. The `[U]` Test Capture item stays for now.
- New sensor, probe only: Broadcom BCM5880 / Dell ControlVault2 (`0a5c:5834`, GitHub issue #21). `sudo hack-touchid --probe-bcm5880 --debug` prints the USB descriptors, tries to claim interface 0 and sends one init command. Protocol from Amossella's MIT licensed project.
- New sensor, probe only: Fingerprint Cards FPC1022 (`10a5:9200`, GitHub issue #31). `sudo hack-touchid --probe-fpc --debug` prints the USB descriptors, tries to claim interface 0 and sends one read-only state request. Request numbers from CPAht's MIT licensed project.

### Preference pane

- System Settings pane: new switch "Fingerprint for sudo and su" (greyed out until the module is installed). The switch goes through the daemon (`request_pam_enable` / `request_pam_disable`, confirmed with `pam_enabled` / `pam_disabled`) and is stored as the flag file `/Library/Application Support/VFS5011/pam_disabled` (present means OFF, default ON). The PAM socket reads that file on every request, so no restart is needed. The pane has to be rebuilt (`shared/pane/source/build_prefpane.sh`).
- System Settings pane: new switch "Authentication sounds" turns the tone after a matched or a rejected fingerprint on or off (the Glass and Basso cues from the lock screen, the Metallica agent and the client's Authenticate menu). The switch goes through the daemon (`request_sounds_enable` / `request_sounds_disable`, confirmed with `sounds_enabled` / `sounds_disabled`) and is stored as the flag file `/Library/Application Support/VFS5011/sounds_disabled` (present means OFF, default ON). The daemon, the agent and the client check that file right before they play a sound, so no restart is needed. The pane has to be rebuilt (`shared/pane/source/build_prefpane.sh`), and the daemon and the Metallica agent need the new build for the switch to have an effect.
- System Settings pane: redesigned into tabs. General (status, updates, about), Fingerprints, Sensor (only with a Metallica or Prometheus sensor) and Preferences (all the switches). The pane has a fixed size and each tab scrolls inside its own scroll view, so every tab starts at the top (fixes blank space above the header and tabs opening scrolled down).
- System Settings pane: Updates shows the client branch in its own "Branch" row and versions no longer include the branch name. The menu bar app update section is removed. In Status, Client shows the version only and a click shows the build number.
- The pane and the menu bar app have to be rebuilt (the CI bots do it for the prebuilt copies).
- System Settings pane: new "Card position" control (Top or Bottom) in the Preferences tab.

### Authentication cards

- Menu bar app: the on-screen authentication cards (Waiting, Authenticated, Not recognized, Incomplete swipe, Cancelled, lockout) are redesigned. On macOS 26 Tahoe they are drawn in Liquid Glass, on older systems in a blurred translucent material. They are now capsules with no hard colored border: only the icon carries the color (system green, red, yellow, teal) with a faint wash of it through the glass, text and icons use system colors so they follow light and dark mode, and the cards fade in with a soft settle. `HackintoshTouchID --overlay-demo` still shows every card. Hidden switch: `defaults write <app id> OverlayGlass -bool NO` forces the blurred look on Tahoe. The app also writes which look the last card used (glass or blur and why), the macOS version and the Reduce Transparency setting to `/tmp/htid-overlay-style.log`, to explain a card that looks different from expected.
- Menu bar app: new option "Show Cards at the Bottom" (off by default). On the lock screen every authentication card then sits over the password field, and the waiting card reads "HackTouchID or Password". Clicks and the pointer pass through it.
- Menu bar app: pressing a key on the lock screen hides the cards so the typed password is visible, and the Cancelled card no longer appears on the lock screen.

---
## v2.0.2 | November 11th 2026

- Version fix: the project version is now 2.0.2 everywhere it is shown (`VERSION.txt`, `vfs5011_proto.h` which the client and daemon are built with, the README and the website), so the client banner, About, Diagnose and the daemon check all agree. The banner also shows the branch the client tracks, next to the version and build.
- New menu layout: a status checklist with a dot per item (green is good, yellow needs attention) on top, then a two-column menu (Authenticate, Sensor Tools, System, Help and More). The logo stays at the top of every screen, at launch, after an action and in Settings. Settings uses the same style, and the prompts are now `Choice:` and `Settings:`. When the output is not a terminal, the dots and lines fall back to plain ASCII.
- Settings `[7]` is now Switch Branch (it replaces Toggle Beta Updates). The branch list is fetched from GitHub each time (through `git ls-remote`, then the GitHub API, then just main and active-development as a fallback), so a new branch shows up without a client update. A branch is only saved if its `VERSION.txt` can be read, and the client offers to install it right away, since the newest build on another branch is not always newer than what you have.
- `[CM]` Show Recent Commits uses the same branch picker, so you can see the last 5 commits on any branch.
- After an update installs, the client now pins `BRANCH=` in `VERSION.txt` to the branch the update came from, so a branch that ships another branch's `VERSION.txt` can no longer move the client back to main.
- README: the sensor table now lists ELAN `04f3:0c6e` (capture test on the `elan-0c6e` branch), EGIS `1c7a:05a1` (issue #15) and ELAN WBF `04f3:0c4c` (issue #16), and the credits thank @s17765152890-gif for the ELAN capture test.

---
## v2.0.0 | November 10th 2026

- New sensor, fully supported: Prometheus 97 (`138a:0097`), confirmed working on a ThinkPad X1C5. Pairing, calibration, Enroll, Verify, lock screen unlock, padlock unlock and the Settings pane all work. It shares the Metallica MIS driver, so `[P]` Pair, `--enroll-test`, `--verify-test`, `--mmis-connect` and `--mmis-calibrate` apply to it too.
- Fixed 0097 calibration failing with `average() failed for blank image`. The sensor starts streaming image lines as soon as the capture command is accepted, and the first lines were lost because the read was posted afterwards. The client now posts the read first and rebuilds the frames from the line counters, so a few missing lines no longer fail calibration. If calibration still fails, the raw capture is written to `/tmp/htid-calibrate-raw.bin` and `/tmp/htid-calibrate-info.txt` for diagnosis.
- Fixed a 30 second wait, with the sensor light staying off, when a touch's finger-down event was dropped by the sensor. The capture now continues from the capture-complete event.
- New authentication cards in the menu bar app (v1.4.1): a card at the top middle of the screen, above all apps and with no notification permission needed. States: Waiting for fingerprint (only while a prompt needs a finger), Authenticated, Not recognized, Incomplete swipe, Cancelled, and a lockout card. A failed or weak attempt returns to Waiting. New `swipe_cancelled` daemon event and `--overlay-demo` launch argument to preview every card.
- The authentication cards now also show on the lock screen. The card window is moved into a private SkyLight space above the login window, using the technique of the MIT licensed SkyLightWindow package (symbols are loaded at runtime). Banner wording is sensor-neutral instead of "swipe". `defaults write com.vfs5011.hackintosh.menubar OverlayOnLockScreen -bool NO` turns the lock screen card off, and Notification Center banners are used only if the SkyLight symbols are missing.
- Fixed the "Waiting for fingerprint" card flashing back right after Authenticated, because the daemon re-arms right after a success. The menu bar app now ignores new episodes within 4 seconds of a success or lockout.
- Fixed "Cancelled" being reported right after a correct match, because typing the password unlocks the screen before the success event was sent.
- Metallica MIS agent: sleep and wake handling. The sensor session is closed before the Mac sleeps and dropped on wake, the agent waits 2.5 seconds for the USB bus to come back, and a lock screen episode now keeps retrying to open the sensor instead of giving up after 3 attempts. This addresses the sensor not waking for lock screen authentication after a long idle period (reported on a ThinkPad X1C5, awaiting tester confirmation). New log lines: "System going to sleep", "System woke up" and "Sensor session dropped because of sleep or wake".
- Settings pane: Prometheus 97 (`138a:0097`) no longer shows as "not yet supported", and the Fingerprint authentication text no longer assumes a swipe sensor.
- Client: Settings `[CU]` Check for Updates Now opens its own page, "Checking for Updates on <branch>" with a spinner, and keeps the result (up to date, no connection, or the update prompt) on screen until Return, so it no longer looks like the menu just redrew.
- Client: the decorative boot log (the fake kernel lines and timestamps) is gone. The real startup checks still print, and after a clean boot the screen is cleared and the menu is drawn. If a check prints a warning or an error, the screen is left alone. `--q` / `--quiet` keep the plain startup.
- MacPorts support: the build scripts and the client's dependency check now also work with MacPorts (`/opt/local`), so Homebrew is no longer required. `prep_and_build.sh` offers `sudo port install` when only MacPorts is found.
- New sensor: UPEK/AuthenTec TouchStrip (`147e:2016`), experimental, capture test only for now.
- New sensor: Synaptics Metallica MIS, experimental. A native port of python-validity (pairing, secure session, calibration, enroll and verify) now works on real hardware. `[1]` Enroll now enrolls this sensor straight from the menu: it asks before replacing prints already stored on the sensor, sets up a never-paired sensor by itself, and keeps diagnostics in `/var/log/htid-metallica-enroll.log`. If the sensor was paired on Windows or Linux, the client asks once for the laptop's real product name and serial (with hints on where to find them) and remembers them. The sensor light now comes back on before every touch. `--enroll-test`, `--verify-test`, `--list-records`, `--wipe-records`, `--host-product`, `--host-serial` and `--debug` remain for troubleshooting. Fully working on `06cb:009a` (confirmed on a ThinkPad X1C6): Enroll, Verify, lock screen and padlock unlock. `138a:0097` is now supported (see above). `138a:009d` is detected but still in testing.
- Universal client: the project is now Hackintosh-TouchID, `hack-touchid` is added to your PATH, and the template store volume is now `HackTouchIDStore`.
- Sensor-aware setup: `prep_and_build.sh` detects your sensor and installs only what it needs.
- `[1]` Enroll now announces the detected sensor ("Declaring sensor type...") and stops with a clear message for sensors that are capture test only.
- Self-updater: checks at launch and while the menu is open, `[CU]` checks on demand, with `[A]` changelog / `[Y]` install / `[N]` cancel, progress bars, and the `--check-updates` and `--menu-updater` arguments. The menu bar's Update Client button now redeploys the daemon for you after installing.
- Menu bar app: client update notifications with an "Update Client" button and "Reinstall Daemon" health alerts.
- Swipe to Lock (macOS Tahoe only): one swipe locks the screen, with adjustable sensitivity (`[L]`).
- Touch to Lock (macOS Tahoe only, Metallica MIS): a touch from an enrolled finger locks the screen. Confirmed on `06cb:009a`.
- Restore Red Light on wrong finger for VFS5011: the sensor LED now flashes red on an unrecognized finger and the ready light comes back by itself. Brightness, red on/off, the red LED port and a steady ready light are set from Settings `[LED]` in the client.
- Client: new `Login Password` line on the status screen (Stored, Not stored or Unknown). An empty `password.txt` now counts as not stored, and Deploy always reports the result.
- Fixed the template volume staying unlocked but unmounted after a lock, which made the next swipes fail and the daemon go idle.
- Lockout after 4 failed swipes, plus a "swipe was too weak" notification.
- Sensor yield: Enroll, Verify and View Fingerprint work while Swipe to Lock is on.
- New menu items: `[T]` Sensor Test, `[D]` Diagnose (`--diag-pid`), `[X]` Uninstall for any sensor, and a regrouped Settings menu.
- New launch arguments: `--deploy-agent` and `--q` / `--quiet`.
- macOS 14 Sonoma is now the minimum, and `MATCH_THRESHOLD` went from 20 to 40.
- Project website (GitHub Pages) with a guide and the live changelog.

---
## v1.0.5 — August 18th, 2026
- Daemon/client version sync (shared version macro, `--version` flag, client blocks launch on mismatch).
- Added a sensor-presence gate on client startup.
- Moved daemon install path to avoid a recurring space-in-path quoting bug.
- Confirmed working end-to-end on real hardware.

---
## v1.0.4 — August 16th, 2026
- Lowered macOS floor from Sequoia 15 to Ventura 13 across the whole stack; fixed the menu bar app's actual version-floor bug (missing `swiftc -target` flag).
- Fixed a false-notification bug: the daemon would fire a swipe prompt (and automatic failure) on every lock even with no sensor attached.
- Investigated and closed pre-login (login-window) fingerprint auth — architecturally blocked on both approaches tried; decision is to not pursue it further.

---
## v1.0.3 — August 15th, 2026
- Fixed a 3-5 second delay between screen-lock and the swipe prompt appearing (template loading moved off the critical path onto a background thread).
- Added GitHub Actions CI (5 jobs, all green).
- Built the Swift/AppKit menu bar companion app.

---
## v1.0.2 — August 13th, 2026
- Confirmed Passwords.app and Keychain Access as valid auth surfaces.
- Added an OpenCore minimum-version warning gate.

---
## v1.0.1 - August 10th, 2026
- Fixed multi-finger support (daemon now reads all templates in `fingers/`, not just one).

---
## v1.0.0 — Initial release | August 5th 2026
- Built the full capture + matching pipeline from scratch (USB enumeration, sensor init handshake, swipe capture, NBIS minutiae matching).
- Enrollment/matching thresholds set; deployed as a LaunchAgent + NOPASSWD sudoers rule.
- Confirmed working end-to-end on real hardware.
- Template storage on an encrypted APFS volume ("VFSStore"), passphrase in the system keychain.
- Licensed BSD 3-Clause, with credit to NIST/NBIS and to Arseniy Lartsev + AceLan Kao for the original libfprint VFS5011 driver.
