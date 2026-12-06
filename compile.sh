#!/bin/bash
set -e

mkdir -p obj bin
rm -f obj/*.o

CC=${CC:-gcc}
VERSION_FLAG=${VERSION:+-DVERSION=\"$VERSION\"}
SQLITE_DIR=third_party/sqlite

THIRD_PARTY_INCLUDE="-Ithird_party/libargparse/include -I$SQLITE_DIR"
THIRD_PARTY_LIB="-Lthird_party/libargparse -largparse"
CFLAGS="-Isrc $THIRD_PARTY_INCLUDE"
SQLITE_FLAGS="-DSQLITE_THREADSAFE=1 -DSQLITE_OMIT_LOAD_EXTENSION"
SQLITE_LIBS="-pthread -lm"

for f in third_party/libargparse/Makefile "$SQLITE_DIR/sqlite3.c" "$SQLITE_DIR/sqlite3.h"; do
    if [ ! -f "$f" ]; then
        echo "Missing $f; run: git submodule update --init --recursive" >&2
        exit 1
    fi
done

# Clean first so objects from a previous compiler/target are never reused.
(cd third_party/libargparse && make clean >/dev/null && make CC="$CC")

# Embedded SQLite amalgamation (never shell.c, which defines its own main).
$CC -O2 -pthread $SQLITE_FLAGS -c "$SQLITE_DIR/sqlite3.c" -o obj/sqlite3.o

for f in src/*.c src/*/*.c; do
    o="obj/$(echo "${f#src/}" | tr / _ | sed 's/\.c$/.o/')"
    $CC $CFLAGS $VERSION_FLAG -c "$f" -o "$o"
done

$CC obj/*.o $THIRD_PARTY_LIB $SQLITE_LIBS -o bin/main
