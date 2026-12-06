#!/bin/bash
# Fault-injection tests: dead/stopped monitors, stale and reused PIDs, unclaimed rows, lock
# contention and racing requests. Uses an isolated state directory and only test-owned processes.
# Requires bin/main and build/tests/sqlite3 (built by tests/run.sh).
set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
Q="$ROOT/bin/main"
SQL="$ROOT/build/tests/sqlite3"
T=$(mktemp -d "${TMPDIR:-/tmp}/processq-faults-XXXXXX")
T=$(cd "$T" && pwd -P)
export XDG_STATE_HOME="$T/state"
DB="$XDG_STATE_HOME/processq/state.db"
cd "$T" || exit 1

FAILS=0
EXTRA_PIDS=""
pass () { printf 'ok   %s\n' "$1"; }
fail () { printf 'FAIL %s\n' "$1"; FAILS=$((FAILS + 1)); }
check () { if eval "$2"; then pass "$1"; else fail "$1"; fi; }
field () { "$Q" list --id "$1" 2>/dev/null | sed -n "s/^$2: *//p"; }
alive () { [ -n "$1" ] && [ "$1" != "-" ] && kill -0 "$1" 2>/dev/null; }
wait_for () {
    local end=$((SECONDS + $1))
    while [ $SECONDS -lt $end ]; do eval "$2" && return 0; sleep 0.1; done
    eval "$2"
}
submit_id () { "$Q" submit "$@" 2>&1 | sed -n 's/^ID: *//p'; }
sql () { "$SQL" "$DB" "$1"; }

cleanup () {
    for pid in $EXTRA_PIDS; do kill -CONT "$pid" 2>/dev/null; done
    for id in $("$Q" list 2>/dev/null | awk 'NR>1 && $2 != "lost" {print $1}'); do "$Q" stop -y "$id" >/dev/null 2>&1; done
    for pid in $EXTRA_PIDS; do kill -9 -- "-$pid" 2>/dev/null; kill -9 "$pid" 2>/dev/null; done
    rm -rf "$T"
}
trap cleanup EXIT

# --- monitor killed while its child survives -----------------------------------------------
id=$(submit_id "sleep 1000")
mon=$(field "$id" "Monitor PID"); child=$(field "$id" "Child PID")
EXTRA_PIDS="$EXTRA_PIDS $child"
kill -9 "$mon"
wait_for 2 "! alive $mon"
check "dead monitor shows as lost" '"$Q" list 2>/dev/null | grep -q "^$id .*lost"'
check "list warns about lost tasks" '"$Q" list 2>&1 >/dev/null | grep -q "lost their monitor"'
out=$("$Q" stop -y "$id" 2>&1); rc=$?
check "stop on a lost task refuses, never claims success" '[ $rc -eq 1 ] && echo "$out" | grep -q "is lost"'
check "no fallback signal: orphaned child survives" 'alive "$child"'
check "restart refuses a lost task" '! "$Q" restart -y "$id" >/dev/null 2>&1 && alive "$child"'
check "details flag the surviving child" 'field "$id" "Child PID" | grep -q "appears to still be running"'
check "delete of a lost record still does not signal" '"$Q" delete -y "$id" >/dev/null 2>&1 && alive "$child"'
kill -9 "$child"

# --- monitor dies while a stop is in progress ----------------------------------------------
id=$(submit_id "trap '' TERM; while true; do sleep 0.2; done")
mon=$(field "$id" "Monitor PID"); child=$(field "$id" "Child PID")
EXTRA_PIDS="$EXTRA_PIDS $child"
("$Q" stop -y "$id" >stop.out 2>&1; echo $? >stop.rc) &
p1=$!
sleep 1
kill -9 "$mon"
wait "$p1"
check "stop interrupted by monitor death reports lost" '[ "$(cat stop.rc)" = 1 ] && grep -q "is lost" stop.out'
check "its child was not signaled by the CLI" 'alive "$child"'
kill -9 -- "-$child" 2>/dev/null

# --- stale PIDs pointing at unrelated live processes with an identical command ------------
sleep 1000 &
decoy=$!
disown "$decoy"
EXTRA_PIDS="$EXTRA_PIDS $decoy"
sql "INSERT INTO processes (command, workdir, stdout_path, stderr_path, status, monitor_pid,
       monitor_identity, child_pid, child_identity)
     VALUES ('sleep 1000', '/tmp', '/tmp/o', '/tmp/e', 'running', $decoy,
       'other-boot:00000000-0000:12345', $decoy, 'other-boot:00000000-0000:12345');"
id=$(sql "SELECT max(id) FROM processes;")
check "reused PID with a different identity is detected as lost" '"$Q" list 2>/dev/null | grep -q "^$id .*lost"'
"$Q" stop -y "$id" >/dev/null 2>&1
"$Q" restart -y "$id" >/dev/null 2>&1
"$Q" delete -y "$id" >/dev/null 2>&1
check "unrelated process with the same PID and command survives stop/restart/delete" 'alive "$decoy"'
check "lost record deleted" '! "$Q" list --id "$id" >/dev/null 2>&1'

# --- starting rows without a monitor ------------------------------------------------------
sql "INSERT INTO processes (command, workdir, stdout_path, stderr_path, updated_at)
     VALUES ('old', '/tmp', '/tmp/o', '/tmp/e', unixepoch() - 120);"
old=$(sql "SELECT max(id) FROM processes;")
sql "INSERT INTO processes (command, workdir, stdout_path, stderr_path) VALUES ('new', '/tmp', '/tmp/o', '/tmp/e');"
new=$(sql "SELECT max(id) FROM processes;")
check "unclaimed starting row is lost after the grace period" '[ "$(field "$old" Status)" = lost ]'
check "fresh starting row is not treated as lost" '[ "$(field "$new" Status)" = starting ]'
sql "DELETE FROM processes WHERE id IN ($old, $new);"

# --- acknowledgement timeout and pending request recovery -----------------------------------
id=$(submit_id "sleep 1000")
mon=$(field "$id" "Monitor PID"); child=$(field "$id" "Child PID")
EXTRA_PIDS="$EXTRA_PIDS $mon"
kill -STOP "$mon"
start=$SECONDS
out=$("$Q" stop -y "$id" 2>&1); rc=$?
check "unresponsive monitor: stop times out with unknown outcome" '[ $rc -eq 2 ] && echo "$out" | grep -q "outcome is unknown" && [ $((SECONDS - start)) -ge 14 ]'
check "timeout did not signal the child" 'alive "$child"'
check "request stays pending after the timeout" 'field "$id" Request | grep -q "pending (stop)"'
kill -CONT "$mon"
check "resumed monitor completes the pending stop" 'wait_for 3 "[ \"\$(field $id Status)\" = stopped ]" && ! alive "$child" && [ "$(field "$id" "Last request")" = ok ]'

# --- write-lock contention ----------------------------------------------------------------
id=$(submit_id "sleep 1000")
( echo "BEGIN IMMEDIATE;"; sleep 2; echo "COMMIT;" ) | "$SQL" "$DB" &
lock=$!
sleep 0.5
start=$SECONDS
"$Q" stop -y "$id" >/dev/null 2>&1; rc=$?
wait "$lock"
check "stop waits out a held write lock and succeeds" '[ $rc -eq 0 ] && [ "$(field "$id" Status)" = stopped ] && [ $((SECONDS - start)) -ge 1 ]'

# --- racing stop and restart on an auto-restart task --------------------------------------
id=$(submit_id --restart "sleep 1001")
"$Q" stop -y "$id" >race-stop.out 2>&1 &
p1=$!
"$Q" restart -y "$id" >race-restart.out 2>&1 &
p2=$!
wait "$p1" "$p2"
sleep 0.5
status=$(field "$id" Status)
running=$(pgrep -fx "sleep 1001" | wc -l | tr -d ' ')
check "racing requests leave a consistent state" '{ [ "$status" = stopped ] && [ "$running" = 0 ]; } || { [ "$status" = running ] && [ "$running" = 1 ]; }'
"$Q" stop -y "$id" >/dev/null 2>&1
check "no task processes left after the race" 'wait_for 3 "[ \$(pgrep -fx \"sleep 1001\" | wc -l) -eq 0 ]"'

if [ $FAILS -eq 0 ]; then echo "all fault tests passed"; else echo "$FAILS fault test(s) failed"; exit 1; fi
