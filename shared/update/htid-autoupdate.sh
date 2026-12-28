#!/bin/bash
# HTID automatic updater.
#
#   htid-autoupdate.sh install <client dir> <user> [sensor family]
#   htid-autoupdate.sh uninstall
#   htid-autoupdate.sh run          (what the daily LaunchDaemon does)
#
# Security rule: everything this runs as root comes from GitHub into a root
# only folder. Nothing in the user's client folder is ever executed, and
# nothing is written there as root.
set -u
export PATH="/opt/local/bin:/opt/homebrew/bin:/usr/local/bin:/usr/bin:/bin:/usr/sbin:/sbin"

REPO="hackintosh-user/hack-touchid"
RAW="https://raw.githubusercontent.com/$REPO"
API="https://api.github.com/repos/$REPO"
BLACKLIST_BRANCH="active-development" # moves to main with this feature
BASE="${HTID_BASE:-/Library/Application Support/HackTouchID}"
PLIST="/Library/LaunchDaemons/com.hackintosh.htid.autoupdate.plist"
LABEL="com.hackintosh.htid.autoupdate"
LOG="${HTID_LOG:-/Library/Logs/htid-autoupdate.log}"
CONF="$BASE/autoupdate.conf"
REL="$BASE/releases"

say() { echo "$(date '+%F %T') $*" >> "$LOG"; }
conf() { sed -n "s/^$1=//p" "$CONF" | head -n 1; }
as_user() { sudo -u "$RUN_USER" "$@"; }

do_install() {
    local dir="$1" user="$2" family="${3:-}"
    mkdir -p "$BASE/bin" "$REL"
    chown -R root:wheel "$BASE/bin" "$REL"
    chmod 755 "$BASE" "$BASE/bin" "$REL" # readable (the menu bar copy), root writable only
    cp "$0" "$BASE/bin/htid-autoupdate.sh.new"
    chmod 755 "$BASE/bin/htid-autoupdate.sh.new"
    mv -f "$BASE/bin/htid-autoupdate.sh.new" "$BASE/bin/htid-autoupdate.sh"
    printf 'dir=%s\nuser=%s\nfamily=%s\n' "$dir" "$user" "$family" > "$CONF"
    chmod 644 "$CONF"
    cat > "$PLIST" <<PL
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0"><dict>
  <key>Label</key><string>$LABEL</string>
  <key>ProgramArguments</key><array>
    <string>/bin/bash</string><string>$BASE/bin/htid-autoupdate.sh</string><string>run</string>
  </array>
  <key>StartInterval</key><integer>21600</integer>
</dict></plist>
PL
    chown root:wheel "$PLIST"
    chmod 644 "$PLIST"
    # When this run is itself the updater, the job is already loaded.
    launchctl print "system/$LABEL" >/dev/null 2>&1 || launchctl bootstrap system "$PLIST"
}

do_uninstall() {
    rm -f "$PLIST" "$CONF" "$BASE/autoupdate.last" "$BASE/autoupdate.build" "$BASE/update-result"
    rm -rf "${BASE:?}/bin" "$REL"
    launchctl bootout "system/$LABEL" 2>/dev/null || true
}

# The user's switches, written by the client and the preference pane. Read as
# data only: a value counts only if the line is exactly key=0 or key=1.
setting() { # key default
    local v
    v=$(as_user cat "$USER_HOME/Library/Application Support/HackTouchID/autoupdate" 2>/dev/null \
        | grep -x "$1=[01]" | tail -n 1 | cut -d= -f2)
    echo "${v:-$2}"
}

local_field() { # KEY
    as_user cat "$CLIENT_DIR/VERSION.txt" 2>/dev/null | sed -n "s/^$1=//p" | head -n 1 | tr -cd 'A-Za-z0-9._-'
}

# "26C061" -> a number that sorts by year, letter, build.
build_num() {
    local b="$1"
    [[ "$b" =~ ^([0-9]{2})([A-Z])([0-9]{1,4})$ ]] || { echo 0; return; }
    printf '%d%02d%04d\n' "$((10#${BASH_REMATCH[1]}))" \
        "$(($(printf '%d' "'${BASH_REMATCH[2]}") - 64))" "$((10#${BASH_REMATCH[3]}))"
}

blacklist_reason() { # branch build; status 0 when listed
    awk -v b="$1" -v n="$2" '!/^#/ && $1 == b && toupper($2) == toupper(n) {
        $1 = ""; $2 = ""; sub(/^ +/, ""); print; found = 1 } END { exit !found }' "$TMP/blacklist"
}

# Commits that touched VERSION.txt, newest first. These are the version bumps.
bump_commits() {
    curl -fsSL -m 30 "$API/commits?sha=$1&path=VERSION.txt&per_page=30" \
        | sed -n 's/^    "sha": "\([0-9a-f]\{40\}\)",*$/\1/p'
}

version_at() { # sha KEY
    curl -fsSL -m 30 "$RAW/$1/VERSION.txt" | sed -n "s/^$2=//p" | head -n 1 | tr -cd 'A-Za-z0-9._-'
}

# Download one commit into a root only folder and build it there.
fetch_and_build() { # sha destination
    rm -rf "$2"; mkdir -p "$2"
    curl -fsSL -m 600 "https://github.com/$REPO/archive/$1.tar.gz" -o "$TMP/src.tgz" || return 1
    tar -xzf "$TMP/src.tgz" -C "$2" --strip-components 1 || return 1
    local family args=()
    family=$(conf family)
    [ -n "$family" ] && args=(--sensor "$family")
    (cd "$2" && chmod +x ./*.sh && sh prep_and_build.sh ${args[@]+"${args[@]}"} --yes --no-install --no-pane </dev/null) >> "$LOG" 2>&1 \
        && [ -x "$2/hack-touchid" ]
}

# Redeploy the daemon (Deploy also handles the menu bar app and PAM), then the pane.
deploy_release() { # release folder
    local out="$TMP/deploy.log"
    (cd "$1" && SUDO_USER="$RUN_USER" HTID_NO_PAUSE=1 HTID_AUTOUPDATE=1 ./hack-touchid --deploy-agent </dev/null) > "$out" 2>&1
    cat "$out" >> "$LOG"
    grep -q '(re)install complete' "$out" || return 1
    if [ -d "$USER_HOME/Library/PreferencePanes/HackTouchID.prefPane" ] && [ -d "$1/shared/pane/build/HackTouchID.prefPane" ]; then
        as_user rm -rf "$USER_HOME/Library/PreferencePanes/HackTouchID.prefPane"
        # The release folder is root only, so hand the copy to the user as a stream.
        tar -C "$1/shared/pane/build" -cf - HackTouchID.prefPane \
            | as_user tar -C "$USER_HOME/Library/PreferencePanes" -xf - || say "warning: pane not refreshed"
    fi
    return 0
}

# Replace the client folder, entirely as the user.
sync_client() { # release folder, branch
    local parent new old
    parent=$(dirname "$CLIENT_DIR")
    new="$parent/.htid-new.$$"
    old="$parent/.htid-old.$$"
    as_user mkdir "$new" || return 1
    tar -C "$1" -cf - . | as_user tar -C "$new" -xf - || return 1
    as_user sed -i.bak "s/^BRANCH=.*/BRANCH=$2/" "$new/VERSION.txt"
    as_user mv "$CLIENT_DIR" "$old" || { as_user rm -rf "$new"; return 1; }
    as_user mv "$new" "$CLIENT_DIR" || { as_user mv "$old" "$CLIENT_DIR"; return 1; }
    # Point the hack-touchid command back at the client folder.
    local link=/usr/local/bin/hack-touchid
    if [ -L "$link" ] || [ ! -e "$link" ]; then
        ln -sfn "$CLIENT_DIR/hack-touchid" "$link" || say "warning: could not link $link"
    fi
    # The old folder can hold root owned build output the user cannot delete.
    # A rename does not follow links, so move it into root only space first.
    local leftover
    for leftover in "$parent"/.htid-old.*; do
        [ -d "$leftover" ] && [ ! -L "$leftover" ] || continue
        rm -rf "$REL/trash"
        mv "$leftover" "$REL/trash" && rm -rf "$REL/trash" || say "note: could not remove $leftover"
    done
}

# A dialog in the user's session. Prints the button that was chosen.
dialog() { # text, button1, button2
    launchctl asuser "$USER_UID" sudo -u "$RUN_USER" osascript \
        -e "button returned of (display dialog \"$1\" with title \"HackTouchID\" buttons {\"$2\", \"$3\"} default button 2 giving up after 3600)" 2>/dev/null
}

# The menu bar app watches this file and shows the result without interrupting.
tell() { # success|failure, build, branch
    printf 'id=%s-%s\nkind=%s\nbuild=%s\nbranch=%s\n' "$(date +%s)" "$$" "$1" "$2" "$3" > "$BASE/update-result.new"
    chmod 644 "$BASE/update-result.new"
    mv -f "$BASE/update-result.new" "$BASE/update-result"
}

busy() {
    local power
    power=$(pmset -g batt)
    case "$power" in *InternalBattery*) case "$power" in *"AC Power"*) ;; *) return 0 ;; esac ;; esac
    ioreg -n Root -d1 | grep -q '"CGSSessionScreenIsLocked"=Yes' && return 0
    pgrep -x hack-touchid >/dev/null && return 0
    return 1
}

do_run() {
    [ -f "$CONF" ] || return 0
    CLIENT_DIR=$(conf dir)
    RUN_USER=$(conf user)
    USER_UID=$(id -u "$RUN_USER") || return 1
    USER_HOME=$(dscl . -read "/Users/$RUN_USER" NFSHomeDirectory | awk '{print $2}')

    [ "$(setting enabled 1)" = 1 ] || return 0
    [ "$(stat -f%Su /dev/console)" = "$RUN_USER" ] || return 0
    busy && return 0

    local branch have recorded
    branch=$(local_field BRANCH)
    have=$(local_field BUILD)
    [ -n "$branch" ] && [ -n "$have" ] || return 0
    if [ "$branch" != main ] && [ "$(setting dev 0)" != 1 ]; then return 0; fi
    recorded=$(cat "$BASE/autoupdate.build" 2>/dev/null)
    [ "$(build_num "$recorded")" -gt "$(build_num "$have")" ] && have="$recorded"

    TMP=$(mktemp -d /private/var/tmp/htid-update.XXXXXX) || return 1
    trap 'rm -rf "$TMP"' EXIT
    # No blacklist, no install.
    curl -fsSL -m 30 "$RAW/$BLACKLIST_BRANCH/update-blacklist.txt" -o "$TMP/blacklist" || return 0

    local sha want reason
    sha=$(bump_commits "$branch" | head -n 1)
    [ -n "$sha" ] || return 0
    want=$(version_at "$sha" BUILD)

    # The installed build turned out to be bad: offer the previous one, once.
    if reason=$(blacklist_reason "$branch" "$have") && [ -x "$REL/previous/hack-touchid" ] \
        && [ "$(cat "$BASE/autoupdate.last" 2>/dev/null)" != "warned $have" ]; then
        echo "warned $have" > "$BASE/autoupdate.last"
        if [ "$(dialog "Build $have has a known problem: $(echo "$reason" | tr -cd 'A-Za-z0-9 .,_-')" "Keep It" "Go Back")" = "Go Back" ]; then
            if deploy_release "$REL/previous" && sync_client "$REL/previous" "$branch"; then
                sed -n 's/^BUILD=//p' "$REL/previous/VERSION.txt" > "$BASE/autoupdate.build"
                rm -rf "$REL/current"; mv "$REL/previous" "$REL/current"
                say "went back from blacklisted build $have"
            else
                tell failure "$have" "$branch"
            fi
            return 0
        fi
    fi

    [ "$(build_num "$want")" -gt "$(build_num "$have")" ] || return 0
    blacklist_reason "$branch" "$want" >/dev/null && { say "build $want is blacklisted, skipped"; return 0; }
    # A build that already failed here is not tried again.
    [ "$(cat "$BASE/autoupdate.last" 2>/dev/null)" = "failed $want" ] && return 0

    : > "$LOG"; chmod 644 "$LOG"
    say "updating $have -> $want on $branch ($sha)"

    # Something to go back to must exist before anything is changed.
    if [ ! -x "$REL/current/hack-touchid" ] || [ "$(sed -n 's/^BUILD=//p' "$REL/current/VERSION.txt")" != "$have" ]; then
        local c old=""
        for c in $(bump_commits "$branch"); do
            [ "$(version_at "$c" BUILD)" = "$have" ] && { old="$c"; break; }
        done
        if [ -z "$old" ] || ! fetch_and_build "$old" "$REL/current"; then
            say "cannot prepare a rollback copy of build $have, not updating"
            rm -rf "$REL/current"
            return 1
        fi
    fi

    if ! fetch_and_build "$sha" "$REL/next"; then
        say "build failed, nothing was changed"
        echo "failed $want" > "$BASE/autoupdate.last"
        rm -rf "$REL/next"
        tell failure "$want" "$branch"
        return 1
    fi

    busy && { say "Mac became busy, trying later"; rm -rf "$REL/next"; return 0; }

    if ! deploy_release "$REL/next"; then
        say "deploy failed, rolling back to $have"
        echo "failed $want" > "$BASE/autoupdate.last"
        rm -rf "$REL/next"
        if deploy_release "$REL/current"; then
            tell failure "$want" "$branch"
        else
            tell broken "$want" "$branch"
        fi
        return 1
    fi

    rm -rf "$REL/previous"
    mv "$REL/current" "$REL/previous"
    mv "$REL/next" "$REL/current"
    # Keep the updater itself current.
    [ -f "$REL/current/shared/update/htid-autoupdate.sh" ] &&
        bash "$REL/current/shared/update/htid-autoupdate.sh" install "$CLIENT_DIR" "$RUN_USER" "$(conf family)"
    echo "$want" > "$BASE/autoupdate.build"
    sync_client "$REL/current" "$branch" || say "warning: client folder not replaced"
    say "updated to $want"
    tell success "$want" "$branch"
}

case "${1:-}" in
    install)   [ $# -ge 3 ] || exit 2; do_install "$2" "$3" "${4:-}" ;;
    uninstall) do_uninstall ;;
    run)       do_run ;;
    *)         echo "usage: $0 install <dir> <user> [family] | uninstall | run" >&2; exit 2 ;;
esac
