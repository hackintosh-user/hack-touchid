//
//  AppDelegate.swift
//  Hackintosh Touch-ID Menu Bar
//
//  Menu bar companion app for the Hackintosh Touch-ID daemon (multi-
//  sensor as of v1.1 -- was VFS5011-only when this app was first
//  built, hence the internal symbol/IPC-prefix names below still
//  saying "VFS5011"; renamed the user-facing branding only, see the
//  comment at the enum below for why the wire-protocol strings and
//  Swift symbol name were deliberately left alone).
//  Listens for distributed notifications posted by the daemon and
//  surfaces them as user notifications + a status item, since the
//  sensor's LED is sometimes too dim to notice on its own.
//
//  IPC DESIGN:
//  Uses CFNotificationCenterGetDistributedCenter() -- the same
//  mechanism vfs5011_daemon.c already uses for
//  com.apple.screenIsLocked/Unlocked. That pairing is proven in the
//  daemon's own code to cross the root-daemon / user-session boundary
//  correctly, so this reuses it instead of introducing an unverified
//  IPC path. IMPORTANT: distributed notifications don't reliably carry
//  userInfo payloads across that root/user boundary -- every event and
//  request below is its own distinct notification name rather than one
//  generic event with a payload dictionary.
//

import Cocoa
import UserNotifications
import ServiceManagement
import Darwin
// WidgetKit's ControlCenter reload API only exists in the macOS 26 SDK
// (Swift 6.2 toolchain). Older toolchains skip it and still build.
#if canImport(WidgetKit) && compiler(>=6.2)
import WidgetKit
#endif

// MARK: - Daemon health-check constants
//
// Must match hack-touchid-agent-install.sh's own LABEL exactly
// ("com.hackintosh.vfs5011agent", per-user domain as of the v2
// plist-location change -- see that script's header). Not derived
// from anywhere else at runtime since this app doesn't share a
// header with the shell installer; if that LABEL ever changes,
// this constant needs updating too.
private let daemonLaunchdLabel = "com.hackintosh.vfs5011agent"
private let daemonReinstallActionID = "com.vfs5011.hackintosh.reinstall_daemon"
private let daemonMissingCategoryID = "com.vfs5011.hackintosh.daemon_missing"

// MARK: - Client update check constants
//
// The client (hack-touchid) is updated by its own updater. This app only
// notices that a newer build exists and offers to run
// `hack-touchid --menu-updater` in a terminal. The branch to compare
// against is read from the client's own VERSION.txt, the same rule the
// client uses, so someone on active-development is only told about newer
// active-development builds.
private let clientUpdateActionID = "com.vfs5011.hackintosh.update_client"
private let clientUpdateCategoryID = "com.vfs5011.hackintosh.client_update"
private let clientSymlinkPath = "/usr/local/bin/hack-touchid"
private let clientRawVersionBaseURL = "https://raw.githubusercontent.com/hackintosh-user/hack-touchid"
private let clientUpdateCheckInterval: TimeInterval = 60 * 60
private let clientUpdateFirstCheckDelay: TimeInterval = 15
// UserDefaults key: the last "version|build" we already notified about,
// so one published build produces one notification, not one per hour.
private let clientUpdateNotifiedKey = "lastNotifiedClientUpdate"

private struct ClientVersionInfo {
    var version = ""
    var build = ""
    var branch = ""
    var critical = false

    // Parses VERSION.txt's KEY=value lines. Returns nil without VERSION=.
    init?(text: String) {
        for rawLine in text.split(whereSeparator: \.isNewline) {
            let line = rawLine.trimmingCharacters(in: .whitespaces)
            if line.hasPrefix("VERSION=") { version = String(line.dropFirst(8)) }
            else if line.hasPrefix("BUILD=") { build = String(line.dropFirst(6)) }
            else if line.hasPrefix("BRANCH=") { branch = String(line.dropFirst(7)) }
            else if line.hasPrefix("CRITICAL=") { critical = line.dropFirst(9).hasPrefix("true") }
        }
        if version.isEmpty { return nil }
    }

    // Same comparison as parse_version_code() in hack_touchid_client.c.
    var versionCode: Int? {
        let trimmed = version.hasPrefix("v") || version.hasPrefix("V") ? String(version.dropFirst()) : version
        let parts = trimmed.split(separator: ".").map { Int($0) }
        guard let major = parts.first ?? nil else { return nil }
        let minor = parts.count > 1 ? (parts[1] ?? 0) : 0
        let patch = parts.count > 2 ? (parts[2] ?? 0) : 0
        return major * 10000 + minor * 100 + patch
    }

    // Same comparison as parse_build_code(): "26B254" = year, letter, number.
    var buildCode: Int? {
        let chars = Array(build)
        guard chars.count >= 4,
              let y1 = chars[0].wholeNumberValue, let y2 = chars[1].wholeNumberValue,
              chars[2].isASCII, chars[2].isUppercase,
              let number = Int(String(chars[3...])),
              let letter = chars[2].asciiValue else { return nil }
        return (y1 * 10 + y2) * 1_000_000 + Int(letter - 65) * 10_000 + number
    }

    func isNewer(than local: ClientVersionInfo) -> Bool {
        guard let remoteCode = versionCode, let localCode = local.versionCode else { return false }
        if remoteCode != localCode { return remoteCode > localCode }
        guard let remoteBuild = buildCode, let localBuild = local.buildCode else { return false }
        return remoteBuild > localBuild
    }
}

// MARK: - Notification names (must match hack-touchid-menubar-ipc.h exactly)
// NOTE: kept as "VFS5011Notification"/"com.vfs5011.hackintosh" even
// after the user-facing rename to "Hackintosh Touch-ID" -- this is a
// wire-protocol identifier shared with hack-touchid-menubar-ipc.c/.h (two
// copies: repo root + Hackintosh-TouchID-Menubar/daemon-patch/). Renaming it
// would mean updating three files in lockstep for zero user-visible
// benefit (nobody sees this string), so it was left alone. Only
// user-facing text (window titles, menu items, notification banners)
// was renamed.
enum VFS5011Notification {
    static let prefix = "com.vfs5011.hackintosh"

    // Daemon -> menu bar app (events)
    static let swipeRequested   = "\(prefix).swipe_requested"
    static let swipeSuccess     = "\(prefix).swipe_success"
    static let swipeFailed      = "\(prefix).swipe_failed"
    static let swipeLockout     = "\(prefix).swipe_lockout"
    static let swipeWeak        = "\(prefix).swipe_weak"
    static let swipeCancelled   = "\(prefix).swipe_cancelled"

    // Daemon -> menu bar app (state confirmation, so the UI is correct
    // even if the app launches after the daemon, or the daemon restarts)
    static let scanningEnabled  = "\(prefix).scanning_enabled"
    static let scanningDisabled = "\(prefix).scanning_disabled"

    // Swipe-to-lock (macOS Tahoe only). Daemon confirms its state with
    // these two, same pattern as scanning.
    static let lockswipeEnabled  = "\(prefix).lockswipe_enabled"
    static let lockswipeDisabled = "\(prefix).lockswipe_disabled"

    // Menu bar app -> daemon (requests; daemon confirms back via the
    // two state notifications above rather than the app assuming the
    // toggle succeeded)
    static let requestEnable    = "\(prefix).request_enable"
    static let requestDisable   = "\(prefix).request_disable"
    static let requestRestart   = "\(prefix).request_restart"
    static let requestState     = "\(prefix).request_state_announce"
    static let requestLockswipeEnable  = "\(prefix).request_lockswipe_enable"
    static let requestLockswipeDisable = "\(prefix).request_lockswipe_disable"

    // Preference pane <-> this app only (the daemon is not involved): the pane asks, this app
    // changes its own setting and confirms, the same pattern as the switches above.
    static let requestCardOverPasswordEnable  = "\(prefix).request_card_over_password_enable"
    static let requestCardOverPasswordDisable = "\(prefix).request_card_over_password_disable"
    static let cardOverPasswordEnabled        = "\(prefix).card_over_password_enabled"
    static let cardOverPasswordDisabled       = "\(prefix).card_over_password_disabled"
}

// MARK: - macOS version helpers

enum MacOSInfo {
    private static func sysctlString(_ name: String) -> String? {
        var size = 0
        guard sysctlbyname(name, nil, &size, nil, 0) == 0, size > 0 else { return nil }
        var buf = [CChar](repeating: 0, count: size)
        guard sysctlbyname(name, &buf, &size, nil, 0) == 0 else { return nil }
        return String(cString: buf)
    }

    /// Darwin 25 == macOS 26 Tahoe. Uses the kernel's own report, so a
    /// spoofed product version does not fool the feature gate.
    /// The Metallica agent creates this file while it runs on a macOS version where it offers
    /// Touch to Lock (the touch sensor's version of Swipe to Lock). Beta: Sequoia and newer for now.
    static var touchLockAvailable: Bool {
        FileManager.default.fileExists(atPath: "/Library/Application Support/VFS5011/touch_lock_available")
    }

    static var lockFeatureName: String { touchLockAvailable ? "Touch to Lock" : "Swipe to Lock" }

    static var isTahoeOrNewer: Bool {
        guard let rel = sysctlString("kern.osrelease"),
              let major = Int(rel.split(separator: ".").first ?? "") else { return false }
        return major >= 25
    }

    /// e.g. "Reported macOS Version: 26.7.1 Tahoe (Darwin: 25.6.0)".
    /// "Reported" because both values come from the kernel and can be
    /// spoofed or compat-mode.
    static var reportedVersionLine: String {
        let product = sysctlString("kern.osproductversion")
        let darwin = sysctlString("kern.osrelease")
        let major = Int((product ?? "").split(separator: ".").first ?? "") ?? 0
        let names = [26: "Tahoe", 15: "Sequoia", 14: "Sonoma", 13: "Ventura", 12: "Monterey", 11: "Big Sur"]
        var parts = product ?? "unknown"
        if let name = names[major] { parts += " \(name)" }
        if let darwin = darwin { parts += " (Darwin: \(darwin))" }
        return "Reported macOS Version: \(parts)"
    }
}

@main
class AppDelegate: NSObject, NSApplicationDelegate, UNUserNotificationCenterDelegate {

    // Explicit entry point. NOT relying on any implicit @main wiring --
    // that magic is normally supplied by Xcode's app target build
    // settings and does not reliably kick in for a plain `swiftc`
    // command-line build. This is exactly what a classic main.swift
    // would do by hand.
    static func main() {
        let app = NSApplication.shared
        let delegate = AppDelegate()
        app.delegate = delegate
        app.run()
    }

    private var statusItem: NSStatusItem!
    // The on-screen auth card (top middle, above every app). Replaces the old
    // Notification Center banners for swipe/touch prompts and results.
    private let authOverlay = AuthOverlay()
    // True from "swipe requested" until a final result (success, lockout, cancelled), so a
    // failed or weak attempt can drop back to the Waiting card.
    private var authEpisodeOpen = false
    // True if that episode began on the lock screen. macOS draws the lock screen above every app
    // window, so there the app falls back to a Notification Center banner, as before.
    private var authEpisodeStartedLocked = false
    // "Cancelled" waits a moment so a success that follows an unlock can cancel it.
    private var pendingCancel: DispatchWorkItem?
    // The daemon can re-arm for a moment right after a success (the unlock itself looks like a new
    // prompt). Anything that starts within this window after a result is not shown.
    private var lastAuthEnd: Date?
    private var suppressedEpisode = false
    private let rearmGraceSeconds: TimeInterval = 4.0
    private var clientUpdateTimer: Timer?
    private var updateResultTimer: Timer?
    private var aboutWindow: NSWindow?
    private var scanningEnabled: Bool = true {
        didSet { updateMenuForCurrentState() }
    }
    // Swipe-to-lock: mirrors what the daemon confirmed, never a guess.
    private var lockSwipeEnabled: Bool = false {
        didSet {
            updateMenuForCurrentState()
            reloadControlCenterControl()
        }
    }

    // MARK: - Lifecycle

    func applicationDidFinishLaunching(_ notification: Notification) {
        // Used by the client's [X] Uninstall: remove the login item, then
        // exit without showing anything.
        if CommandLine.arguments.contains("--unregister-login-item") {
            try? SMAppService.mainApp.unregister()
            NSLog("VFS5011MenuBar: login item unregistered by --unregister-login-item")
            exit(0)
        }

        // This is a menu bar-only utility -- no Dock icon, no main window.
        NSApp.setActivationPolicy(.accessory)

        setupStatusItem()
        registerNotificationCategories()
        requestNotificationPermission()
        registerForDaemonNotifications()
        registerAsLoginItemIfNeeded()

        // The lock screen covers any window, so drop the card as soon as the screen locks.
        DistributedNotificationCenter.default().addObserver(
            forName: Notification.Name("com.apple.screenIsLocked"), object: nil, queue: .main
        ) { [weak self] _ in
            if !AuthOverlay.cardWorksOnLockScreen { self?.authOverlay.hide() }
            self?.authOverlay.resetTyping()
        }

        // Unlocked by any route (password, Apple Watch...): the Waiting card has done its job.
        DistributedNotificationCenter.default().addObserver(
            forName: Notification.Name("com.apple.screenIsUnlocked"), object: nil, queue: .main
        ) { [weak self] _ in
            guard let self = self, self.authEpisodeStartedLocked else { return }
            self.authEpisodeOpen = false // keep authEpisodeStartedLocked: a late "cancelled" must stay quiet
            self.authOverlay.onLockScreen = false
            self.authOverlay.hideWaiting()
        }

        // Preview for design checks: `HackintoshTouchID --overlay-demo` cycles every card.
        if CommandLine.arguments.contains("--overlay-demo") {
            authOverlay.runDemo()
        }

        // Known trigger for a missing/broken daemon (per project notes):
        // a macOS point update wipes it, similar to OCLP root patches
        // getting wiped on update -- the fix is just re-running deploy.
        // Checked on every launch (covers "logged back in after an
        // update installed at restart") and again after wake from
        // sleep (covers "update installed overnight, machine slept
        // through it"), since neither is guaranteed to relaunch this
        // app on its own.
        checkDaemonHealth()
        scheduleClientUpdateChecks()
        showUpdateResult()
        updateResultTimer = Timer.scheduledTimer(withTimeInterval: 30, repeats: true) { [weak self] _ in
            self?.showUpdateResult()
        }
        NSWorkspace.shared.notificationCenter.addObserver(
            self,
            selector: #selector(handleWake),
            name: NSWorkspace.didWakeNotification,
            object: nil
        )
        // This laptop wakes its screen slowly, and the display can drop our window while it
        // sleeps. Put the Waiting card back as the screen comes up, so it is there to see.
        NSWorkspace.shared.notificationCenter.addObserver(
            self,
            selector: #selector(handleScreensWake),
            name: NSWorkspace.screensDidWakeNotification,
            object: nil
        )
    }

    @objc private func handleWake() {
        showUpdateResult()
        checkDaemonHealth()
        checkForClientUpdate()
        handleScreensWake()
    }

    @objc private func handleScreensWake() {
        // The field is empty again after a screen sleep, and a key used to wake it is not typing.
        if isScreenLocked() { authOverlay.resetTyping() }
        for delay in [0.0, 1.5, 4.0] {
            DispatchQueue.main.asyncAfter(deadline: .now() + delay) { [weak self] in
                guard let self = self, self.authEpisodeOpen else { return }
                self.authOverlay.reassertWaiting()
            }
        }
    }

    // MARK: - Login item

    // Registers this app to launch automatically at login, using the
    // modern SMAppService API (macOS 13+ -- matches our
    // LSMinimumSystemVersion). Checked every launch against the real
    // SMAppService status (not a UserDefaults flag) -- a flag would
    // survive even after the person removes the login item in System
    // Settings, wrongly skipping re-registration forever after.
    private func registerAsLoginItemIfNeeded() {
        guard SMAppService.mainApp.status != .enabled else {
            writeSetupStatus()
            return
        }

        do {
            try SMAppService.mainApp.register()
            NSLog("VFS5011MenuBar: registered as a login item")
        } catch {
            NSLog("VFS5011MenuBar: failed to register as a login item: \(error.localizedDescription)")
        }
        writeSetupStatus()
    }

    // MARK: - Setup status file

    // The client's Deploy reads this after launching the app, to tell the
    // person whether notifications and the login item actually got set up.
    // Location: ~/Library/Application Support/Hackintosh Touch-ID/setup.status
    // Format: key=value lines (notifications=, loginitem=, version=).
    // Rewritten after the login item registration and after the
    // notification permission answer, so the last write is the full picture.
    private func writeSetupStatus() {
        UNUserNotificationCenter.current().getNotificationSettings { (settings: UNNotificationSettings) -> Void in
            // Kept as small, fully typed steps on purpose: long interpolated
            // strings and untyped multi-statement closures type-check very
            // slowly on older machines (swiftc looked hung on the DV6).
            var notifications: String = "unknown"
            switch settings.authorizationStatus {
            case .authorized:    notifications = "authorized"
            case .provisional:   notifications = "provisional"
            case .denied:        notifications = "denied"
            case .notDetermined: notifications = "notDetermined"
            default:             notifications = "unknown"
            }

            var loginItem: String = "unknown"
            switch SMAppService.mainApp.status {
            case .enabled:          loginItem = "enabled"
            case .requiresApproval: loginItem = "requiresApproval"
            case .notRegistered:    loginItem = "notRegistered"
            case .notFound:         loginItem = "notFound"
            default:                loginItem = "unknown"
            }

            var version: String = "unknown"
            if let v = Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String {
                version = v
            }

            var text: String = ""
            text += "notifications=" + notifications + "\n"
            text += "loginitem=" + loginItem + "\n"
            text += "version=" + version + "\n"

            let fm: FileManager = FileManager.default
            let bases: [URL] = fm.urls(for: .applicationSupportDirectory, in: .userDomainMask)
            guard let base: URL = bases.first else { return }
            let dir: URL = base.appendingPathComponent("Hackintosh Touch-ID", isDirectory: true)
            let file: URL = dir.appendingPathComponent("setup.status")
            do {
                try fm.createDirectory(at: dir, withIntermediateDirectories: true, attributes: nil)
                try text.write(to: file, atomically: true, encoding: String.Encoding.utf8)
            } catch {
                NSLog("VFS5011MenuBar: could not write setup.status: " + error.localizedDescription)
            }
        }
    }

    func applicationWillTerminate(_ notification: Notification) {
        unregisterForDaemonNotifications()
    }

    // MARK: - Status item / menu

    // MARK: - Automatic update result
    //
    // The root updater leaves its last result in a file. It shows as items at the
    // top of the menu until dismissed, plus one notification per result.

    private let updateResultPath = "/Library/Application Support/HackTouchID/update-result"
    private let updateResultTag = 200

    private func readUpdateResult() -> [String: String]? {
        guard let text = try? String(contentsOfFile: updateResultPath, encoding: .utf8) else { return nil }
        var fields: [String: String] = [:]
        for line in text.split(separator: "\n") {
            let parts = line.split(separator: "=", maxSplits: 1).map(String.init)
            if parts.count == 2 { fields[parts[0]] = parts[1] }
        }
        return fields["id"] == nil || fields["kind"] == nil ? nil : fields
    }

    private func updateResultText(_ result: [String: String]) -> String {
        switch result["kind"] {
        case "success": return "HTID was updated successfully! (build \(result["build"] ?? "?"))"
        case "broken": return "HTID update failed and was not restored. Press 3 in the client."
        default: return "HTID update failed to install. Your client is on the previous version."
        }
    }

    private func showUpdateResult() {
        guard let menu = statusItem.menu else { return }
        while let old = menu.item(withTag: updateResultTag) { menu.removeItem(old) }
        guard let result = readUpdateResult(), let id = result["id"],
              id != UserDefaults.standard.string(forKey: "dismissedUpdateResult") else { return }

        let succeeded = result["kind"] == "success"
        var items: [(String, Selector?)] = [(updateResultText(result), nil)]
        if succeeded {
            items.append(("Launch Client", #selector(launchClientTapped)))
            items.append(("Changelog", #selector(changelogTapped)))
        } else {
            items.append(("Show Log", #selector(showUpdateLogTapped)))
            if result["kind"] == "broken" { items.append(("Launch Client", #selector(launchClientTapped))) }
        }
        items.append(("Dismiss", #selector(dismissUpdateResultTapped)))

        var index = 0
        for (title, action) in items {
            let item = NSMenuItem(title: title, action: action, keyEquivalent: "")
            item.target = self
            item.isEnabled = action != nil
            item.tag = updateResultTag
            menu.insertItem(item, at: index)
            index += 1
        }
        let separator = NSMenuItem.separator()
        separator.tag = updateResultTag
        menu.insertItem(separator, at: index)

        if id != UserDefaults.standard.string(forKey: "notifiedUpdateResult") {
            UserDefaults.standard.set(id, forKey: "notifiedUpdateResult")
            let content = UNMutableNotificationContent()
            content.title = "Hackintosh Touch-ID"
            content.body = updateResultText(result)
            content.categoryIdentifier = succeeded ? "htid.updated" : "htid.updatefailed"
            UNUserNotificationCenter.current().add(
                UNNotificationRequest(identifier: "update-result-\(id)", content: content, trigger: nil))
        }
    }

    @objc private func launchClientTapped() {
        let fileURL = URL(fileURLWithPath: NSTemporaryDirectory()).appendingPathComponent("HTID-Client.command")
        do {
            try "#!/bin/zsh\nexport PATH=\"/usr/local/bin:$PATH\"\nclear\nsudo hack-touchid\n"
                .write(to: fileURL, atomically: true, encoding: .utf8)
            try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: fileURL.path)
            NSWorkspace.shared.open(fileURL)
        } catch {
            NSSound.beep()
        }
    }

    @objc private func changelogTapped() {
        let raw = readUpdateResult()?["branch"] ?? "main"
        let branch = raw.addingPercentEncoding(withAllowedCharacters: .urlPathAllowed) ?? "main"
        if let url = URL(string: "https://github.com/hackintosh-user/hack-touchid/blob/\(branch)/CHANGELOG.md") {
            NSWorkspace.shared.open(url)
        }
    }

    @objc private func showUpdateLogTapped() {
        NSWorkspace.shared.open([URL(fileURLWithPath: "/Library/Logs/htid-autoupdate.log")],
                                withApplicationAt: URL(fileURLWithPath: "/System/Applications/TextEdit.app"),
                                configuration: NSWorkspace.OpenConfiguration())
    }

    @objc private func dismissUpdateResultTapped() {
        UserDefaults.standard.set(readUpdateResult()?["id"], forKey: "dismissedUpdateResult")
        showUpdateResult()
    }

    private func setupStatusItem() {
        // variableLength (not squareLength) lets the item size itself to
        // whatever content actually renders -- squareLength combined
        // with a nil image is exactly how a status item goes invisible.
        statusItem = NSStatusBar.system.statusItem(withLength: NSStatusItem.variableLength)
        if let button = statusItem.button {
            if let customIcon = NSImage(named: "MenuBarIcon") {
                // Template mode: macOS recolors this automatically for
                // light/dark menu bars and Control Center, same as any
                // system status item. The PNG itself is pure black on
                // transparent -- isTemplate is what makes that adaptive.
                customIcon.isTemplate = true
                button.image = customIcon
            } else if let symbolImage = NSImage(
                systemSymbolName: "touchid",
                accessibilityDescription: "Hackintosh Touch-ID Daemon"
            ) {
                // Fallback if the bundled icon didn't load for any
                // reason (e.g. Resources weren't copied into the .app).
                button.image = symbolImage
            } else {
                // Last-resort fallback -- guarantees the item is never
                // an invisible, zero-width sliver in the menu bar.
                button.title = "🫆"
            }
        }
        statusItem.menu = buildMenu()
        statusItem.isVisible = true
    }

    private func buildMenu() -> NSMenu {
        let menu = NSMenu()

        let toggleItem = NSMenuItem(
            title: scanningEnabled ? "Disable Fingerprint Authentication" : "Enable Fingerprint Authentication",
            action: #selector(toggleScanningTapped),
            keyEquivalent: ""
        )
        toggleItem.target = self
        toggleItem.tag = 100 // used to find + relabel this item later
        menu.addItem(toggleItem)

        // Swipe-to-lock is a macOS Tahoe feature, so the item only exists there, except that the
        // Metallica agent (Touch to Lock, beta) also offers it on Sequoia while it is running.
        if MacOSInfo.isTahoeOrNewer || MacOSInfo.touchLockAvailable {
            let lockItem = NSMenuItem(
                title: lockSwipeEnabled ? "Disable \(MacOSInfo.lockFeatureName)" : "Enable \(MacOSInfo.lockFeatureName)",
                action: #selector(toggleLockSwipeTapped),
                keyEquivalent: ""
            )
            lockItem.target = self
            lockItem.tag = 101
            menu.addItem(lockItem)
        }

        // Lock screen only: put the card over the password field instead of under the menu bar
        // (where it covers the date). Off by default.
        let passItem = NSMenuItem(
            title: "Show Cards at the Bottom",
            action: #selector(toggleCardOverPasswordTapped),
            keyEquivalent: ""
        )
        passItem.target = self
        passItem.tag = 103
        passItem.state = AuthOverlay.cardOverPassword ? .on : .off
        menu.addItem(passItem)

        menu.addItem(NSMenuItem.separator())

        let versionItem = NSMenuItem(title: MacOSInfo.reportedVersionLine, action: nil, keyEquivalent: "")
        versionItem.isEnabled = false
        versionItem.tag = 102
        menu.addItem(versionItem)

        menu.addItem(NSMenuItem.separator())

        let aboutItem = NSMenuItem(
            title: "About Hackintosh Touch-ID",
            action: #selector(aboutTapped),
            keyEquivalent: ""
        )
        aboutItem.target = self
        menu.addItem(aboutItem)

        menu.addItem(NSMenuItem.separator())

        let quitItem = NSMenuItem(
            title: "Quit Hackintosh Touch-ID",
            action: #selector(quitTapped),
            keyEquivalent: "q"
        )
        quitItem.target = self
        menu.addItem(quitItem)

        return menu
    }

    private func updateMenuForCurrentState() {
        guard let menu = statusItem.menu,
              let toggleItem = menu.item(withTag: 100) else { return }

        toggleItem.title = scanningEnabled
            ? "Disable Fingerprint Authentication"
            : "Enable Fingerprint Authentication"

        if let lockItem = menu.item(withTag: 101) {
            lockItem.title = lockSwipeEnabled ? "Disable \(MacOSInfo.lockFeatureName)" : "Enable \(MacOSInfo.lockFeatureName)"
            lockItem.state = lockSwipeEnabled ? .on : .off
        }

        // Dim the icon while paused so the state is visible without
        // opening the menu.
        statusItem.button?.appearsDisabled = !scanningEnabled
    }

    // Tells Control Center to re-read the swipe-to-lock control's state
    // (the control itself lives in the optional Tahoe extension, see
    // ControlCenterExtension/README.md). No-op without the macOS 26 SDK.
    private func reloadControlCenterControl() {
        #if canImport(WidgetKit) && compiler(>=6.2)
        if #available(macOS 26.0, *) {
            ControlCenter.shared.reloadControls(ofKind: "com.vfs5011.hackintosh.lockswipe")
        }
        #endif
    }

    // MARK: - Menu actions

    @objc private func aboutTapped() {
        if aboutWindow == nil {
            aboutWindow = makeAboutWindow()
        }
        NSApp.activate(ignoringOtherApps: true)
        aboutWindow?.center()
        aboutWindow?.makeKeyAndOrderFront(nil)
    }

    private func makeAboutWindow() -> NSWindow {
        let window = NSWindow(
            contentRect: NSRect(x: 0, y: 0, width: 360, height: 340),
            styleMask: [.titled, .closable],
            backing: .buffered,
            defer: false
        )
        window.title = "About Hackintosh Touch-ID"
        window.isReleasedWhenClosed = false

        let content = NSView(frame: NSRect(x: 0, y: 0, width: 360, height: 340))

        let icon = NSImageView(frame: NSRect(x: 140, y: 240, width: 80, height: 80))
        icon.image = NSImage(named: "MenuBarIcon") ?? NSImage(systemSymbolName: "touchid", accessibilityDescription: nil)
        icon.imageScaling = .scaleProportionallyUpOrDown
        content.addSubview(icon)

        let title = NSTextField(labelWithString: "Hackintosh Touch-ID")
        title.font = NSFont.boldSystemFont(ofSize: 18)
        title.alignment = .center
        title.frame = NSRect(x: 0, y: 205, width: 360, height: 24)
        content.addSubview(title)

        let subtitle = NSTextField(labelWithString: "Fingerprint Authentication for Hackintosh")
        subtitle.font = NSFont.systemFont(ofSize: 12)
        subtitle.textColor = .secondaryLabelColor
        subtitle.alignment = .center
        subtitle.frame = NSRect(x: 0, y: 185, width: 360, height: 18)
        content.addSubview(subtitle)

        let body = NSTextField(wrappingLabelWithString:
            "Brings supported fingerprint sensors (Validity VFS5011, with more " +
            "in progress) to Hackintosh macOS as a real authentication " +
            "method -- lock screen, System Settings, Finder, installers, " +
            "and more. This menu bar app surfaces swipe prompts and " +
            "results as notifications, since the sensor's LED can be " +
            "hard to notice on its own.")
        body.font = NSFont.systemFont(ofSize: 12)
        body.alignment = .center
        body.frame = NSRect(x: 24, y: 70, width: 312, height: 110)
        content.addSubview(body)

        let link = NSTextField(labelWithString: "github.com/hackintosh-user/hack-touchid")
        link.font = NSFont.systemFont(ofSize: 11)
        link.textColor = .linkColor
        link.alignment = .center
        link.frame = NSRect(x: 0, y: 35, width: 360, height: 18)
        let linkClick = NSClickGestureRecognizer(target: self, action: #selector(openProjectPage))
        link.addGestureRecognizer(linkClick)
        content.addSubview(link)

        window.contentView = content
        return window
    }

    @objc private func openProjectPage() {
        if let url = URL(string: "https://github.com/hackintosh-user/hack-touchid") {
            NSWorkspace.shared.open(url)
        }
    }

    @objc private func toggleScanningTapped() {
        if scanningEnabled {
            postDistributedNotification(VFS5011Notification.requestDisable)
        } else {
            postDistributedNotification(VFS5011Notification.requestEnable)
        }
        // Deliberately NOT flipping `scanningEnabled` here. The menu
        // should reflect what the daemon confirms, not what we hope
        // happened -- avoids the UI lying if a request is ever dropped.
    }

    @objc private func toggleLockSwipeTapped() {
        if lockSwipeEnabled {
            postDistributedNotification(VFS5011Notification.requestLockswipeDisable)
        } else {
            postDistributedNotification(VFS5011Notification.requestLockswipeEnable)
        }
        // Same rule as scanning: the menu follows the daemon's confirmation.
    }

    @objc private func toggleCardOverPasswordTapped(_ sender: NSMenuItem) {
        setCardOverPassword(!AuthOverlay.cardOverPassword)
    }

    // One place for the menu item and the preference pane: save, update the menu check mark,
    // move a card that is already up, and tell the pane.
    private func setCardOverPassword(_ on: Bool) {
        UserDefaults.standard.set(on, forKey: AuthOverlay.cardOverPasswordKey)
        statusItem.menu?.item(withTag: 103)?.state = on ? .on : .off
        authOverlay.reassertWaiting()
        announceCardOverPassword()
    }

    private func announceCardOverPassword() {
        postDistributedNotification(AuthOverlay.cardOverPassword
            ? VFS5011Notification.cardOverPasswordEnabled
            : VFS5011Notification.cardOverPasswordDisabled)
    }

    @objc private func quitTapped() {
        NSApp.terminate(nil)
    }

    // MARK: - Notification permission

    // Registers the "Reinstall Daemon" actionable notification category.
    // Must happen before requestNotificationPermission()/any notification
    // using this category is posted, so it's called first in
    // applicationDidFinishLaunching().
    private func registerNotificationCategories() {
        let reinstallAction = UNNotificationAction(
            identifier: daemonReinstallActionID,
            title: "Reinstall Daemon",
            options: [.foreground]
        )
        let category = UNNotificationCategory(
            identifier: daemonMissingCategoryID,
            actions: [reinstallAction],
            intentIdentifiers: [],
            options: []
        )
        let updateAction = UNNotificationAction(
            identifier: clientUpdateActionID,
            title: "Update Client",
            options: [.foreground]
        )
        let updateCategory = UNNotificationCategory(
            identifier: clientUpdateCategoryID,
            actions: [updateAction],
            intentIdentifiers: [],
            options: []
        )
        let updatedCategory = UNNotificationCategory(
            identifier: "htid.updated",
            actions: [UNNotificationAction(identifier: "htid.launch", title: "Launch Client", options: [.foreground]),
                      UNNotificationAction(identifier: "htid.changelog", title: "Changelog", options: [.foreground])],
            intentIdentifiers: [],
            options: []
        )
        let failedCategory = UNNotificationCategory(
            identifier: "htid.updatefailed",
            actions: [UNNotificationAction(identifier: "htid.log", title: "Show Log", options: [.foreground])],
            intentIdentifiers: [],
            options: []
        )
        UNUserNotificationCenter.current().setNotificationCategories([category, updateCategory,
                                                                      updatedCategory, failedCategory])
        UNUserNotificationCenter.current().delegate = self
    }

    private func requestNotificationPermission() {
        let center = UNUserNotificationCenter.current()
        center.requestAuthorization(options: [.alert, .sound]) { [weak self] granted, error in
            if let error = error {
                NSLog("VFS5011MenuBar: notification permission error: \(error.localizedDescription)")
            } else if !granted {
                NSLog("VFS5011MenuBar: notification permission denied by user")
            }
            self?.writeSetupStatus()
        }
    }

    private func fireLocalNotification(title: String, body: String) {
        let content = UNMutableNotificationContent()
        content.title = title
        content.body = body
        content.sound = .default

        let request = UNNotificationRequest(
            identifier: UUID().uuidString,
            content: content,
            trigger: nil // deliver immediately
        )
        UNUserNotificationCenter.current().add(request) { error in
            if let error = error {
                NSLog("VFS5011MenuBar: failed to post notification: \(error.localizedDescription)")
            }
        }
    }

    // Removes this app's swipe notifications from Notification Center so
    // they don't pile up. The daemon-missing alert (it has a category and
    // an action button) is left alone.
    private func clearSwipeNotifications(after delay: TimeInterval, then completion: (() -> Void)? = nil) {
        DispatchQueue.main.asyncAfter(deadline: .now() + delay) {
            let center = UNUserNotificationCenter.current()
            center.getDeliveredNotifications { delivered in
                let ids = delivered
                    .filter { $0.request.content.categoryIdentifier != daemonMissingCategoryID
                           && $0.request.content.categoryIdentifier != clientUpdateCategoryID }
                    .map { $0.request.identifier }
                if !ids.isEmpty {
                    center.removeDeliveredNotifications(withIdentifiers: ids)
                }
                if let completion = completion {
                    DispatchQueue.main.async { completion() }
                }
            }
        }
    }

    // MARK: - Daemon health check

    // Checked with `launchctl print gui/<uid>/<label>` rather than just
    // testing for the plist file's existence -- the plist can be present
    // but the service still not bootstrapped (or crash-looping), and
    // `launchctl print` is the same command the install script itself
    // already uses to confirm success (see hack-touchid-agent-install.sh),
    // so this mirrors what "installed and running" actually means there.
    // A nonzero exit (launchctl's own convention for "no such service")
    // is treated as "missing" -- good enough to trigger the notification;
    // this deliberately doesn't try to distinguish "never installed" from
    // "wiped by an update" from "crashed", since the fix is the same
    // --deploy-agent re-run either way.
    private func checkDaemonHealth() {
        let uid = getuid()
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/bin/launchctl")
        process.arguments = ["print", "gui/\(uid)/\(daemonLaunchdLabel)"]
        process.standardOutput = FileHandle.nullDevice
        process.standardError = FileHandle.nullDevice

        do {
            try process.run()
            process.waitUntilExit()
            if process.terminationStatus != 0 {
                fireDaemonMissingNotification()
            }
        } catch {
            // Couldn't even launch launchctl -- don't nag the user over
            // something on our end; log and move on rather than firing
            // a possibly-false alarm.
            NSLog("VFS5011MenuBar: daemon health check failed to run launchctl: \(error.localizedDescription)")
        }
    }

    private func fireDaemonMissingNotification() {
        let content = UNMutableNotificationContent()
        content.title = "Hackintosh Touch-ID"
        content.body = "The daemon isn't installed or running. Tap Reinstall Daemon to fix it."
        content.sound = .default
        content.categoryIdentifier = daemonMissingCategoryID

        let request = UNNotificationRequest(
            identifier: "daemon-missing-\(UUID().uuidString)",
            content: content,
            trigger: nil // deliver immediately
        )
        UNUserNotificationCenter.current().add(request) { error in
            if let error = error {
                NSLog("VFS5011MenuBar: failed to post daemon-missing notification: \(error.localizedDescription)")
            }
        }
    }

    // Launches the user's default Terminal app running the actual
    // deploy command, via osascript rather than Process directly --
    // `sudo hack-touchid --deploy-agent` needs an interactive password
    // prompt and a visible window, which only a real Terminal.app
    // session (not a background Process) can give it. Relies on
    // ensure_path_symlink() (hack_touchid_client.c) having already put
    // `hack-touchid` on PATH via /usr/local/bin.
    private func launchDeployAgentInTerminal() {
        let script = """
        tell application "Terminal"
            activate
            do script "sudo hack-touchid --deploy-agent"
        end tell
        """
        let process = Process()
        process.executableURL = URL(fileURLWithPath: "/usr/bin/osascript")
        process.arguments = ["-e", script]
        do {
            try process.run()
        } catch {
            NSLog("VFS5011MenuBar: failed to launch Terminal for --deploy-agent: \(error.localizedDescription)")
        }
    }

    // MARK: - Client update check

    // First check shortly after launch (so it does not compete with the
    // daemon health check and the login-time rush), then hourly. Wake from
    // sleep also checks, see handleWake().
    private func scheduleClientUpdateChecks() {
        DispatchQueue.main.asyncAfter(deadline: .now() + clientUpdateFirstCheckDelay) { [weak self] in
            self?.checkForClientUpdate()
        }
        clientUpdateTimer = Timer.scheduledTimer(withTimeInterval: clientUpdateCheckInterval, repeats: true) { [weak self] _ in
            self?.checkForClientUpdate()
        }
    }

    // The client's VERSION.txt sits next to the real binary, which
    // /usr/local/bin/hack-touchid points at. Missing or unreadable just
    // means "can't check", never an error: the client may not have been
    // run yet.
    private func readLocalClientVersion() -> ClientVersionInfo? {
        let link = URL(fileURLWithPath: clientSymlinkPath).resolvingSymlinksInPath()
        let versionFile = link.deletingLastPathComponent().appendingPathComponent("VERSION.txt")
        guard let text = try? String(contentsOf: versionFile, encoding: .utf8) else { return nil }
        return ClientVersionInfo(text: text)
    }

    private func checkForClientUpdate() {
        guard let local = readLocalClientVersion(), !local.branch.isEmpty,
              let url = URL(string: "\(clientRawVersionBaseURL)/\(local.branch)/VERSION.txt") else { return }

        var request = URLRequest(url: url)
        request.timeoutInterval = 10
        request.cachePolicy = .reloadIgnoringLocalCacheData
        URLSession.shared.dataTask(with: request) { [weak self] data, response, _ in
            // Offline, GitHub down, bad branch: stay quiet, try again next time.
            guard let self = self,
                  let http = response as? HTTPURLResponse, http.statusCode == 200,
                  let data = data, let text = String(data: data, encoding: .utf8),
                  let remote = ClientVersionInfo(text: text),
                  remote.isNewer(than: local) else { return }

            let marker = "\(remote.version)|\(remote.build)"
            DispatchQueue.main.async {
                if UserDefaults.standard.string(forKey: clientUpdateNotifiedKey) == marker { return }
                UserDefaults.standard.set(marker, forKey: clientUpdateNotifiedKey)
                self.fireClientUpdateNotification(local: local, remote: remote)
            }
        }.resume()
    }

    private func fireClientUpdateNotification(local: ClientVersionInfo, remote: ClientVersionInfo) {
        let content = UNMutableNotificationContent()
        content.title = remote.critical ? "Hackintosh Touch-ID: critical update" : "Hackintosh Touch-ID update"
        content.body = "Client v\(remote.version) (\(remote.build)) is available. You are on v\(local.version) (\(local.build))."
        content.sound = .default
        content.categoryIdentifier = clientUpdateCategoryID

        let request = UNNotificationRequest(
            identifier: "client-update-\(UUID().uuidString)",
            content: content,
            trigger: nil // deliver immediately
        )
        UNUserNotificationCenter.current().add(request) { error in
            if let error = error {
                NSLog("VFS5011MenuBar: failed to post client-update notification: \(error.localizedDescription)")
            }
        }
    }

    // Opens a terminal running `hack-touchid --menu-updater`. A small
    // .command file is opened with the system default handler, so it
    // lands in whatever terminal app the person has set as default
    // (Terminal.app unless they changed it). The client asks for sudo
    // itself, so the password prompt appears in that window.
    private func launchClientUpdaterInTerminal() {
        let script = """
        #!/bin/zsh
        export PATH="/usr/local/bin:$PATH"
        hack-touchid --menu-updater
        echo
        echo "Press Return to close this window."
        read
        # Terminal.app only: close this window and quit Terminal if no other window is left.
        # Runs detached so it fires after this shell has exited. Other terminal apps are left alone.
        if [[ "$TERM_PROGRAM" == "Apple_Terminal" ]]; then
            nohup /usr/bin/osascript -e 'delay 0.7' -e 'tell application "Terminal"' -e 'try' -e 'close (every window whose name contains "HTID-Update-Client")' -e 'end try' -e 'delay 0.3' -e 'if (count of windows) is 0 then quit' -e 'end tell' >/dev/null 2>&1 &!
        fi
        exit
        """
        let fileURL = URL(fileURLWithPath: NSTemporaryDirectory()).appendingPathComponent("HTID-Update-Client.command")
        do {
            try script.write(to: fileURL, atomically: true, encoding: .utf8)
            try FileManager.default.setAttributes([.posixPermissions: 0o755], ofItemAtPath: fileURL.path)
            NSWorkspace.shared.open(fileURL)
        } catch {
            NSLog("VFS5011MenuBar: failed to launch the client updater: \(error.localizedDescription)")
        }
    }

    // MARK: - UNUserNotificationCenterDelegate

    // Handles the "Reinstall Daemon" action button tap. Also shows
    // notifications while the app is frontmost (.banner/.sound) --
    // without this, UNUserNotificationCenter silently drops
    // notifications whose posting app is currently active, which would
    // otherwise make the daemon-missing alert invisible if this app
    // happens to be in the foreground (e.g. right after launch).
    func userNotificationCenter(
        _ center: UNUserNotificationCenter,
        willPresent notification: UNNotification,
        withCompletionHandler completionHandler: @escaping (UNNotificationPresentationOptions) -> Void
    ) {
        completionHandler([.banner, .sound])
    }

    func userNotificationCenter(
        _ center: UNUserNotificationCenter,
        didReceive response: UNNotificationResponse,
        withCompletionHandler completionHandler: @escaping () -> Void
    ) {
        if response.notification.request.content.categoryIdentifier == daemonMissingCategoryID,
           response.actionIdentifier == daemonReinstallActionID {
            launchDeployAgentInTerminal()
        }
        if response.notification.request.content.categoryIdentifier == clientUpdateCategoryID,
           response.actionIdentifier == clientUpdateActionID {
            launchClientUpdaterInTerminal()
        }
        switch response.actionIdentifier {
        case "htid.launch": launchClientTapped()
        case "htid.changelog": changelogTapped()
        case "htid.log": showUpdateLogTapped()
        default: break
        }
        completionHandler()
    }

    // MARK: - Distributed notifications (daemon IPC)
    //
    // Uses CFNotificationCenterGetDistributedCenter(), NOT the
    // lower-level Darwin notify center -- see the file header comment.

    private func registerForDaemonNotifications() {
        let center = CFNotificationCenterGetDistributedCenter()
        let observer = Unmanaged.passUnretained(self).toOpaque()

        let names = [
            VFS5011Notification.swipeRequested,
            VFS5011Notification.swipeSuccess,
            VFS5011Notification.swipeFailed,
            VFS5011Notification.swipeLockout,
            VFS5011Notification.swipeWeak,
            VFS5011Notification.swipeCancelled,
            VFS5011Notification.scanningEnabled,
            VFS5011Notification.scanningDisabled,
            VFS5011Notification.lockswipeEnabled,
            VFS5011Notification.lockswipeDisabled,
            // From the preference pane
            VFS5011Notification.requestCardOverPasswordEnable,
            VFS5011Notification.requestCardOverPasswordDisable,
            VFS5011Notification.requestState, // the pane asks every app to announce its state
        ]

        for name in names {
            CFNotificationCenterAddObserver(
                center,
                observer,
                { (_, observerPtr, name, _, _) in
                    guard let observerPtr = observerPtr, let name = name else { return }
                    let mySelf = Unmanaged<AppDelegate>.fromOpaque(observerPtr).takeUnretainedValue()
                    mySelf.handleDaemonNotification(name.rawValue as String)
                },
                name as CFString,
                nil,
                .deliverImmediately
            )
        }

        // On launch, ask the daemon to (re-)announce its current
        // scanning state, since this app may have launched after the
        // daemon and otherwise wouldn't know if scanning is paused.
        postDistributedNotification(VFS5011Notification.requestState)
        clearSwipeNotifications(after: 1.0) // leftovers from before this launch

        // After a cold boot this app can launch before the daemon is up,
        // so the first request goes unanswered. Ask again a few times;
        // the daemon's answer is idempotent.
        for delay in [2.0, 5.0, 10.0, 20.0] {
            DispatchQueue.main.asyncAfter(deadline: .now() + delay) { [weak self] in
                self?.postDistributedNotification(VFS5011Notification.requestState)
            }
        }
    }

    private func unregisterForDaemonNotifications() {
        let center = CFNotificationCenterGetDistributedCenter()
        let observer = Unmanaged.passUnretained(self).toOpaque()
        CFNotificationCenterRemoveEveryObserver(center, observer)
    }

    private func postDistributedNotification(_ name: String) {
        let center = CFNotificationCenterGetDistributedCenter()
        CFNotificationCenterPostNotification(
            center,
            CFNotificationName(name as CFString),
            nil,
            nil,
            true
        )
    }

    // The same flag the daemon reads: present (and true) only while the screen is locked.
    private func isScreenLocked() -> Bool {
        guard let session = CGSessionCopyCurrentDictionary() as? [String: Any] else { return false }
        return (session["CGSSessionScreenIsLocked"] as? Bool) ?? false
    }

    // Unlocked: the overlay card. Locked: a Notification Center banner, because no app window can
    // be drawn above the lock screen.
    private func showAuth(_ kind: AuthOverlayKind, thenWaiting: Bool = false) {
        let locked = isScreenLocked()
        if !locked {
            authOverlay.show(kind, thenWaiting: thenWaiting)
            return
        }
        if AuthOverlay.cardWorksOnLockScreen {
            // The card shows above the lock screen through SkyLight, so no banner is needed.
            authOverlay.show(kind, thenWaiting: thenWaiting)
            return
        }
        authOverlay.hide()
        let body: String
        switch kind {
        case .waiting, .field: body = "Waiting for fingerprint 🔻"
        case .success:       body = "Authenticated ✅"
        case .notRecognized: body = "Not recognized, please try again ❌"
        case .incomplete:    body = "Incomplete swipe, please try again 🔻"
        case .lockout:       body = "Too many attempts, use your password ❌"
        case .cancelled:     return
        }
        clearSwipeNotifications(after: 0) { [weak self] in
            self?.fireLocalNotification(title: "Hackintosh Touch-ID", body: body)
            if kind != .waiting { self?.clearSwipeNotifications(after: 10.0) }
        }
    }

    private func handleDaemonNotification(_ name: String) {
        // Distributed notifications can arrive on a background thread.
        DispatchQueue.main.async { [weak self] in
            guard let self = self else { return }

            switch name {
            case VFS5011Notification.requestCardOverPasswordEnable:
                self.setCardOverPassword(true)

            case VFS5011Notification.requestCardOverPasswordDisable:
                self.setCardOverPassword(false)

            case VFS5011Notification.requestState:
                self.announceCardOverPassword()

            case VFS5011Notification.swipeRequested:
                self.pendingCancel?.cancel()
                if let t = self.lastAuthEnd, Date().timeIntervalSince(t) < self.rearmGraceSeconds {
                    self.suppressedEpisode = true // a re-arm right after a success: stay quiet
                    return
                }
                self.suppressedEpisode = false
                self.authEpisodeOpen = true
                self.authEpisodeStartedLocked = self.isScreenLocked()
                // On the lock screen the Waiting card stays until unlock, cancel or lockout.
                self.authOverlay.waitingIsSticky = self.authEpisodeStartedLocked
                self.authOverlay.onLockScreen = self.authEpisodeStartedLocked
                self.showAuth(.waiting)

            case VFS5011Notification.swipeSuccess:
                self.pendingCancel?.cancel()
                self.suppressedEpisode = false
                self.lastAuthEnd = Date()
                self.authEpisodeOpen = false
                // The unlock can be reported first; the result still belongs where the field was.
                self.authOverlay.onLockScreen = self.authEpisodeStartedLocked
                self.showAuth(.success)

            case VFS5011Notification.swipeFailed:
                if self.suppressedEpisode { return }
                self.showAuth(.notRecognized, thenWaiting: self.authEpisodeOpen)

            case VFS5011Notification.swipeWeak:
                if self.suppressedEpisode { return }
                self.showAuth(.incomplete, thenWaiting: self.authEpisodeOpen)

            case VFS5011Notification.swipeLockout:
                self.pendingCancel?.cancel()
                self.suppressedEpisode = false
                self.lastAuthEnd = Date()
                self.authEpisodeOpen = false
                self.showAuth(.lockout)

            case VFS5011Notification.swipeCancelled:
                self.pendingCancel?.cancel()
                if self.suppressedEpisode { self.suppressedEpisode = false; return }
                let startedLocked = self.authEpisodeStartedLocked
                self.authEpisodeOpen = false
                if startedLocked {
                    // Unlocked with the password: nothing to show, just clear the leftover banner.
                    self.authOverlay.hide()
                    self.clearSwipeNotifications(after: 0)
                } else {
                    let work = DispatchWorkItem { [weak self] in self?.authOverlay.show(.cancelled) }
                    self.pendingCancel = work
                    DispatchQueue.main.asyncAfter(deadline: .now() + 0.8, execute: work)
                }

            case VFS5011Notification.scanningEnabled:
                self.scanningEnabled = true

            case VFS5011Notification.scanningDisabled:
                self.scanningEnabled = false
                self.authEpisodeOpen = false
                self.authOverlay.hide()

            case VFS5011Notification.lockswipeEnabled:
                self.lockSwipeEnabled = true

            case VFS5011Notification.lockswipeDisabled:
                self.lockSwipeEnabled = false

            default:
                break
            }
        }
    }
}


// MARK: - Auth overlay (top middle, above every app)

// The five cards from the design: Waiting (white), Authenticated (green), Not recognized (red),
// Incomplete swipe (yellow) and Cancelled (cyan, with a close button). Lockout reuses the red style.
enum AuthOverlayKind {
    case waiting, field, success, notRecognized, incomplete, lockout, cancelled

    var title: String {
        switch self {
        case .waiting:       return "Waiting for fingerprint"
        case .field:         return "HackTouchID or Password"
        case .success:       return "Authenticated"
        case .notRecognized: return "Not recognized"
        case .incomplete:    return "Incomplete swipe"
        case .lockout:       return "Too many attempts, use your password"
        case .cancelled:     return "Cancelled"
        }
    }
    var subtitle: String? { self == .cancelled ? "Authentication cancelled." : nil }
    var symbol: String {
        switch self {
        case .waiting, .field, .cancelled: return "touchid"
        case .success:             return "checkmark.circle.fill"
        case .notRecognized, .lockout: return "xmark.circle.fill"
        case .incomplete:          return "exclamationmark.circle.fill"
        }
    }
    // System colors, so every card follows light and dark mode and the user's accessibility settings.
    var accent: NSColor {
        switch self {
        case .waiting, .field: return .labelColor
        case .success:       return .systemGreen
        case .notRecognized, .lockout: return .systemRed
        case .incomplete:    return .systemYellow
        case .cancelled:     return .systemTeal
        }
    }
    // Color that washes faintly through the glass. Waiting and Cancelled stay neutral.
    var tint: NSColor? {
        switch self {
        case .waiting, .field, .cancelled: return nil
        default:                   return accent
        }
    }
    // Seconds on screen. nil = stays until the next event (Waiting).
    var lifetime: TimeInterval? {
        switch self {
        case .waiting, .field: return nil
        case .success:       return 1.6
        case .notRecognized, .incomplete: return 2.2
        case .lockout:       return 4.0
        case .cancelled:     return 4.0
        }
    }
}

// Draws one card as a capsule of glass: the system's Liquid Glass on macOS 26 and later, a blurred
// translucent material on older systems. No hard border, color only on the icon (plus a faint wash
// of the result color through the glass), system fonts and colors so it follows light and dark mode.
// Icon on the left, text on the right. The Cancelled card is taller and has a close button.
final class AuthCardView: NSView {
    var onClose: (() -> Void)?
    private let kind: AuthOverlayKind
    // Size multiplier: 1 normally, smaller for the card over the lock screen password field.
    private let s: CGFloat

    // Compact size on the lock screen. Tune with: defaults write <app id> OverlayCompactScale -float 0.88
    static var compactScale: CGFloat {
        let v = UserDefaults.standard.double(forKey: "OverlayCompactScale")
        return v >= 0.5 && v <= 1 ? CGFloat(v) : 0.88
    }

    private static let singleLineHeight: CGFloat = 52
    private static let twoLineHeight: CGFloat = 84

    // `defaults write <app id> OverlayGlass -bool NO` forces the blurred fallback on Tahoe too.
    private static var glassAllowed: Bool {
        (UserDefaults.standard.object(forKey: "OverlayGlass") as? Bool) ?? true
    }
    private static func titleFont(twoLine: Bool, s: CGFloat) -> NSFont {
        NSFont.systemFont(ofSize: (twoLine ? 15 : 14) * s, weight: .semibold)
    }
    private static func subtitleFont(s: CGFloat) -> NSFont {
        NSFont.systemFont(ofSize: 12.5 * s, weight: .regular)
    }

    // Sets a property by name only if this macOS version has it, so a missing property can never crash.
    @discardableResult
    private static func setIfPossible(_ object: NSObject, _ key: String, _ value: Any) -> Bool {
        let setter = "set" + key.prefix(1).uppercased() + String(key.dropFirst()) + ":"
        guard object.responds(to: NSSelectorFromString(setter)) else { return false }
        object.setValue(value, forKey: key)
        return true
    }

    // Returns the backdrop view and the view the card content goes into. NSGlassEffectView is looked
    // up at runtime, so the app still builds with an older SDK and simply uses the fallback there.
    // The third value says which look was built ("glass" or "blur (reason)"), for the style log.
    private static func makeBackdrop(radius: CGFloat, tint: NSColor?) -> (NSView, NSView, String) {
        var fallbackReason = "OverlayGlass is set to NO"
        if glassAllowed {
            if let glassClass = NSClassFromString("NSGlassEffectView") as? NSView.Type {
                let glass = glassClass.init(frame: .zero)
                let host = NSView(frame: .zero)
                if setIfPossible(glass, "contentView", host) {
                    setIfPossible(glass, "cornerRadius", NSNumber(value: Double(radius)))
                    if let tint = tint { setIfPossible(glass, "tintColor", tint.withAlphaComponent(0.30)) }
                    return (glass, host, "glass")
                }
                fallbackReason = "NSGlassEffectView has no contentView setter"
            } else {
                fallbackReason = "NSGlassEffectView class not found on this macOS"
            }
        }
        let effect = NSVisualEffectView(frame: .zero)
        effect.material = .hudWindow
        effect.blendingMode = .behindWindow
        effect.state = .active
        effect.wantsLayer = true
        effect.layer?.cornerRadius = radius
        effect.layer?.cornerCurve = .continuous
        effect.layer?.masksToBounds = true
        effect.layer?.borderWidth = 0.5
        effect.layer?.borderColor = NSColor.white.withAlphaComponent(0.20).cgColor
        let host = NSView(frame: .zero)
        host.translatesAutoresizingMaskIntoConstraints = false
        effect.addSubview(host)
        NSLayoutConstraint.activate([
            host.leadingAnchor.constraint(equalTo: effect.leadingAnchor),
            host.trailingAnchor.constraint(equalTo: effect.trailingAnchor),
            host.topAnchor.constraint(equalTo: effect.topAnchor),
            host.bottomAnchor.constraint(equalTo: effect.bottomAnchor),
        ])
        if let tint = tint {
            host.wantsLayer = true
            host.layer?.backgroundColor = tint.withAlphaComponent(0.14).cgColor
        }
        return (effect, host, "blur (\(fallbackReason))")
    }

    // Writes which look the last card used to /tmp/htid-overlay-style.log (one line, overwritten each
    // time), with the macOS version and the Reduce Transparency setting, so a screenshot that looks
    // wrong can be explained without guessing.
    private static func logStyle(_ style: String, card: String) {
        let stamp = ISO8601DateFormatter().string(from: Date())
        let line = "[\(stamp)] card=\(card) look=\(style) "
            + "macOS=\(ProcessInfo.processInfo.operatingSystemVersionString) "
            + "reduceTransparency=\(NSWorkspace.shared.accessibilityDisplayShouldReduceTransparency)\n"
        try? line.write(toFile: "/tmp/htid-overlay-style.log", atomically: true, encoding: .utf8)
    }

    init(kind: AuthOverlayKind, compact: Bool = false) {
        self.kind = kind
        self.s = compact ? AuthCardView.compactScale : 1
        super.init(frame: .zero)
        let s = self.s
        let twoLine = kind.subtitle != nil
        let height = (twoLine ? AuthCardView.twoLineHeight : AuthCardView.singleLineHeight) * s

        let (backdrop, host, style) = AuthCardView.makeBackdrop(radius: height / 2, tint: kind.tint)
        AuthCardView.logStyle(style, card: kind.title)
        backdrop.translatesAutoresizingMaskIntoConstraints = false
        addSubview(backdrop)
        NSLayoutConstraint.activate([
            backdrop.leadingAnchor.constraint(equalTo: leadingAnchor),
            backdrop.trailingAnchor.constraint(equalTo: trailingAnchor),
            backdrop.topAnchor.constraint(equalTo: topAnchor),
            backdrop.bottomAnchor.constraint(equalTo: bottomAnchor),
        ])

        let icon = NSImageView()
        icon.translatesAutoresizingMaskIntoConstraints = false
        if let img = NSImage(systemSymbolName: kind.symbol, accessibilityDescription: kind.title) {
            let size = NSImage.SymbolConfiguration(pointSize: (twoLine ? 26 : 21) * s, weight: .medium)
            let color = NSImage.SymbolConfiguration(hierarchicalColor: kind.accent)
            icon.image = img.withSymbolConfiguration(size.applying(color))
        }
        host.addSubview(icon)

        let title = NSTextField(labelWithString: kind.title)
        title.translatesAutoresizingMaskIntoConstraints = false
        title.textColor = .labelColor
        title.font = AuthCardView.titleFont(twoLine: twoLine, s: s)
        title.lineBreakMode = .byTruncatingTail

        let stack = NSStackView(views: [title])
        stack.orientation = .vertical
        stack.alignment = .leading
        stack.spacing = 2
        stack.translatesAutoresizingMaskIntoConstraints = false
        if let sub = kind.subtitle {
            let subtitle = NSTextField(labelWithString: sub)
            subtitle.textColor = .secondaryLabelColor
            subtitle.font = AuthCardView.subtitleFont(s: s)
            stack.addArrangedSubview(subtitle)
        }
        host.addSubview(stack)

        NSLayoutConstraint.activate([
            icon.leadingAnchor.constraint(equalTo: host.leadingAnchor, constant: 18 * s),
            icon.centerYAnchor.constraint(equalTo: host.centerYAnchor),
            stack.leadingAnchor.constraint(equalTo: icon.trailingAnchor, constant: 12 * s),
            stack.centerYAnchor.constraint(equalTo: host.centerYAnchor),
        ])

        if kind == .cancelled {
            let close = NSButton(title: "", target: self, action: #selector(closeTapped))
            close.translatesAutoresizingMaskIntoConstraints = false
            close.isBordered = false
            close.image = NSImage(systemSymbolName: "xmark.circle.fill", accessibilityDescription: "Close")?
                .withSymbolConfiguration(NSImage.SymbolConfiguration(pointSize: 18, weight: .regular))
            close.contentTintColor = .secondaryLabelColor
            host.addSubview(close)
            NSLayoutConstraint.activate([
                close.trailingAnchor.constraint(equalTo: host.trailingAnchor, constant: -18 * s),
                close.centerYAnchor.constraint(equalTo: host.centerYAnchor),
                close.widthAnchor.constraint(equalToConstant: 22),
                close.heightAnchor.constraint(equalToConstant: 22),
                stack.trailingAnchor.constraint(lessThanOrEqualTo: close.leadingAnchor, constant: -10),
            ])
        } else {
            stack.trailingAnchor.constraint(lessThanOrEqualTo: host.trailingAnchor, constant: -22 * s).isActive = true
        }

        setAccessibilityElement(true)
        setAccessibilityRole(.staticText)
        setAccessibilityLabel(kind.subtitle.map { "\(kind.title). \($0)" } ?? kind.title)
    }

    required init?(coder: NSCoder) { fatalError("init(coder:) is not used") }

    @objc private func closeTapped() { onClose?() }

    // Card size, measured from the text so it never depends on layout timing. Floors keep the
    // short ones looking like the design.
    var preferredSize: NSSize {
        let twoLine = kind.subtitle != nil
        var textW = (kind.title as NSString).size(withAttributes: [.font: AuthCardView.titleFont(twoLine: twoLine, s: s)]).width
        if let sub = kind.subtitle {
            let subW = (sub as NSString).size(withAttributes: [.font: AuthCardView.subtitleFont(s: s)]).width
            textW = max(textW, subW)
        }
        let iconW: CGFloat = (twoLine ? 30 : 24) * s
        let closeW: CGFloat = (twoLine ? 32 : 0) * s
        let width = ceil(18 * s + iconW + 12 * s + textW + 22 * s + closeW)
        return twoLine ? NSSize(width: max(290 * s, width), height: AuthCardView.twoLineHeight * s)
                       : NSSize(width: max(240 * s, width), height: AuthCardView.singleLineHeight * s)
    }
}

// EXPERIMENT: puts a window into its own window server "space" at the level macOS uses for the
// notification center on the lock screen (400), above the lock screen UI (300). This is the same
// private SkyLight call sequence that other lock screen apps use (for example the MIT licensed
// SkyLightWindow package by Lakr233). Everything is looked up at runtime, so if any symbol is missing
// on a macOS version, `shared` is nil and the app just keeps using banners on the lock screen.
final class SkyLightSpace {
    static let shared: SkyLightSpace? = SkyLightSpace()

    private typealias MainConnectionID = @convention(c) () -> Int32
    private typealias SpaceCreate = @convention(c) (Int32, Int32, Int32) -> Int32
    private typealias SpaceSetAbsoluteLevel = @convention(c) (Int32, Int32, Int32) -> Int32
    private typealias ShowSpaces = @convention(c) (Int32, CFArray) -> Int32
    private typealias SpaceAddWindowsAndRemoveFromSpaces = @convention(c) (Int32, Int32, CFArray, Int32) -> Int32

    private let connection: Int32
    private let space: Int32
    private let addWindows: SpaceAddWindowsAndRemoveFromSpaces

    private init?() {
        guard let h = dlopen("/System/Library/PrivateFrameworks/SkyLight.framework/Versions/A/SkyLight", RTLD_NOW),
              let pConn = dlsym(h, "SLSMainConnectionID"),
              let pCreate = dlsym(h, "SLSSpaceCreate"),
              let pLevel = dlsym(h, "SLSSpaceSetAbsoluteLevel"),
              let pShow = dlsym(h, "SLSShowSpaces"),
              let pAdd = dlsym(h, "SLSSpaceAddWindowsAndRemoveFromSpaces")
        else { return nil }
        let mainConnectionID = unsafeBitCast(pConn, to: MainConnectionID.self)
        let spaceCreate = unsafeBitCast(pCreate, to: SpaceCreate.self)
        let setLevel = unsafeBitCast(pLevel, to: SpaceSetAbsoluteLevel.self)
        let showSpaces = unsafeBitCast(pShow, to: ShowSpaces.self)
        addWindows = unsafeBitCast(pAdd, to: SpaceAddWindowsAndRemoveFromSpaces.self)
        connection = mainConnectionID()
        space = spaceCreate(connection, 1, 0)
        _ = setLevel(connection, space, 400) // kSLSSpaceAbsoluteLevelNotificationCenterAtScreenLock
        _ = showSpaces(connection, [space] as CFArray)
    }

    func delegate(_ window: NSWindow) {
        guard window.windowNumber > 0 else { return }
        _ = addWindows(connection, space, [window.windowNumber] as CFArray, 7)
    }
}

// One borderless panel, reused. Level is the assistive-technology window level, which sits above
// normal windows, full-screen apps and the menu bar, so it needs no notification permission.
final class AuthOverlay {
    private var panel: NSPanel?
    private var hideWork: DispatchWorkItem?
    private let waitingSafetySeconds: TimeInterval = 90 // never leave a stale Waiting card up
    // Lock screen episodes: no safety timer, the card stays until unlock, cancel or lockout.
    var waitingIsSticky = false
    private var currentKind: AuthOverlayKind?

    // Lock screen only: when on (bottom), cards sit over the password field, and the waiting card
    // reads "HackTouchID or Password" until a key is pressed. Clicks and the pointer pass through.
    // Tune the height with: defaults write com.vfs5011.hackintosh.menubar OverlayPasswordYFraction -float 0.092
    static let cardOverPasswordKey = "OverlayOverPassword"
    static var cardOverPassword: Bool { UserDefaults.standard.bool(forKey: cardOverPasswordKey) }
    static var passwordFieldYFraction: CGFloat {
        let v = UserDefaults.standard.double(forKey: "OverlayPasswordYFraction")
        return v > 0 ? CGFloat(v) : 0.092 // field centre, as a share of the screen height from the bottom
    }
    var onLockScreen = false
    private var keyTimer: Timer?
    private var fieldEmptySince = Date() // lock or screen wake: a later key press means typing

    // EXPERIMENT: try to draw the card above the lock screen. Off by default; turn on with
    //   defaults write com.vfs5011.hackintosh.menubar OverlayOnLockScreen -bool YES
    // then quit and relaunch the menu bar app. macOS may still hide it there.
    // On by default. Turn off with: defaults write com.vfs5011.hackintosh.menubar OverlayOnLockScreen -bool NO
    static var lockScreenExperiment: Bool {
        (UserDefaults.standard.object(forKey: "OverlayOnLockScreen") as? Bool) ?? true
    }
    // The card can only show on the lock screen if the SkyLight calls are available.
    static var cardWorksOnLockScreen: Bool { lockScreenExperiment && SkyLightSpace.shared != nil }
    // Diagnostics log only when explicitly set to YES.
    static var overlayDebugLog: Bool { UserDefaults.standard.bool(forKey: "OverlayOnLockScreen") }

    private func makePanel() -> NSPanel {
        let p = NSPanel(contentRect: NSRect(x: 0, y: 0, width: 260, height: 50),
                        styleMask: [.borderless, .nonactivatingPanel],
                        backing: .buffered, defer: false)
        p.isOpaque = false
        p.backgroundColor = .clear
        p.hasShadow = true
        p.isFloatingPanel = true
        p.hidesOnDeactivate = false
        p.becomesKeyOnlyIfNeeded = true
        applyLevel(to: p)
        p.isReleasedWhenClosed = false
        return p
    }

    private func applyLevel(to p: NSPanel) {
        if AuthOverlay.lockScreenExperiment {
            // Same window settings as the SkyLightWindow reference: top level, joins all spaces. The
            // window is moved into the lock screen level space in present().
            p.level = NSWindow.Level(rawValue: Int(Int32.max - 2))
            p.collectionBehavior = [.canJoinAllSpaces, .stationary, .fullScreenAuxiliary, .ignoresCycle]
            // The AppKit switch that allows a window to be shown at the login window / lock screen.
            p.canBecomeVisibleWithoutLogin = true
        } else {
            p.level = NSWindow.Level(rawValue: Int(CGWindowLevelForKey(.assistiveTechHighWindow)))
            p.collectionBehavior = [.canJoinAllSpaces, .stationary, .fullScreenAuxiliary, .ignoresCycle]
        }
    }

    // Shows a card. thenWaiting: after a timed card (a failed or weak attempt) go back to Waiting,
    // because the sensor is still listening.
    func show(_ kind: AuthOverlayKind, thenWaiting: Bool = false) {
        DispatchQueue.main.async { [weak self] in self?.present(kind, thenWaiting: thenWaiting) }
    }

    func hide() {
        DispatchQueue.main.async { [weak self] in self?.dismiss() }
    }

    // Hides the card only if it is the Waiting card (a result card is allowed to finish).
    func hideWaiting() {
        DispatchQueue.main.async { [weak self] in
            if self?.currentKind == .waiting { self?.dismiss() }
        }
    }

    // After a screen wake: bring the Waiting card back if it is the card that should be up.
    func reassertWaiting() {
        DispatchQueue.main.async { [weak self] in
            guard let self = self, self.currentKind == .waiting else { return }
            self.present(.waiting, thenWaiting: false)
        }
    }

    // Only the time since the last key press is read, never which key.
    private var typedSinceFieldEmpty: Bool {
        let idle = CGEventSource.secondsSinceLastEventType(.combinedSessionState, eventType: .keyDown)
        return idle < Date().timeIntervalSince(fieldEmptySince)
    }

    func resetTyping() {
        DispatchQueue.main.async { [weak self] in self?.fieldEmptySince = Date() }
    }

    private func present(_ kind: AuthOverlayKind, thenWaiting: Bool) {
        hideWork?.cancel()
        let panel = self.panel ?? makePanel()
        self.panel = panel

        currentKind = kind
        keyTimer?.invalidate()
        keyTimer = nil
        // Never a Cancelled card on the lock screen.
        if kind == .cancelled && onLockScreen {
            dismiss()
            return
        }
        let atBottom = AuthOverlay.cardOverPassword && onLockScreen
        // Once the user types, nothing covers the field. Success is exempt: the daemon itself
        // types the password on a match.
        if atBottom && kind != .success && typedSinceFieldEmpty {
            panel.orderOut(nil)
            hideWork = nil
            // The sensor is still listening: keep Waiting so it returns after a screen wake.
            if kind != .waiting && !thenWaiting { currentKind = nil } else { currentKind = .waiting }
            return
        }
        let card = AuthCardView(kind: kind == .waiting && atBottom ? .field : kind, compact: atBottom)
        card.onClose = { [weak self] in self?.dismiss() }
        let size = card.preferredSize
        card.frame = NSRect(origin: .zero, size: size)
        panel.contentView = card
        panel.ignoresMouseEvents = (kind != .cancelled) // only the Cancelled card has a button
        applyLevel(to: panel) // follows the experiment flag without a relaunch of the panel

        // Top middle of the screen that has the menu bar, just under it.
        let screen = NSScreen.screens.first ?? NSScreen.main
        let area = screen?.visibleFrame ?? NSRect(x: 0, y: 0, width: 1440, height: 900)
        var x = area.midX - size.width / 2
        var y = area.maxY - size.height - 10
        if atBottom, let full = screen?.frame {
            x = full.midX - size.width / 2
            y = full.minY + full.height * AuthOverlay.passwordFieldYFraction - size.height / 2
        }
        let wasVisible = panel.isVisible && panel.alphaValue > 0.01
        panel.setFrame(NSRect(x: x, y: wasVisible ? y : y + 8, width: size.width, height: size.height), display: true)
        if !wasVisible { panel.alphaValue = 0 }
        panel.orderFrontRegardless()
        if AuthOverlay.lockScreenExperiment { SkyLightSpace.shared?.delegate(panel) }
        NSAnimationContext.runAnimationGroup { ctx in
            ctx.duration = 0.30
            ctx.timingFunction = CAMediaTimingFunction(controlPoints: 0.2, 0.9, 0.3, 1.0) // soft settle
            panel.animator().alphaValue = 1
            panel.animator().setFrame(NSRect(x: x, y: y, width: size.width, height: size.height), display: true)
        }

        NSAccessibility.post(element: NSApp as Any, notification: .announcementRequested,
                             userInfo: [.announcement: kind.subtitle ?? kind.title])

        if AuthOverlay.overlayDebugLog { scheduleLockDiagnostics(for: panel, kind: kind) }

        if atBottom && kind != .success {
            let timer = Timer(timeInterval: 0.03, repeats: true) { [weak self, weak panel] t in
                guard let self = self, self.typedSinceFieldEmpty else { return }
                t.invalidate()
                panel?.alphaValue = 0
                panel?.orderOut(nil) // no fade: the typed dots must show at once
            }
            RunLoop.main.add(timer, forMode: .common)
            keyTimer = timer
        }

        if kind == .waiting && waitingIsSticky { hideWork = nil; return }
        let life = kind.lifetime ?? waitingSafetySeconds
        let work = DispatchWorkItem { [weak self] in
            if thenWaiting { self?.present(.waiting, thenWaiting: false) } else { self?.dismiss() }
        }
        hideWork = work
        DispatchQueue.main.asyncAfter(deadline: .now() + life, execute: work)
    }

    // EXPERIMENT diagnostics: after a card is shown, list what the window server says about the
    // screen into /tmp/htid-overlay-debug.log, so we can see whether our window is on screen while
    // locked and which window (layer) covers it.
    private func scheduleLockDiagnostics(for panel: NSPanel, kind: AuthOverlayKind) {
        let number = panel.windowNumber
        let level = panel.level.rawValue
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.4) {
            let session = CGSessionCopyCurrentDictionary() as? [String: Any]
            let locked = (session?["CGSSessionScreenIsLocked"] as? Bool) ?? false
            var lines: [String] = []
            let stamp = ISO8601DateFormatter().string(from: Date())
            lines.append("[\(stamp)] card=\(kind.title) locked=\(locked) ourWindow=\(number) ourLevel=\(level) shielding=\(CGShieldingWindowLevel()) canBecomeVisibleWithoutLogin=\(panel.canBecomeVisibleWithoutLogin) skyLight=\(SkyLightSpace.shared != nil) panelVisible=\(panel.isVisible) occlusion=\(panel.occlusionState.rawValue)")
            if let info = CGWindowListCopyWindowInfo([.optionOnScreenOnly], kCGNullWindowID) as? [[String: Any]] {
                var ourOnScreen = false
                for w in info {
                    let num = (w[kCGWindowNumber as String] as? Int) ?? -1
                    let layer = (w[kCGWindowLayer as String] as? Int) ?? 0
                    let owner = (w[kCGWindowOwnerName as String] as? String) ?? "?"
                    if num == number { ourOnScreen = true }
                    if layer >= 20 || num == number {
                        let name = (w[kCGWindowName as String] as? String) ?? ""
                        let alpha = (w[kCGWindowAlpha as String] as? Double) ?? 1
                        lines.append("    window \(num) owner=\(owner) name=\"\(name)\" layer=\(layer) alpha=\(alpha)")
                    }
                }
                lines.append("    ourWindowOnScreenList=\(ourOnScreen) totalOnScreen=\(info.count)")
            } else {
                lines.append("    CGWindowListCopyWindowInfo returned nothing")
            }
            let text = lines.joined(separator: "\n") + "\n"
            let path = "/tmp/htid-overlay-debug.log"
            if let h = FileHandle(forWritingAtPath: path) {
                h.seekToEndOfFile(); h.write(text.data(using: .utf8) ?? Data()); h.closeFile()
            } else {
                try? text.write(toFile: path, atomically: true, encoding: .utf8)
            }
        }
    }

    private func dismiss() {
        hideWork?.cancel()
        hideWork = nil
        keyTimer?.invalidate()
        keyTimer = nil
        currentKind = nil
        guard let panel = panel, panel.isVisible else { return }
        NSAnimationContext.runAnimationGroup({ ctx in
            ctx.duration = 0.22
            ctx.timingFunction = CAMediaTimingFunction(name: .easeIn)
            panel.animator().alphaValue = 0
        }, completionHandler: { [weak panel] in
            // A newer card may have been shown while this one faded out.
            if let panel = panel, panel.alphaValue < 0.01 { panel.orderOut(nil) }
        })
    }

    // Design preview: every card for a few seconds each.
    func runDemo() {
        let steps: [(AuthOverlayKind, TimeInterval)] = [
            (.waiting, 0), (.incomplete, 3), (.notRecognized, 6), (.success, 9), (.cancelled, 12), (.lockout, 17)
        ]
        for (kind, delay) in steps {
            DispatchQueue.main.asyncAfter(deadline: .now() + 1 + delay) { [weak self] in self?.show(kind) }
        }
    }
}
