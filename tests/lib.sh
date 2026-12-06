# Shared helpers for the shell test suites (sourced, not executed).
# Every suite runs against its own temporary state directory and only touches processes it
# started; it never uses the user's real state or tasks. Requires bin/main (./compile.sh).
set -u

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
Q="$ROOT/bin/main"
SQL="$ROOT/build/tests/sqlite3" # test-only SQLite shell built by tests/run.sh
FAILS=0
EXTRA_PIDS="" # test-owned processes (or groups) to kill on exit

# setup_tests <name>: create and enter an isolated state directory.
setup_tests () {
    T=$(mktemp -d "${TMPDIR:-/tmp}/processq-$1-XXXXXX")
    T=$(cd "$T" && pwd -P)
    SUITE=$1
    export XDG_STATE_HOME="$T/state"
    DB="$XDG_STATE_HOME/processq/state.db"
    cd "$T" || exit 1
    trap cleanup EXIT
}

cleanup () {
    for pid in $EXTRA_PIDS; do kill -CONT "$pid" 2>/dev/null; done
    for id in $("$Q" list 2>/dev/null | awk 'NR>1 && $2 != "lost" {print $1}'); do "$Q" stop -y "$id" >/dev/null 2>&1; done
    for pid in $EXTRA_PIDS; do kill -9 -- "-$pid" 2>/dev/null; kill -9 "$pid" 2>/dev/null; done
    rm -rf "$T"
}

pass () { printf 'ok   %s\n' "$1"; }
fail () { printf 'FAIL %s\n' "$1"; FAILS=$((FAILS + 1)); }
check () { if eval "$2"; then pass "$1"; else fail "$1"; fi; } # check <name> <condition>

field () { "$Q" list --id "$1" 2>/dev/null | sed -n "s/^$2: *//p"; } # field <id> <label>
alive () { [ -n "$1" ] && [ "$1" != "-" ] && kill -0 "$1" 2>/dev/null; }
wait_for () { # wait_for <seconds> <condition>
    local end=$((SECONDS + $1))
    while [ $SECONDS -lt $end ]; do eval "$2" && return 0; sleep 0.1; done
    eval "$2"
}
submit_id () { "$Q" submit "$@" 2>&1 | sed -n 's/^ID: *//p'; }
sql () { "$SQL" "$DB" "$1"; }

finish_tests () {
    if [ $FAILS -eq 0 ]; then echo "all $SUITE tests passed"; else echo "$FAILS $SUITE test(s) failed"; exit 1; fi
}
