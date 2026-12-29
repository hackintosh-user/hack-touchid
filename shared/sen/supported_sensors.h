/*
 * supported_sensors.h
 *
 * Single registry of every fingerprint sensor this project knows
 * about. hack_touchid_client.c probes the USB bus against this table
 * at startup, on [1] Enroll, on [2] Verify, and on [3] Deploy -- one
 * source of truth so a new sensor is added here once and the client
 * automatically knows its VID:PID, which daemon binary owns it, and
 * whether its capture backend actually exists yet.
 *
 * Adding a new sensor:
 *   1. Add a row below with its VID:PID and a display name.
 *   2. Build its capture backend as its own <name>_daemon.c, following
 *      vfs5011_daemon.c's structure (NBIS matching / template storage /
 *      LaunchAgent IPC are all reusable as-is -- only the USB init
 *      handshake and image capture are sensor-specific).
 *   3. Flip backend_available to true once that daemon is built,
 *      tested on real hardware, and its own hack-touchid-agent-install.sh-
 *      style installer exists.
 *   4. Fill in .family, .deps_build and .deps_runtime. The build
 *      scripts (prep_and_build.sh and friends) and the client's
 *      launch-time dependency check both read these, so a user only
 *      ever installs what their own sensor needs. Rows that share a
 *      family string share one build (e.g. the three Metallica MIS
 *      identities are all family "metallica").
 * Until backend_available is true, the client will detect the sensor
 * and say so, but Enroll/Verify/Deploy will refuse with a clear
 * "not yet implemented" message rather than pretending to work.
 */

#ifndef __SUPPORTED_SENSORS_H
#define __SUPPORTED_SENSORS_H

#include <stddef.h>

/* Third-party dependencies a sensor family can need. Each bit maps to
 * a Homebrew formula in ht_dep_formula() below. */
#define HT_DEP_LIBUSB       (1u << 0)  /* every sensor: USB access */
#define HT_DEP_OPENSSL      (1u << 1)  /* Metallica MIS: ECDH/HMAC/SHA session crypto */
#define HT_DEP_INNOEXTRACT  (1u << 2)  /* Metallica MIS: unpacks Lenovo's firmware installer */
#define HT_DEP_SEVENZIP     (1u << 3)  /* VFS7552: unpacks HP's 7-Zip SoftPaq (innoextract can't) */
#define HT_DEP_ALL (HT_DEP_LIBUSB | HT_DEP_OPENSSL | HT_DEP_INNOEXTRACT | HT_DEP_SEVENZIP)

typedef struct {
    const char *family;            /* build family: "vfs5011", "upek", "metallica", "vfs7552", "egis", "elan", "elanmoc2", "goodix" or "cs9711" */
    unsigned deps_build;           /* HT_DEP_* bits needed to compile and link this family */
    unsigned deps_runtime;         /* HT_DEP_* bits needed while the client/daemon runs */
    const char *display_name;      /* shown in the client, e.g. "VFS5011" */
    unsigned short vid;
    unsigned short pid;
    const char *daemon_binary_name; /* installed under /usr/local/libexec/hack-touchid/ */
    const char *install_script_name; /* path relative to the repo root, e.g. "vfs5011/hack-touchid-agent-install.sh", run alongside the client */
    int backend_available;          /* 1 = Enroll/Verify/Deploy actually work, 0 = detected only */
} hack_touchid_sensor_t;

static const hack_touchid_sensor_t HACK_TOUCHID_SENSORS[] = {
    {
        .family              = "vfs5011",
        .deps_build          = HT_DEP_LIBUSB,
        .deps_runtime        = HT_DEP_LIBUSB,
        .display_name        = "Validity VFS5011",
        .vid                  = 0x138a,
        .pid                  = 0x0018,
        .daemon_binary_name   = "vfs5011_daemon",
        .install_script_name  = "vfs5011/hack-touchid-agent-install.sh",
        .backend_available    = 1,
    },
    {
        /* r/hackintosh-confirmed on a ThinkPad T420 (Aug 16 2026); the
         * committed first multi-sensor target. Capture backend now
         * exists in upek_daemon.c/upek_proto.h, ported directly from
         * libfprint's upeksonly.c (register read/write + interrupt +
         * bulk image stream, no blob playback or handshake needed --
         * a simpler port than VFS5011 or Metallica MIS).
         * Aug 29: wired into hack_touchid_client.c's capture dispatch
         * (capture_fingerprint_image() now branches on g_detected_sensor
         * instead of being hardcoded to VFS5011 -- see upek_daemon.h)
         * behind a new experimental [U] Test Capture menu item, so
         * Cold_Salamander7764 can run a real capture test straight from
         * the client instead of separately building upek_daemon.c's own
         * UPEK_STANDALONE_TEST smoke-test binary. That menu item is
         * intentionally NOT the same as backend_available=1: it proves
         * capture produces a plausible image, not that the full
         * Enroll/Verify/Deploy flow works end-to-end. backend_available
         * stays 0 -- and Enroll/Verify/Deploy keep refusing for this
         * sensor exactly as before -- until that real-hardware pass via
         * [U] actually happens and looks good, same policy as Metallica
         * MIS below. install_script_name is still a placeholder; no
         * installer exists until backend_available flips.
         * Nov 14: the real-hardware pass happened (capture works, 144x384
         * image, 41 minutiae) and Enroll [1] and Verify [2] are now open
         * for this sensor through sensor_can_enroll_verify() in
         * hack_touchid_client.c, which accepts it even with
         * backend_available 0. The flag stays 0 because Deploy [3] and
         * the Fpbootd daemon also read it and UPEK has no daemon or
         * installer yet. */
        .family              = "upek",
        .deps_build          = HT_DEP_LIBUSB,
        .deps_runtime        = HT_DEP_LIBUSB,
        .display_name        = "UPEK/AuthenTec TouchStrip",
        .vid                  = 0x147e,
        .pid                  = 0x2016,
        .daemon_binary_name   = "upek_daemon",
        .install_script_name  = "upek/upek_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* p0cketl1nt confirmed on a ThinkPad X1C6 (Aug 2026): enumerates
         * cleanly on Sequoia 15.7.1 as a Vendor-Specific Device, Built-In:
         * Yes, no macOS driver claiming it -- same unclaimed-but-visible
         * floor VFS5011 had. Harder than VFS5011 or UPEK though: this is
         * a Synaptics "Prometheus" chip (per uunicorn/python-validity),
         * meaning it needs an ECDH handshake + session-cipher-wrapped
         * commands, not a flat plaintext init script. See
         * metallica_mis_daemon.c's header comment before touching this.
         * install_script_name is a placeholder; nothing to install yet.
         * Aug 28: hack_touchid_client.c now has its own [P] Pair Sensor
         * menu item (do_pair_metallica_mis()) that calls straight into
         * metallica_mis_open_device()/metallica_mis_send_init()/
         * metallica_mis_do_pairing() via metallica_mis_daemon.h -- a
         * tester no longer needs to separately build/run the standalone
         * metallica_mis_daemon test harness to attempt --pair. This is
         * PAIRING ONLY: capture_quality_template() for this sensor
         * family still doesn't exist, so backend_available stays 0
         * until that's built -- Enroll/Verify/Deploy still refuse for
         * this sensor exactly as before.
         * Oct 24: Enroll, Verify, lock screen and padlock unlock are now
         * confirmed working on the X1C6 (06cb:009a), so this row is 1.
         * The three Metallica MIS / Prometheus rows share one backend
         * (is_metallica_mis_sensor() covers all of them), but the flag is
         * per identity: each one flips to 1 only after real hardware
         * has confirmed it. */
        .family              = "metallica",
        .deps_build          = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .deps_runtime        = HT_DEP_LIBUSB | HT_DEP_OPENSSL | HT_DEP_INNOEXTRACT,
        .display_name        = "Synaptics Metallica MIS",
        .vid                  = 0x06cb,
        .pid                  = 0x009a,
        .daemon_binary_name   = "metallica_mis_agent",
        .install_script_name  = "metallica/metallica_mis_agent_install.sh",
        .backend_available    = 1,
    },
    {
        /* Confirmed Aug 26 2026: python-validity's blobs_97.py is
         * byte-for-byte identical to blobs_9a.py, and firmware_tables.py
         * maps 0097 to the exact same driver URL / firmware sha512 /
         * firmware filename (6_07f_lenovo_mis_qm.xpfwext) as 09a -- this
         * is the same Synaptics Metallica MIS silicon under a different
         * OEM-branded USB ID, not a different sensor. metallica_mis_daemon
         * already handles this identity (see its
         * METALLICA_MIS_IDENTITIES table); nothing sensor-specific to
         * build here, same backend_available gate as 09a above.
         * p0cketl1nt's ThinkPad X1C5 has this exact identity (confirmed
         * via lsusb). Nov 8 2026: confirmed working on that X1C5 (pair,
         * calibration, Enroll, Verify, Deploy, lock screen and padlock
         * unlock), so this row is now 1. */
        .family              = "metallica",
        .deps_build          = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .deps_runtime        = HT_DEP_LIBUSB | HT_DEP_OPENSSL | HT_DEP_INNOEXTRACT,
        .display_name        = "Synaptics Prometheus",
        .vid                  = 0x138a,
        .pid                  = 0x0097,
        .daemon_binary_name   = "metallica_mis_agent",
        .install_script_name  = "metallica/metallica_mis_agent_install.sh",
        .backend_available    = 1,
    },
    {
        /* Same reasoning as the 138a:0097 entry above -- blobs_9d.py is
         * also byte-for-byte identical to blobs_9a.py/blobs_97.py, and
         * firmware_tables.py maps 009d to the same driver/firmware as
         * 09a and 97. No hardware confirmed on this exact identity yet
         * (unlike 09a and 97, which both have real ThinkPads behind
         * them); included for completeness since it's the same chip. */
        .family              = "metallica",
        .deps_build          = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .deps_runtime        = HT_DEP_LIBUSB | HT_DEP_OPENSSL | HT_DEP_INNOEXTRACT,
        .display_name        = "Synaptics Metallica MIS",
        .vid                  = 0x138a,
        .pid                  = 0x009d,
        .daemon_binary_name   = "metallica_mis_agent",
        .install_script_name  = "metallica/metallica_mis_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* Synaptics VFS7552, 138a:0092 (GitHub issue #5, reporter has an
         * HP EliteBook x360 1030 G2). Same Prometheus family as the
         * Metallica MIS rows above (TLS pairing, match-in-sensor), but with
         * its own firmware (HP SoftPaq SP135737, a 7-Zip archive, so it
         * needs 7-Zip, not innoextract), its own flash layout and its own
         * blobs, per python-validity's device/0092 branch. Its own family
         * so only this sensor's users ever install 7-Zip. Nov 2026: only
         * the read-only probe exists (hack-touchid --probe-7552 and
         * --fetch-fw-7552, see vfs7552/). --pair-7552 (experimental) reuses
         * the Metallica TLS code, hence OpenSSL. backend_available
         * stays 0 until real hardware has confirmed enroll and verify. */
        .family              = "vfs7552",
        .deps_build          = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .deps_runtime        = HT_DEP_LIBUSB | HT_DEP_OPENSSL | HT_DEP_SEVENZIP,
        .display_name        = "Synaptics VFS7552",
        .vid                  = 0x138a,
        .pid                  = 0x0092,
        .daemon_binary_name   = "vfs7552_daemon",
        .install_script_name  = "vfs7552/vfs7552_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* Synaptics VFS7552, 138a:00ab (GitHub issue #13, HP EliteBook 1030
         * x360 G3). Same bcdDevice (0x0164) as 0092. Only the read-only
         * probe (--probe-7552) covers it so far. */
        .family              = "vfs7552",
        .deps_build          = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .deps_runtime        = HT_DEP_LIBUSB | HT_DEP_OPENSSL | HT_DEP_SEVENZIP,
        .display_name        = "Synaptics VFS7552",
        .vid                  = 0x138a,
        .pid                  = 0x00ab,
        .daemon_binary_name   = "vfs7552_daemon",
        .install_script_name  = "vfs7552/vfs7552_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* EGIS ETU905A80-E, 1c7a:05a1 (GitHub issue #15, reporter has a
         * Samsung Galaxy Book3 Ultra). Match-on-chip: the sensor enrolls and
         * matches by itself, like the Metallica MIS rows. libfprint's egismoc
         * driver already lists this ID. Nov 2026: only the read-only probe
         * exists (hack-touchid --probe-egis, see egis/); backend_available
         * stays 0 until real hardware has confirmed enroll and verify. Newer
         * EGIS firmware may enforce SDCP, which the probe cannot rule out on
         * its own. No OpenSSL is linked yet, it joins deps_build if a
         * handshake is ported. */
        .family              = "egis",
        .deps_build          = HT_DEP_LIBUSB,
        .deps_runtime        = HT_DEP_LIBUSB,
        .display_name        = "EGIS ETU905A80-E",
        .vid                  = 0x1c7a,
        .pid                  = 0x05a1,
        .daemon_binary_name   = "egis_daemon",
        .install_script_name  = "egis/egis_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* ELAN fingerprint sensor, 04f3:0c6e, a 150x52 image sensor (GitHub
         * issue #11; reporter s17765152890-gif has an ASUS Vivobook Pro 14X
         * OLED M7400QC, macOS Sequoia, OpenCore). The reporter's own
         * standalone app already unlocks with it, using the elanpress
         * capture protocol and a keypoint matcher (the area is too small
         * for NBIS minutiae). Nov 2026: being ported as capture test only on
         * the elan-0c6e branch, with all ELAN code in its own elan/ folder
         * under LGPL-2.1-or-later (upstream notices kept). Only libusb is
         * needed. Enroll, Verify and Deploy come in later steps, so
         * backend_available stays 0, and install_script_name is a
         * placeholder, until real hardware has confirmed the full flow. */
        .family              = "elan",
        .deps_build          = HT_DEP_LIBUSB,
        .deps_runtime        = HT_DEP_LIBUSB,
        .display_name        = "ELAN Fingerprint Sensor",
        .vid                  = 0x04f3,
        .pid                  = 0x0c6e,
        .daemon_binary_name   = "elan_daemon",
        .install_script_name  = "elan/elan_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* ELAN WBF / ELAN:ARM-M4, 04f3:0c4c (GitHub issue #16, reporter has
         * an HP ENVY x360 15-ed0xxx). Match-on-chip: the sensor enrolls and
         * matches by itself. The Linux elanmoc2 driver (Davide Depau) already
         * drives it, and the reporter enrolled and verified with it on
         * Ubuntu. Not the same sensor as the ELAN 04f3:0c6e image sensor.
         * Nov 2026: only the read-only probe exists (hack-touchid
         * --probe-0c4c, see elanmoc2/); backend_available stays 0 until real
         * hardware has confirmed enroll and verify on macOS. */
        .family              = "elanmoc2",
        .deps_build          = HT_DEP_LIBUSB,
        .deps_runtime        = HT_DEP_LIBUSB,
        .display_name        = "ELAN WBF",
        .vid                  = 0x04f3,
        .pid                  = 0x0c4c,
        .daemon_binary_name   = "elanmoc2_daemon",
        .install_script_name  = "elanmoc2/elanmoc2_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* ELAN WBF / ELAN:ARM-M4, 04f3:0c00 (GitHub issue #26, reporter has
         * an HP 348 G7). Same match-on-chip family as 04f3:0c4c: libfprint
         * lists both IDs under its elanmoc2 driver, so it shares this
         * family's probe. Nov 2026: only the read-only probe exists
         * (hack-touchid --probe-0c4c, see elanmoc2/); backend_available
         * stays 0 until real hardware has confirmed enroll and verify. */
        .family              = "elanmoc2",
        .deps_build          = HT_DEP_LIBUSB,
        .deps_runtime        = HT_DEP_LIBUSB,
        .display_name        = "ELAN WBF",
        .vid                  = 0x04f3,
        .pid                  = 0x0c00,
        .daemon_binary_name   = "elanmoc2_daemon",
        .install_script_name  = "elanmoc2/elanmoc2_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* Goodix USB fingerprint reader, 27c6:5125 (GitHub issue #22,
         * reporter has a Huawei MateBook 16, Ryzen 7 5800H). Match-on-host:
         * the reader returns an 80x64 image. The Linux reference talks to it
         * over a secure session (TLS 1.2 PSK inside Goodix A0/B0 framing) and
         * needs a one-time pairing write plus material taken from the Windows
         * driver, so this is a hard sensor. Nov/Dec 2026: only the read-only,
         * listen-only probe exists (hack-touchid --probe-goodix, see
         * goodix/), it sends nothing to the sensor. backend_available stays 0
         * until the secure session has run on real hardware. */
        .family              = "goodix",
        .deps_build          = HT_DEP_LIBUSB,
        .deps_runtime        = HT_DEP_LIBUSB,
        .display_name        = "Goodix USB (27c6:5125)",
        .vid                  = 0x27c6,
        .pid                  = 0x5125,
        .daemon_binary_name   = "goodix_daemon",
        .install_script_name  = "goodix/goodix_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* Chipsailing CS9711 external USB dongle, 2541:0236 (GitHub issue
         * #24). Match-on-host: raw image over USB, no on-device matching. The
         * Linux libfprint CS9711 driver (LGPL) uses 8 byte EA..EA commands on
         * bulk 0x01/0x81 and a 68x118 image. The same driver also lists
         * 2541:9711, which gets its own row only if a tester has it. Dec 2026:
         * only the read-only probe exists (hack-touchid --probe-cs9711, see
         * cs9711/), it sends one state query. backend_available stays 0 until
         * capture, Enroll and Verify have run on real hardware. */
        .family              = "cs9711",
        .deps_build          = HT_DEP_LIBUSB,
        .deps_runtime        = HT_DEP_LIBUSB,
        .display_name        = "Chipsailing CS9711",
        .vid                  = 0x2541,
        .pid                  = 0x0236,
        .daemon_binary_name   = "cs9711_daemon",
        .install_script_name  = "cs9711/cs9711_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* Broadcom BCM5880 / Dell ControlVault2, 0a5c:5834 (GitHub issue
         * #21). Match-on-chip. Only the probe exists (--probe-bcm5880). */
        .family              = "bcm5880",
        .deps_build          = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .deps_runtime        = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .display_name        = "Broadcom BCM5880",
        .vid                  = 0x0a5c,
        .pid                  = 0x5834,
        .daemon_binary_name   = "bcm5880_daemon",
        .install_script_name  = "bcm5880/bcm5880_agent_install.sh",
        .backend_available    = 0,
    },
    {
        /* Fingerprint Cards FPC1022, 10a5:9200 (GitHub issue #31).
         * Match-on-host. Only the probe exists (--probe-fpc). */
        .family              = "fpc",
        .deps_build          = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .deps_runtime        = HT_DEP_LIBUSB | HT_DEP_OPENSSL,
        .display_name        = "FPC1022",
        .vid                  = 0x10a5,
        .pid                  = 0x9200,
        .daemon_binary_name   = "fpc_daemon",
        .install_script_name  = "fpc/fpc_agent_install.sh",
        .backend_available    = 0,
    },
};

#define HACK_TOUCHID_SENSOR_COUNT \
    (sizeof(HACK_TOUCHID_SENSORS) / sizeof(HACK_TOUCHID_SENSORS[0]))

/* ---- dependency helpers (shared by the client and ht_sensor_tool.c) ---- */

static inline const char *ht_dep_formula(unsigned bit) {
    switch (bit) {
        case HT_DEP_LIBUSB:      return "libusb";
        case HT_DEP_OPENSSL:     return "openssl@3";
        case HT_DEP_INNOEXTRACT: return "innoextract";
        case HT_DEP_SEVENZIP:    return "sevenzip";
        default:                 return NULL;
    }
}

static inline const char *ht_dep_label(unsigned bit) {
    switch (bit) {
        case HT_DEP_LIBUSB:      return "libusb (USB access)";
        case HT_DEP_OPENSSL:     return "OpenSSL 3 (sensor session crypto)";
        case HT_DEP_INNOEXTRACT: return "innoextract (firmware unpacker)";
        case HT_DEP_SEVENZIP:    return "7-Zip (HP firmware unpacker)";
        default:                 return "unknown";
    }
}

#endif /* __SUPPORTED_SENSORS_H */
