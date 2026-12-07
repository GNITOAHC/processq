#!/bin/bash
# End-to-end lifecycle tests against an isolated state directory.
source "$(dirname "$0")/lib.sh"
setup_tests lifecycle

# --- submit and stable IDs -------------------------------------------------------------
id1=$(submit_id -o logs "echo hello; sleep 1000")
check "submit returns ID 1" '[ "$id1" = 1 ]'
check "status running after submit" '[ "$(field 1 Status)" = running ]'
mon1=$(field 1 "Monitor PID"); child1=$(field 1 "Child PID")
check "monitor and child alive" 'alive "$mon1" && alive "$child1"'
check "child is a process-group leader" '[ "$(ps -o pgid= -p "$child1" | tr -d " ")" = "$child1" ]'
check "stdout logged" 'wait_for 3 "grep -q hello logs/queue-1-*.out"'

id2=$(submit_id "sleep 1000")
check "second task gets ID 2" '[ "$id2" = 2 ]'

# --- restart an active task in place -----------------------------------------------------
"$Q" restart -y 1 >/dev/null
child1b=$(field 1 "Child PID")
check "restart keeps the same monitor" '[ "$(field 1 "Monitor PID")" = "$mon1" ]'
check "restart replaced the child" '[ "$child1b" != "$child1" ] && ! alive "$child1" && alive "$child1b"'
check "restart counted" '[ "$(field 1 Restarts)" = 1 ]'

# --- stop ------------------------------------------------------------------------------
"$Q" stop -y 2 >/dev/null
check "stop reports stopped" '[ "$(field 2 Status)" = stopped ]'
check "IDs stable after another task stops" '[ "$(field 1 Status)" = running ] && [ "$(field 1 "Child PID")" = "$child1b" ]'
out=$("$Q" stop -y 2)
check "repeated stop is idempotent" 'echo "$out" | grep -q "already stopped"'
check "default list hides stopped tasks" '! "$Q" list | awk "NR>1" | grep -q "^2 "'
check "list --all shows stopped tasks" '"$Q" list --all | grep -q "^2 .*stopped"'

# --- auto restart, interruptible delay, stop cancels it ----------------------------------
id3=$(submit_id --restart "exit 7")
check "auto-restart task enters restart delay" 'wait_for 3 "[ \"\$(field 3 Status)\" = restarting ]"'
mon3=$(field 3 "Monitor PID")
start=$SECONDS
"$Q" stop -y 3 >/dev/null
check "stop during restart delay is prompt" '[ $((SECONDS - start)) -lt 3 ]'
check "stop cancelled the automatic restart" '[ "$(field 3 Status)" = stopped ] && wait_for 2 "! alive $mon3"'

# --- manual restart of an auto-restart task never duplicates monitors ------------------
id4=$(submit_id --restart "sleep 1000")
mon4=$(field 4 "Monitor PID")
"$Q" restart -y 4 >/dev/null
"$Q" restart -y 4 >/dev/null
monitors=$(ps -ax -o pid=,command= | awk -v m="$Q" '$2 == m && /sleep 1000/' | grep -c "submit --restart")
check "one monitor after manual restarts" '[ "$monitors" = 1 ] && [ "$(field 4 "Monitor PID")" = "$mon4" ]'
"$Q" stop -y 4 >/dev/null

# --- relaunch a stopped task under a new generation ---------------------------------------
"$Q" restart -y 2 >/dev/null
check "relaunch keeps ID, bumps generation" '[ "$(field 2 Status)" = running ] && [ "$(field 2 Generation)" = 2 ]'
"$Q" restart -y --out newlogs --restart 2 >/dev/null 2>&1
check "overrides applied on active restart" '[ "$(field 2 "Auto restart")" = yes ] && field 2 Stdout | grep -q "/newlogs/queue-2-"'
"$Q" stop -y 2 >/dev/null

# --- exit status -----------------------------------------------------------------------
id5=$(submit_id "exit 3")
check "non-zero exit recorded as failed" 'wait_for 3 "[ \"\$(field 5 Status)\" = failed ]" && [ "$(field 5 "Last exit")" = "exit code 3" ]'
id6=$(submit_id "true")
check "zero exit recorded as exited" 'wait_for 3 "[ \"\$(field 6 Status)\" = exited ]"'

# --- startup failure is reported and leaves no child ------------------------------------
mkdir ro && chmod 500 ro
out=$("$Q" submit -o ro "sleep 1000" 2>&1); rc=$?
check "unwritable log fails submit" '[ $rc -ne 0 ] && echo "$out" | grep -q "failed to start"'
check "failed startup recorded" '[ "$(field 7 Status)" = failed ]'
chmod 700 ro

# --- termination escalation ----------------------------------------------------------------
id8=$(submit_id "trap '' TERM; while true; do sleep 0.2; done")
start=$SECONDS
"$Q" stop -y 8 >/dev/null
check "SIGTERM-ignoring task is killed after the grace period" '[ "$(field 8 Status)" = stopped ] && [ "$(field 8 "Last exit")" = "signal 9" ] && [ $((SECONDS - start)) -ge 4 ]'

# --- concurrent submissions -------------------------------------------------------------
for i in 1 2 3 4 5 6; do "$Q" submit "sleep 1000" >"c$i.txt" 2>&1 & done
wait
ids=$(sed -n 's/^ID: *//p' c*.txt | sort -n | uniq | wc -l | tr -d ' ')
check "concurrent submissions get unique IDs" '[ "$ids" = 6 ]'
for id in $(sed -n 's/^ID: *//p' c*.txt); do "$Q" stop -y "$id" >/dev/null & done
wait

# --- idle polling performs no writes ---------------------------------------------------
id_idle=$(submit_id "sleep 1000")
sleep 1
db="$XDG_STATE_HOME/processq/state.db"
snap () { ls -l "$db" "$db-wal" 2>/dev/null | awk '{print $5, $6, $7, $8}'; cksum "$db" "$db-wal" 2>/dev/null; }
before=$(snap); sleep 3; after=$(snap)
check "idle monitor polling does not write" '[ "$before" = "$after" ]'
"$Q" stop -y "$id_idle" >/dev/null

# --- logs ----------------------------------------------------------------------------------
id_log=$(submit_id -o logs "for i in 1 2 3 4 5; do echo line\$i; done; echo oops >&2")
wait_for 3 "[ \"\$(field $id_log Status)\" = exited ]"
check "logs shows the last lines" '[ "$("$Q" logs -n 2 "$id_log")" = "$(printf "line4\nline5")" ]'
check "logs -n 0 shows everything" '[ "$("$Q" logs -n 0 "$id_log" | wc -l | tr -d " ")" = 5 ]'
check "logs --err shows stderr" '"$Q" logs --err "$id_log" | grep -q oops'

# --- multi-argument submit keeps each argument intact ------------------------------------
id_argv=$(submit_id -o logs printf '%s|' "it's" "a b" '$HOME' '' '&&' 'x;y')
wait_for 3 "[ \"\$(field $id_argv Status)\" = exited ]"
check "multi-argument submit preserves quoting" "[ \"\$(\"\$Q\" logs \"\$id_argv\")\" = \"it's|a b|\\\$HOME||&&|x;y|\" ]"
id_line=$(submit_id -o logs 'echo one && echo two')
wait_for 3 "[ \"\$(field $id_line Status)\" = exited ]"
check "single-argument submit is a shell command line" '[ "$("$Q" logs "$id_line")" = "$(printf "one\ntwo")" ]'

# --- descriptors of the caller are not inherited ----------------------------------------
# The pipe's write end is passed to submit as fd 9 only. If the monitor or task kept it, `cat`
# would never see EOF and the pipeline would hang for as long as the task runs.
( "$Q" submit "sleep 1000" 9>&1 >/dev/null 2>&1 ) | cat >/dev/null &
pipe_reader=$!
check "caller's descriptors are not inherited by the task" "wait_for 5 '! kill -0 $pipe_reader 2>/dev/null'"
kill "$pipe_reader" 2>/dev/null

# --- invalid IDs ---------------------------------------------------------------------------
check "rejects zero ID" '! "$Q" stop -y 0 2>/dev/null'
check "rejects negative ID" '! "$Q" stop -y -- -1 2>/dev/null'
check "rejects junk ID" '! "$Q" stop -y 1x 2>/dev/null'
check "rejects unknown ID" '! "$Q" stop -y 999 2>/dev/null'

finish_tests
