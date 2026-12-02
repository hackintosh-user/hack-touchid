/*
 * hack-touchid-menubar-ipc.h
 *
 * Daemon-side glue for the optional VFS5011 menu bar companion app.
 * #include this from vfs5011_daemon.c.
 *
 * REVISED: uses CFNotificationCenterGetDistributedCenter(), the exact
 * same mechanism vfs5011_daemon.c already uses for
 * com.apple.screenIsLocked / com.apple.screenIsUnlocked. That pairing is
 * already proven in this codebase to cross the root-daemon /
 * user-session boundary correctly -- reusing it here instead of the
 * lower-level Darwin `notify` API means no new cross-UID behavior to
 * verify, and it matches the existing code style
 * (notification_callback / CFNotificationCenterAddObserver in main()).
 *
 * IMPORTANT: distributed notifications carry userInfo only within a
 * single UID's session reliably; across the root/user boundary (as
 * here), don't rely on it -- exactly like the existing
 * screenIsLocked/Unlocked handling, every event and request below is
 * its own distinct notification name rather than one name + a payload.
 * Keep these strings byte-for-byte in sync with VFS5011Notification in
 * AppDelegate.swift.
 */

#ifndef VFS5011_MENUBAR_IPC_H
#define VFS5011_MENUBAR_IPC_H

#include <stdbool.h>

/* --- Notification names (must match AppDelegate.swift exactly) --- */

#define VFS5011_NOTIFY_PREFIX "com.vfs5011.hackintosh"

/* Daemon -> menu bar app (events) */
#define VFS5011_NOTIFY_SWIPE_REQUESTED   VFS5011_NOTIFY_PREFIX ".swipe_requested"
#define VFS5011_NOTIFY_SWIPE_SUCCESS     VFS5011_NOTIFY_PREFIX ".swipe_success"
#define VFS5011_NOTIFY_SWIPE_FAILED      VFS5011_NOTIFY_PREFIX ".swipe_failed"
#define VFS5011_NOTIFY_SWIPE_LOCKOUT     VFS5011_NOTIFY_PREFIX ".swipe_lockout"
#define VFS5011_NOTIFY_SWIPE_WEAK        VFS5011_NOTIFY_PREFIX ".swipe_weak"
#define VFS5011_NOTIFY_SWIPE_CANCELLED   VFS5011_NOTIFY_PREFIX ".swipe_cancelled"

/* Daemon -> menu bar app (state confirmation) */
#define VFS5011_NOTIFY_SCANNING_ENABLED  VFS5011_NOTIFY_PREFIX ".scanning_enabled"
#define VFS5011_NOTIFY_SCANNING_DISABLED VFS5011_NOTIFY_PREFIX ".scanning_disabled"

/* Daemon -> menu bar app (swipe-to-lock state confirmation) */
#define VFS5011_NOTIFY_LOCKSWIPE_ENABLED  VFS5011_NOTIFY_PREFIX ".lockswipe_enabled"
#define VFS5011_NOTIFY_LOCKSWIPE_DISABLED VFS5011_NOTIFY_PREFIX ".lockswipe_disabled"

/* Daemon -> menu bar app / pane (fingerprint-for-sudo state confirmation, v2.1.0) */
#define VFS5011_NOTIFY_PAM_ENABLED  VFS5011_NOTIFY_PREFIX ".pam_enabled"
#define VFS5011_NOTIFY_PAM_DISABLED VFS5011_NOTIFY_PREFIX ".pam_disabled"

/* Daemon -> pane (authentication sounds state confirmation, v2.1.0) */
#define VFS5011_NOTIFY_SOUNDS_ENABLED  VFS5011_NOTIFY_PREFIX ".sounds_enabled"
#define VFS5011_NOTIFY_SOUNDS_DISABLED VFS5011_NOTIFY_PREFIX ".sounds_disabled"

/* Daemon -> client (the sensor has been released after a yield request) */
#define VFS5011_NOTIFY_YIELD_READY       VFS5011_NOTIFY_PREFIX ".yield_ready"

/* Menu bar app (or the Control Center control) -> daemon (requests) */
#define VFS5011_NOTIFY_REQUEST_ENABLE    VFS5011_NOTIFY_PREFIX ".request_enable"
#define VFS5011_NOTIFY_REQUEST_DISABLE   VFS5011_NOTIFY_PREFIX ".request_disable"
#define VFS5011_NOTIFY_REQUEST_RESTART   VFS5011_NOTIFY_PREFIX ".request_restart"
#define VFS5011_NOTIFY_REQUEST_STATE     VFS5011_NOTIFY_PREFIX ".request_state_announce"
#define VFS5011_NOTIFY_REQUEST_LOCKSWIPE_ENABLE  VFS5011_NOTIFY_PREFIX ".request_lockswipe_enable"
#define VFS5011_NOTIFY_REQUEST_LOCKSWIPE_DISABLE VFS5011_NOTIFY_PREFIX ".request_lockswipe_disable"
#define VFS5011_NOTIFY_REQUEST_PAM_ENABLE        VFS5011_NOTIFY_PREFIX ".request_pam_enable"
#define VFS5011_NOTIFY_REQUEST_PAM_DISABLE       VFS5011_NOTIFY_PREFIX ".request_pam_disable"
#define VFS5011_NOTIFY_REQUEST_SOUNDS_ENABLE     VFS5011_NOTIFY_PREFIX ".request_sounds_enable"
#define VFS5011_NOTIFY_REQUEST_SOUNDS_DISABLE    VFS5011_NOTIFY_PREFIX ".request_sounds_disable"

/*
 * Preference pane (or any UI) -> daemon: set the match threshold. One distinct
 * notification per allowed value, "request_threshold_<N>" with N in
 * {20,25,30,35,40}, because userInfo does not reliably cross the root/user
 * boundary (see the note at the top). The daemon writes
 * VFS5011_MATCH_THRESHOLD_CONF_PATH (the file the client's Settings [6] and
 * the daemon's load_match_threshold() already use) and confirms with
 * "threshold_changed". The daemon re-reads that file on every scored swipe,
 * so no restart is needed.
 */
#define VFS5011_NOTIFY_REQUEST_THRESHOLD_PREFIX VFS5011_NOTIFY_PREFIX ".request_threshold_"
#define VFS5011_NOTIFY_THRESHOLD_CHANGED        VFS5011_NOTIFY_PREFIX ".threshold_changed"
#define VFS5011_MATCH_THRESHOLD_CONF_PATH \
    "/usr/local/libexec/hack-touchid/match_threshold.conf"

/* Client -> daemon: free the sensor for the duration of an Enroll/Verify/test, then hand it back */
#define VFS5011_NOTIFY_REQUEST_YIELD_BEGIN VFS5011_NOTIFY_PREFIX ".request_yield_begin"
#define VFS5011_NOTIFY_REQUEST_YIELD_END   VFS5011_NOTIFY_PREFIX ".request_yield_end"

/*
 * Path to the persisted pause/resume flag. Presence of this file means
 * scanning is paused. Survives daemon restarts since the on-disk state
 * is the source of truth -- the in-memory flag is just a fast-path
 * cache of it. Adjust if you keep daemon state elsewhere.
 */
#define VFS5011_SCANNING_DISABLED_FLAG_PATH \
    "/Library/Application Support/VFS5011/scanning_disabled"

/*
 * Path to the persisted swipe-to-lock flag. Presence of this file means
 * swipe-to-lock is ON. Same pattern as the scanning flag above, and
 * also what the Control Center control reads (read-only) to draw its
 * current state, so the file stays the single source of truth for the
 * daemon, the menu bar app and the control.
 */
#define VFS5011_LOCKSWIPE_ENABLED_FLAG_PATH \
    "/Library/Application Support/VFS5011/lockswipe_enabled"

/*
 * Path to the persisted "fingerprint for sudo/su is OFF" flag (v2.1.0). Presence
 * of this file means the PAM socket answers UNAVAILABLE and sudo asks for the
 * password; absence means ON. Default is ON, so a machine that installed the PAM
 * module keeps working. The PAM socket (shared/pam/hack-touchid-pam-server.h)
 * reads this same file, keep the two paths identical.
 */
#define VFS5011_PAM_DISABLED_FLAG_PATH \
    "/Library/Application Support/VFS5011/pam_disabled"

/*
 * Path to the persisted "authentication sounds are OFF" flag (v2.1.0). Presence
 * of this file means no tone plays after a successful or a rejected fingerprint;
 * absence means ON, which is the default. The file is the only state: the daemon,
 * the Metallica agent and the client all stat it right before they would play a
 * sound, so a change in the pane takes effect without a restart. The client
 * (hack_touchid_client.c) has its own copy of this path, keep the two identical.
 */
#define VFS5011_SOUNDS_DISABLED_FLAG_PATH \
    "/Library/Application Support/VFS5011/sounds_disabled"

/*
 * Call once from main(), after the screenIsLocked/Unlocked observers
 * are registered and before CFRunLoopRun(). Registers observers on the
 * distributed notification center for the four "request_*" names, and
 * restores the in-memory scanning flag from the on-disk flag file so a
 * daemon restart doesn't forget a pause.
 */
void vfs5011_menubar_ipc_init(void);

/*
 * Returns true if arm_polling_for_trigger() should proceed. Call this
 * as the very first line of arm_polling_for_trigger(), before any
 * printf/template loading/state change -- if false, log and return
 * immediately, exactly like the existing "no templates available"
 * early-return right below it.
 */
bool vfs5011_scanning_is_enabled(void);

/* Returns true if swipe-to-lock is switched on (persisted across restarts). */
bool vfs5011_lockswipe_is_enabled(void);

/* Returns true if fingerprint for sudo/su is switched on (the default). */
bool vfs5011_pam_is_enabled(void);

/* Returns true if the authentication sounds are switched on (the default).
 * Reads the flag file each time, so call it right before playing a sound. */
bool vfs5011_sounds_are_enabled(void);

/*
 * Registers a callback that runs on the main run loop whenever the menu
 * bar app or the Control Center control asks to turn swipe-to-lock on or
 * off. By the time it runs, vfs5011_lockswipe_is_enabled() already
 * returns the new value. The daemon uses it to arm or disarm the sensor.
 * Call before vfs5011_menubar_ipc_init().
 */
void vfs5011_set_lockswipe_handler(void (*handler)(bool enabled));

/*
 * Registers a callback that runs on the main run loop when the client asks
 * the daemon to yield the sensor (begin == true) or take it back
 * (begin == false). Call before vfs5011_menubar_ipc_init().
 */
void vfs5011_set_yield_handler(void (*handler)(bool begin));

/* Tells the client the sensor is released and safe to open. */
void vfs5011_notify_yield_ready(void);

/* Fire-and-forget event posts. */
void vfs5011_notify_swipe_requested(void); /* after successfully entering STATE_POLLING */
void vfs5011_notify_swipe_success(void);   /* after a match is confirmed AND typed */
void vfs5011_notify_swipe_failed(void);    /* after a real captured swipe scores below MATCH_THRESHOLD */
void vfs5011_notify_swipe_weak(void);      /* a swipe was captured but had too few minutiae to be scored */
void vfs5011_notify_swipe_lockout(void);   /* too many failed swipes in a row: the episode is over, use the password */
/* The auth episode ended without a result (prompt dismissed, screen unlocked another way, could not start).
 * Only posts if an episode is still open, i.e. no success or lockout was announced for it, so it is safe to
 * call from every place an episode ends. */
void vfs5011_notify_swipe_cancelled(void);
/* Call the moment a match is confirmed, BEFORE the password is typed: typing unlocks the screen, and the
 * unlock handler would otherwise report the episode as cancelled before the success event is posted. */
void vfs5011_episode_matched(void);

#endif /* VFS5011_MENUBAR_IPC_H */
