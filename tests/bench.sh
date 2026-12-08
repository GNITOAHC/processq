#!/bin/bash
# Manual measurements (not part of tests/run.sh): binary size, submit/stop/restart latency and
# idle monitor CPU. Usage: tests/bench.sh [monitors=20] [idle_seconds=30]
set -u
ROOT=$(cd "$(dirname "$0")/.." && pwd)
Q="$ROOT/bin/main"
N=${1:-20}
IDLE=${2:-30}
T=$(mktemp -d "${TMPDIR:-/tmp}/processq-bench-XXXXXX")
export XDG_STATE_HOME="$T/state"
cd "$T" || exit 1
trap 'for id in $("$Q" list 2>/dev/null | awk "NR>1 {print \$1}"); do "$Q" stop -y "$id" >/dev/null 2>&1 & done; wait; rm -rf "$T"' EXIT

ms () { perl -MTime::HiRes=time -e 'printf "%d\n", time()*1000'; }
cpu_seconds () { # sum of CPU time (seconds) for the given PIDs
    ps -o time= -p "$(echo "$@" | tr ' ' ',')" | awk -F'[:.]' '
        { n = NF; s = 0; if (n == 4) s = $1*3600 + $2*60 + $3 + $4/100; else if (n == 3) s = $1*60 + $2 + $3/100; else s = $1; t += s }
        END { printf "%.2f\n", t }'
}

echo "binary: $(wc -c <"$Q" | tr -d ' ') bytes ($("$Q" --version))"

t0=$(ms); "$Q" submit "sleep 100000" >/dev/null; t1=$(ms)
echo "submit latency (until startup ack): $((t1 - t0)) ms"
t0=$(ms); "$Q" restart -y 1 >/dev/null; t1=$(ms)
echo "restart latency (in-place, until ack): $((t1 - t0)) ms"
t0=$(ms); "$Q" stop -y 1 >/dev/null; t1=$(ms)
echo "stop latency (until ack): $((t1 - t0)) ms"

t0=$(ms)
for i in $(seq 2 $((N + 1))); do "$Q" submit "sleep 100000" >/dev/null & done
wait
t1=$(ms)
echo "$N concurrent submissions: $((t1 - t0)) ms total"

mons=$("$Q" list | awk 'NR>1 {print $1}' | while read -r id; do "$Q" list --id "$id" | sed -n 's/^Monitor PID: *//p'; done | tr '\n' ' ')
before=$(cpu_seconds $mons)
sleep "$IDLE"
after=$(cpu_seconds $mons)
echo "idle: $N monitors over ${IDLE}s used $(echo "$after - $before" | bc) CPU-seconds total" \
     "(~$((N * 2)) polls/s nominal at the 500 ms interval)"
