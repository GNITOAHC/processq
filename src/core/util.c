#include "core/util.h"

#include <dirent.h>
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#if defined(__linux__)
#define FD_DIR "/proc/self/fd"
#else
#define FD_DIR "/dev/fd"
#endif
#define FD_SCAN_FALLBACK_MAX 65536 /* cap for the brute-force loop when FD_DIR is unavailable */

static int ensure_dir (const char *path, mode_t mode) {
    if (mkdir(path, mode) == 0) return 0;
    if (errno != EEXIST) return -1;
    struct stat st;
    if (stat(path, &st) != 0) return -1;
    if (!S_ISDIR(st.st_mode)) {
        errno = ENOTDIR;
        return -1;
    }
    return 0;
}

int mkdir_p (const char *path, mode_t mode) {
    if (path == NULL || path[0] == '\0') {
        errno = EINVAL;
        return -1;
    }
    char buf[PATH_MAX];
    size_t len = strlen(path);
    if (len >= sizeof(buf)) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(buf, path, len + 1);
    while (len > 1 && buf[len - 1] == '/')
        buf[--len] = '\0';

    for (char *p = buf + 1; *p; ++p) {
        if (*p != '/') continue;
        *p = '\0';
        int rc = ensure_dir(buf, mode);
        *p     = '/';
        if (rc != 0) return -1;
    }
    return ensure_dir(buf, mode);
}

void close_inherited_fds (int keep) {
    /* List the open descriptors first, then close them: closing while reading the directory
     * would disturb the listing (and the directory stream's own descriptor). */
    DIR *d = opendir(FD_DIR);
    if (d != NULL) {
        int self = dirfd(d), *fds = NULL;
        size_t n = 0, cap = 0;
        bool ok  = true;
        struct dirent *e;
        while ((e = readdir(d)) != NULL) {
            char *end;
            long fd = strtol(e->d_name, &end, 10);
            if (end == e->d_name || *end != '\0' || fd <= 2 || fd == self || fd == keep) continue;
            if (n == cap) {
                size_t ncap = cap ? cap * 2 : 32;
                int *tmp    = realloc(fds, ncap * sizeof(*fds));
                if (tmp == NULL) {
                    ok = false;
                    break;
                }
                fds = tmp;
                cap = ncap;
            }
            fds[n++] = (int)fd;
        }
        closedir(d);
        for (size_t i = 0; i < n; ++i)
            close(fds[i]);
        free(fds);
        if (ok) return;
    }

    /* Fallback: try every possible descriptor (bounded, since the limit can be huge). */
    long max = sysconf(_SC_OPEN_MAX);
    if (max < 0 || max > FD_SCAN_FALLBACK_MAX) max = FD_SCAN_FALLBACK_MAX;
    for (int fd = 3; fd < max; ++fd)
        if (fd != keep) close(fd);
}

int64_t now_ms (void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

void sleep_ms (int64_t ms) {
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000 };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}
