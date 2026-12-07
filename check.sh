gcc -std=c99 -fsyntax-only -Wall -Wextra -Wpedantic \
    -D_POSIX_C_SOURCE=200809L -D_DEFAULT_SOURCE -D_DARWIN_C_SOURCE \
    -Isrc -Ithird_party/libargparse/include -Ithird_party/sqlite \
    src/*.c src/*/*.c
