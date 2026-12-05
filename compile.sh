#!/bin/bash
set -e

mkdir -p obj bin

# Initialize and update submodules (e.g., third_party/libargparse)
# git submodule update --init --recursive

rm -f obj/*.o

CC=${CC:-gcc}
VERSION_FLAG=${VERSION:+-DVERSION=\"$VERSION\"}

THIRD_PARTY_INCLUDE="-Ithird_party/libargparse/include"
THIRD_PARTY_LIB="-Lthird_party/libargparse -largparse"
CFLAGS="-Isrc $THIRD_PARTY_INCLUDE"

(cd third_party/libargparse && make)

for f in src/*.c src/*/*.c; do
    o="obj/$(echo "${f#src/}" | tr / _ | sed 's/\.c$/.o/')"
    $CC $CFLAGS $VERSION_FLAG -c "$f" -o "$o"
done

$CC obj/*.o $THIRD_PARTY_LIB -o bin/main
