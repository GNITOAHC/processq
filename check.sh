gcc -std=c99 -fsyntax-only -Wall -Wextra -Wpedantic \
    -Isrc -Ithird_party/libargparse/include \
    src/*.c src/*/*.c
