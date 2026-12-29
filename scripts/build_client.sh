#!/bin/bash
# Build script for hack_touchid_client (interactive menu frontend).
# Lives in scripts/, writes ./hack-touchid to the repo root, works from any
# directory. Sources are found through the HT_INC include paths (ht_env.sh).
#
# Aug 28: now also links metallica_mis_daemon.c + its TLS/flash/
# firmware-upload dependencies, so the client's own [P] Pair Sensor
# menu item (do_pair_metallica_mis() in hack_touchid_client.c) can
# call metallica_mis_open_device()/metallica_mis_send_init()/
# metallica_mis_do_pairing() directly -- see metallica_mis_daemon.h.
# -DHACK_TOUCHID_CLIENT_BUILD compiles out metallica_mis_daemon.c's
# own main() (the standalone test-harness entry point) so it doesn't
# collide with this binary's main(). Needs OpenSSL (ECDH/HMAC/SHA/
# ECDSA for metallica_mis_tls.c/metallica_mis_init_flash.c), same
# keg-only Homebrew path as build_metallica_mis.sh.
# Aug 29: also links upek_daemon.c so the client's own [U] Test
# Capture (UPEK, experimental) menu item can call
# upek_capture_fingerprint_image() directly -- see upek_daemon.h.
# upek_daemon.c's own smoke-test main() is gated behind
# UPEK_STANDALONE_TEST (undefined here), so no macro is needed to
# avoid a duplicate main() the way Metallica MIS needed
# -DHACK_TOUCHID_CLIENT_BUILD.
#
# Oct 4: sensor-driven. Pass --sensor <family|VID:PID|all>[,...] (or set
# HT_FAMILIES) to build only what that sensor needs. Without the
# metallica family the client is compiled with -DHT_NO_METALLICA: the
# Metallica MIS sources, OpenSSL and innoextract are all left out, and
# ht_sensor_stubs.c provides do-nothing replacements that tell the user
# how to rebuild with Metallica support. Default is "all", so a bare
# ./build_client.sh behaves exactly as before.

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"   # scripts/
cd "$SCRIPT_DIR/.."                           # repo root: binaries land here
. "$SCRIPT_DIR/ht_env.sh"

SENSORS="${HT_FAMILIES:-all}"
while [ $# -gt 0 ]; do
    case "$1" in
        --sensor) SENSORS="$2"; shift 2 ;;
        *) echo "usage: $0 [--sensor <family|VID:PID|all>[,...]]" >&2; exit 2 ;;
    esac
done

ht_ensure_tool
FAMILIES="$("$HT_TOOL" resolve "$SENSORS" | paste -sd, -)" || exit 1
echo "Client build for sensor family: $FAMILIES"

# Every family needs libusb; only metallica adds OpenSSL (vfs7552 needs 7-Zip
# only at run time, for its firmware).
MISSING="$("$HT_TOOL" deps build "$FAMILIES" | ht_filter_missing | paste -sd' ' -)"
if [ -n "$MISSING" ]; then
    echo "error: missing build dependencies for this sensor: $MISSING" >&2
    echo "       install with: $(ht_install_hint $MISSING)" >&2
    echo "       or run ./prep_and_build.sh --sensor $FAMILIES to be offered the install." >&2
    exit 1
fi

COMMON_SRC="hack_touchid_client.c shared/sen/hack-touchid-matcher.c upek/upek_daemon.c shared/expo/expo.c"
CFLAGS="$HT_INC -I$HT_LIBUSB_INC"
LDFLAGS="-L$HT_LIBUSB_LIB -lusb-1.0 -framework CoreFoundation -framework IOKit -lpthread -lm"

case ",$FAMILIES," in
    *,metallica,*)
        SENSOR_SRC="metallica/metallica_mis_firmware.c metallica/metallica_mis_daemon.c metallica/metallica_mis_tls.c \
            metallica/metallica_mis_init_flash.c metallica/metallica_mis_flash.c metallica/metallica_mis_blobs_9a.c \
            metallica/metallica_mis_upload_fwext.c metallica/mmis_rom_info.c metallica/mmis_timeslot.c metallica/mmis_calibrate.c \
            metallica/mmis_factory_bits.c metallica/metallica_mis_debug.c metallica/metallica_mis_db.c metallica/metallica_mis_enroll.c"
        CFLAGS="-DHACK_TOUCHID_CLIENT_BUILD $CFLAGS -I$HT_OPENSSL_PREFIX/include"
        LDFLAGS="$LDFLAGS -L$HT_OPENSSL_PREFIX/lib -lssl -lcrypto"
        ;;
    *)
        SENSOR_SRC="metallica/ht_sensor_stubs.c"
        CFLAGS="-DHT_NO_METALLICA $CFLAGS"
        ;;
esac

# VFS7552 (138a:0092): libusb-only probe and the HP firmware fetch. Only
# compiled in when that family is part of the build; every other build
# leaves these out and the client's flags print a "rebuild with" hint.
case ",$FAMILIES," in
    *,vfs7552,*)
        SENSOR_SRC="$SENSOR_SRC vfs7552/vfs7552_probe.c vfs7552/vfs7552_firmware.c \
            vfs7552/vfs7552_pair.c vfs7552/vfs7552_pairing_data.c \
            vfs7552/vfs7552_calibrate.c"
        CFLAGS="-DHT_WITH_VFS7552 $CFLAGS"
        # Pairing reuses the Metallica TLS and flash code. A metallica build
        # already has it, so add it only when that family is left out.
        case ",$FAMILIES," in
            *,metallica,*) ;;
            *)
                SENSOR_SRC="$SENSOR_SRC metallica/metallica_mis_tls.c metallica/mmis_rom_info.c metallica/mmis_factory_bits.c metallica/metallica_mis_init_flash.c \
                    metallica/metallica_mis_flash.c metallica/metallica_mis_blobs_9a.c metallica/metallica_mis_debug.c \
                    metallica/mmis_timeslot.c metallica/mmis_calibrate.c"
                CFLAGS="$CFLAGS -I$HT_OPENSSL_PREFIX/include"
                LDFLAGS="$LDFLAGS -L$HT_OPENSSL_PREFIX/lib -lssl -lcrypto"
                ;;
        esac
        ;;
esac

# EGIS ETU905A80-E (1c7a:05a1): libusb-only read-only probe. Only compiled in
# when that family is part of the build, like VFS7552 above.
case ",$FAMILIES," in
    *,egis,*)
        SENSOR_SRC="$SENSOR_SRC egis/egis_probe.c"
        CFLAGS="-DHT_WITH_EGIS $CFLAGS"
        ;;
esac

# ELAN WBF (04f3:0c4c): libusb-only read-only probe. Only compiled in when
# that family is part of the build, like VFS7552 above.
case ",$FAMILIES," in
    *,elanmoc2,*)
        SENSOR_SRC="$SENSOR_SRC elanmoc2/elanmoc2_probe.c elanmoc2/elanmoc2_test.c"
        CFLAGS="-DHT_WITH_ELANMOC2 $CFLAGS"
        ;;
esac

# Goodix USB (27c6:5125): libusb-only read-only, listen-only probe. Only
# compiled in when that family is part of the build, like VFS7552 above.
case ",$FAMILIES," in
    *,goodix,*)
        SENSOR_SRC="$SENSOR_SRC goodix/goodix_probe.c"
        CFLAGS="-DHT_WITH_GOODIX $CFLAGS"
        ;;
esac

# Chipsailing CS9711 (2541:0236): libusb-only read-only probe. Only compiled
# in when that family is part of the build, like VFS7552 above.
case ",$FAMILIES," in
    *,cs9711,*)
        SENSOR_SRC="$SENSOR_SRC cs9711/cs9711_probe.c cs9711/cs9711_capture.c"
        CFLAGS="-DHT_WITH_CS9711 $CFLAGS"
        ;;
esac

# Broadcom BCM5880 (0a5c:5834): probe and encrypted session (OpenSSL).
case ",$FAMILIES," in
    *,bcm5880,*)
        SENSOR_SRC="$SENSOR_SRC bcm5880/bcm5880_probe.c bcm5880/bcm5880_session.c"
        CFLAGS="-DHT_WITH_BCM5880 $CFLAGS -I$HT_OPENSSL_PREFIX/include"
        LDFLAGS="$LDFLAGS -L$HT_OPENSSL_PREFIX/lib -lssl -lcrypto"
        ;;
esac

# FPC1022 (10a5:9200): probe and TLS session (OpenSSL).
case ",$FAMILIES," in
    *,fpc,*)
        SENSOR_SRC="$SENSOR_SRC fpc/fpc_probe.c fpc/fpc_session.c"
        CFLAGS="-DHT_WITH_FPC $CFLAGS -I$HT_OPENSSL_PREFIX/include"
        LDFLAGS="$LDFLAGS -L$HT_OPENSSL_PREFIX/lib -lssl -lcrypto"
        ;;
esac

# shellcheck disable=SC2086
clang $CFLAGS \
    $COMMON_SRC $SENSOR_SRC \
    NBIS/mindtct/*.c NBIS/bozorth3/*.c \
    -o hack-touchid \
    $LDFLAGS \
    -Wno-implicit-function-declaration

echo "Build complete: ./hack-touchid  (sensor family: $FAMILIES)"
