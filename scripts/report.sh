#!/bin/bash
# report.sh -- backs `./hack-touchid --report`. Detects the sensor, runs its
# read-only probe, and zips the log for attaching to a GitHub issue.
# Nothing is uploaded. Nothing is enrolled, paired or erased.

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
ISSUES="https://github.com/hackintosh-user/hack-touchid/issues"
STAMP="$(date +%Y%m%d-%H%M%S)"
NAME="htid-report-$STAMP"
OUT="$HOME/Desktop"
[ -d "$OUT" ] || OUT="$HOME"
TMP="$(mktemp -d)" || exit 1
trap 'rm -rf "$TMP"' EXIT
mkdir "$TMP/$NAME"
LOG="$TMP/$NAME/report.log"

probe_flag() {
    case "$1" in
        138a:0092|138a:00ab) echo --probe-7552 ;;
        1c7a:05a1)           echo --probe-egis ;;
        04f3:0c4c|04f3:0c00) echo --probe-0c4c ;;
        27c6:5125)           echo --probe-goodix ;;
        2541:0236)           echo --probe-cs9711 ;;
        0a5c:5834)           echo --probe-bcm5880 ;;
        10a5:9200)           echo --probe-fpc ;;
    esac
}

# USB vendor:product pairs, in hex, from the IORegistry.
usb_ids() {
    ioreg -p IOUSB -l -w0 | awk '
        /\+-o /        { v = ""; p = "" }
        /"idVendor" =/  { v = $NF }
        /"idProduct" =/ { p = $NF }
        v != "" && p != "" { printf "%04x:%04x\n", v, p; v = ""; p = "" }'
}

SENSOR=""
FLAG=""
for id in $(usb_ids); do
    f="$(probe_flag "$id")"
    if [ -n "$f" ]; then SENSOR="$id"; FLAG="$f"; break; fi
done

{
    echo "HTID report $STAMP"
    echo "macOS: $(sw_vers -productVersion) ($(sw_vers -buildVersion)), $(uname -m)"
    echo "Mac model (SMBIOS): $(sysctl -n hw.model)"
    echo "CPU: $(sysctl -n machdep.cpu.brand_string)"
    echo "HTID: $(tr '\n' ' ' < "$ROOT/VERSION.txt" 2>/dev/null)"
    echo "Commit: $(git -C "$ROOT" log -1 --format='%h %cs' 2>/dev/null || echo unknown)"
    echo "Sensor: ${SENSOR:-no sensor with a probe found}"
    echo "USB devices:"
    usb_ids | sed 's/^/  /'
    bash "$ROOT/scripts/stats.sh"
} | tee "$LOG"

if [ -n "$FLAG" ]; then
    echo
    echo "Running the read-only probe ($FLAG). Your password may be asked."
    "$ROOT/hack-touchid" "$FLAG" --debug 2>&1 | tee -a "$LOG"
    echo "probe exit code: ${PIPESTATUS[0]}" | tee -a "$LOG"
fi

# Keep the user name and serial numbers out of the log.
USER_NAME="$(id -un)"
LC_ALL=C sed -e "s|$HOME|~|g" -e "s|$USER_NAME|user|g" \
    -e 's/\([Ss]erial[^:=]*[:=]\).*/\1 [removed]/' "$LOG" > "$LOG.clean" && mv "$LOG.clean" "$LOG"

# Calibration files hold no fingerprint. No other data files are ever added.
if [ "$FLAG" = "--probe-7552" ]; then
    for f in htid-7552-calib-data.bin htid-7552-calib-blank.bin; do
        [ -f "$f" ] && cp "$f" "$TMP/$NAME/"
    done
fi

ZIP="$OUT/$NAME.zip"
(cd "$TMP" && zip -qr "$ZIP" "$NAME") || { echo "Could not create the zip."; exit 1; }

echo
echo "Saved: $ZIP"
echo "Please look inside, then drag it into a comment on your issue: $ISSUES"
open -R "$ZIP" 2>/dev/null
open "$ISSUES" 2>/dev/null
exit 0
