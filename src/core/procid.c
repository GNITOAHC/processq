#include "core/procid.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#if defined(__APPLE__)
#include <libproc.h>
#include <sys/proc_info.h>
#include <sys/sysctl.h>
#include <sys/time.h>
#elif defined(__linux__)
#include <fcntl.h>
#include <stdlib.h>
#include <unistd.h>
#endif

#if defined(__linux__)
static int read_small_file (const char *path, char *buf, size_t len) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n;
    do {
        n = read(fd, buf, len - 1);
    } while (n < 0 && errno == EINTR);
    int saved = errno;
    close(fd);
    if (n < 0) {
        errno = saved;
        return -1;
    }
    buf[n] = '\0';
    return 0;
}
#endif

procid_rc_t procid_get (pid_t pid, char *buf, size_t len) {
    if (pid <= 0 || buf == NULL || len == 0) return PROCID_ERROR;

#if defined(__linux__)
    char path[64], stat[1024], boot[128];
    snprintf(path, sizeof(path), "/proc/%d/stat", (int)pid);
    if (read_small_file(path, stat, sizeof(stat)) != 0)
        return (errno == ENOENT || errno == ESRCH) ? PROCID_GONE : PROCID_ERROR;

    /* Fields after the command name, which may itself contain spaces and parentheses. */
    char *p = strrchr(stat, ')');
    if (p == NULL || p[1] != ' ') return PROCID_ERROR;
    p += 2;
    char state = *p;
    if (state == 'Z' || state == 'X') return PROCID_GONE;

    /* p is field 3 (state); starttime is field 22. */
    for (int field = 3; field < 22; ++field) {
        p = strchr(p, ' ');
        if (p == NULL) return PROCID_ERROR;
        ++p;
    }
    char *end;
    errno                    = 0;
    unsigned long long start = strtoull(p, &end, 10);
    if (errno != 0 || end == p) return PROCID_ERROR;

    if (read_small_file("/proc/sys/kernel/random/boot_id", boot, sizeof(boot)) != 0)
        return PROCID_ERROR;
    boot[strcspn(boot, "\n")] = '\0';

    int n = snprintf(buf, len, "linux:%s:%llu", boot, start);
    return (n > 0 && (size_t)n < len) ? PROCID_OK : PROCID_ERROR;

#elif defined(__APPLE__)
    struct proc_bsdinfo info;
    errno = 0;
    int n = proc_pidinfo(pid, PROC_PIDTBSDINFO, 0, &info, sizeof(info));
    if (n <= 0) return errno == ESRCH ? PROCID_GONE : PROCID_ERROR;
    if (n != (int)sizeof(info)) return PROCID_ERROR;
    if (info.pbi_status == SZOMB) return PROCID_GONE;

    struct timeval boot;
    size_t blen = sizeof(boot);
    int mib[2]  = { CTL_KERN, KERN_BOOTTIME };
    if (sysctl(mib, 2, &boot, &blen, NULL, 0) != 0) return PROCID_ERROR;

    n = snprintf(buf, len, "darwin:%ld.%06ld:%llu.%06llu", (long)boot.tv_sec, (long)boot.tv_usec,
                 (unsigned long long)info.pbi_start_tvsec,
                 (unsigned long long)info.pbi_start_tvusec);
    return (n > 0 && (size_t)n < len) ? PROCID_OK : PROCID_ERROR;

#else
    (void)pid;
    (void)buf;
    (void)len;
    return PROCID_ERROR;
#endif
}

procid_check_t procid_check (pid_t pid, const char *identity) {
    if (pid <= 0) return PROCID_MISMATCH;
    if (identity == NULL || identity[0] == '\0') return PROCID_UNKNOWN;
    char now[256];
    switch (procid_get(pid, now, sizeof(now))) {
    case PROCID_OK: return strcmp(now, identity) == 0 ? PROCID_MATCH : PROCID_MISMATCH;
    case PROCID_GONE: return PROCID_MISMATCH;
    default: return PROCID_UNKNOWN;
    }
}
