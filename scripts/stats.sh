#!/bin/bash
# stats.sh -- backs `./hack-touchid --stats`: unlock counts for the last 7 days.
FILE="${1:-/usr/local/libexec/hack-touchid/stats.log}"

if [ ! -r "$FILE" ]; then
    echo "No unlock statistics yet. Deploy this build, then use your fingerprint."
    exit 0
fi

awk -v since="$(( $(date +%s) - 7 * 86400 ))" '
    $1 < since      { next }
    $2 == "match"   { m++ }
    $2 == "miss"    { x++ }
    $2 == "open"    { n++; t += $3 }
    END {
        printf "Last 7 days: %d matched, %d missed", m, x
        if (m + x) printf " (%d%% missed)", int(100 * x / (m + x) + 0.5)
        printf "\n"
        if (n) printf "Average sensor open: %.1f s (%d opens)\n", t / n / 1000, n
    }' "$FILE"
