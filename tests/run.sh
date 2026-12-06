#!/bin/bash
# Build and run the test suite. Run ./compile.sh first (provides obj/sqlite3.o and bin/main).
set -e
cd "$(dirname "$0")/.."

CC=${CC:-gcc}
mkdir -p build/tests

if [ ! -f obj/sqlite3.o ]; then
    echo "obj/sqlite3.o missing; run ./compile.sh first" >&2
    exit 1
fi

$CC -Wall -Wextra -Isrc -Ithird_party/sqlite \
    tests/test_state.c src/core/state.c src/core/procid.c src/core/util.c obj/sqlite3.o \
    -pthread -lm -o build/tests/test_state
./build/tests/test_state

# SQLite shell (test-only) for fault-injection tests that need to edit rows directly.
$CC -O1 -DSQLITE_OMIT_LOAD_EXTENSION -Ithird_party/sqlite third_party/sqlite/shell.c obj/sqlite3.o \
    -pthread -lm -o build/tests/sqlite3

for t in tests/*.sh; do
    case "$t" in tests/run.sh | tests/bench.sh | tests/lib.sh) continue ;; esac
    echo "==> $t"
    bash "$t"
done
