#include "actions/logs.h"
#include "actions/control.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

static volatile sig_atomic_t g_interrupted = 0;
static void on_interrupt (int sig) {
    (void)sig;
    g_interrupted = 1;
}

/* Offset where the last `lines` lines of the file start (scanning backwards in chunks). */
static off_t tail_offset (int fd, off_t size, int lines) {
    if (lines <= 0 || size == 0) return 0;
    char buf[8192];
    off_t pos = size;
    int seen  = 0;
    /* A trailing newline terminates the last line rather than starting a new one. */
    char last;
    if (pread(fd, &last, 1, size - 1) == 1 && last == '\n') --pos;
    while (pos > 0) {
        size_t chunk = pos > (off_t)sizeof(buf) ? sizeof(buf) : (size_t)pos;
        pos -= (off_t)chunk;
        ssize_t n = pread(fd, buf, chunk, pos);
        if (n <= 0) return 0;
        for (ssize_t i = n - 1; i >= 0; --i) {
            if (buf[i] == '\n' && ++seen == lines) return pos + i + 1;
        }
    }
    return 0;
}

static int copy_range (int fd, off_t from, off_t to) {
    char buf[8192];
    while (from < to) {
        size_t want = to - from > (off_t)sizeof(buf) ? sizeof(buf) : (size_t)(to - from);
        ssize_t n   = pread(fd, buf, want, from);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return n < 0 ? -1 : 0;
        if (fwrite(buf, 1, (size_t)n, stdout) != (size_t)n) return -1;
        from += n;
    }
    fflush(stdout);
    return 0;
}

int show_logs (process_id_t id, bool use_stderr, int lines, bool follow) {
    char path[4096];
    if (state_path_or_report(path, sizeof(path)) != 0) return 1;
    process_info_t t;
    if (fetch_task(path, id, &t) != STATE_OK) return 1;

    const char *log = use_stderr ? t.stderr_path : t.stdout_path;
    int fd          = open(log, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        fprintf(stderr, "error: cannot open %s: %s\n", log, strerror(errno));
        state_free_process(&t);
        return 1;
    }
    state_free_process(&t);

    struct stat st;
    int ret = 1;
    if (fstat(fd, &st) != 0) goto out;
    off_t pos = st.st_size;
    if (copy_range(fd, tail_offset(fd, pos, lines), pos) != 0) goto out;

    if (follow) {
        signal(SIGINT, on_interrupt);
        signal(SIGTERM, on_interrupt);
        while (!g_interrupted) {
            struct timespec ts = { .tv_sec = 0, .tv_nsec = 250 * 1000000L };
            nanosleep(&ts, NULL);
            if (fstat(fd, &st) != 0) goto out;
            if (st.st_size < pos) pos = 0; /* truncated */
            if (st.st_size > pos) {
                if (copy_range(fd, pos, st.st_size) != 0) goto out;
                pos = st.st_size;
            }
        }
    }
    ret = 0;
out:
    close(fd);
    return ret;
}
