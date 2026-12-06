/*
 * Per-task monitor.
 *
 * One independent, single-threaded monitor supervises one task. It is the only process that ever
 * signals the task's child, and it only signals a child it forked and has not yet reaped (a
 * zombie keeps its PID, so the PID cannot be recycled before waitpid() returns it). The CLI never
 * signals PIDs; it writes durable requests into the task row, which the monitor polls.
 *
 * Every database access opens a connection, runs one short operation and closes it again, so no
 * connection is ever open across fork(), sleep or a wait.
 */
#include "core/daemonize.h"
#include "core/procid.h"
#include "globals.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define PERSIST_ATTEMPTS 20  /* bounded retries for a state write ... */
#define PERSIST_RETRY_MS 250 /* ... about 5 s in total */

/* ------------------------------------------------------------------------------------------ */
/* Signals: handlers only set a flag and wake the loop through a self-pipe.                   */
/* ------------------------------------------------------------------------------------------ */

static volatile sig_atomic_t g_terminate = 0;
static int g_wake[2]                     = { -1, -1 };

static void on_signal (int sig) {
    int saved = errno;
    if (sig != SIGCHLD) g_terminate = 1;
    if (g_wake[1] >= 0) {
        char c    = 0;
        ssize_t r = write(g_wake[1], &c, 1);
        (void)r;
    }
    errno = saved;
}

static void drain_wake_pipe (void) {
    char buf[64];
    while (read(g_wake[0], buf, sizeof(buf)) > 0) {}
}

/* ------------------------------------------------------------------------------------------ */
/* Small helpers                                                                              */
/* ------------------------------------------------------------------------------------------ */

static int64_t now_ms (void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms (int64_t ms) {
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000 };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

static void set_cloexec (int fd) { fcntl(fd, F_SETFD, fcntl(fd, F_GETFD) | FD_CLOEXEC); }
static void set_nonblock (int fd) { fcntl(fd, F_SETFL, fcntl(fd, F_GETFL) | O_NONBLOCK); }

static char *xstrdup (const char *s) {
    char *d = strdup(s ? s : "");
    if (d == NULL) _exit(EXIT_FAILURE);
    return d;
}

/* ------------------------------------------------------------------------------------------ */
/* Monitor state                                                                              */
/* ------------------------------------------------------------------------------------------ */

typedef enum { PH_RUNNING, PH_TERMINATING, PH_DELAY } phase_t;
typedef enum { OP_NONE, OP_STOP, OP_RESTART } op_t;

typedef struct {
    const daemonize_args_t *a;
    /* Refreshed from the row on every poll; only used when spawning or after an exit. */
    char *stdout_path;
    char *stderr_path;
    bool auto_restart;

    pid_t child; /* locally owned, unreaped child (also its process group); 0 when none */
    phase_t phase;
    op_t term_for; /* why the child is being terminated */

    op_t op;        /* request being executed */
    int64_t op_seq; /* its sequence; 0 for a local termination signal */

    int64_t kill_deadline;
    bool killed;
    int64_t restart_deadline;
    int64_t next_poll;
    bool db_failing;
    char last_err[256];
} monitor_t;

static void mlog (const monitor_t *m, const char *level, const char *fmt, ...) {
    int fd = open(m->stderr_path, O_WRONLY | O_APPEND | O_CREAT | O_CLOEXEC, S_IRUSR | S_IWUSR);
    if (fd < 0) return;
    time_t now = time(NULL);
    struct tm tm;
    char ts[64], msg[512], line[700];
    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y-%m-%d %H:%M:%S", &tm);
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    int n = snprintf(line, sizeof(line), "[queue] [%s] %s timestamp=%s\n", level, msg, ts);
    if (n > 0) {
        ssize_t r = write(fd, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1);
        (void)r;
    }
    close(fd);
}

static void log_exit_status (const monitor_t *m, const int *ws) {
    if (ws == NULL) mlog(m, "exit", "unknown_exit");
    else if (WIFEXITED(*ws)) mlog(m, "exit", "exit_code=%d", WEXITSTATUS(*ws));
    else if (WIFSIGNALED(*ws)) mlog(m, "exit", "killed_by_signal=%d", WTERMSIG(*ws));
    else mlog(m, "exit", "unknown_exit");
}

/*
 * Run one guarded state write with bounded retries on busy/I/O errors. Guard conflicts are not
 * retried. `call` may use the connection `db`.
 */
#define PERSIST(m, rc, call)                                                                   \
    do {                                                                                       \
        for (int attempt_ = 1;; ++attempt_) {                                                  \
            state_db_t *db = NULL;                                                             \
            rc = state_open(&db, (m)->a->state_path, STATE_ROLE_MONITOR);                     \
            if (rc == STATE_OK) rc = (call);                                                   \
            if (rc != STATE_OK)                                                                \
                snprintf((m)->last_err, sizeof((m)->last_err), "%s", state_errmsg(db));        \
            state_close(db);                                                                   \
            if ((rc != STATE_BUSY && rc != STATE_ERROR) || attempt_ >= PERSIST_ATTEMPTS) break; \
            sleep_ms(PERSIST_RETRY_MS);                                                        \
        }                                                                                      \
        if (rc != STATE_OK) mlog((m), "error", "state update failed: %s", (m)->last_err);     \
    } while (0)

/* Signal the owned child's process group (it is the group leader and still unreaped). */
static void signal_child (monitor_t *m, int sig) {
    if (m->child <= 0) return;
    if (killpg(m->child, sig) != 0 && errno == ESRCH) kill(m->child, sig);
}

/* Terminate and reap our own child: SIGTERM, grace period, then SIGKILL. */
static void terminate_and_reap (monitor_t *m) {
    if (m->child <= 0) return;
    signal_child(m, SIGTERM);
    int64_t deadline = now_ms() + STOP_GRACE_MS;
    int st;
    for (;;) {
        pid_t r = waitpid(m->child, &st, WNOHANG);
        if (r == m->child || (r < 0 && errno == ECHILD)) break;
        if (now_ms() >= deadline) {
            signal_child(m, SIGKILL);
            while (waitpid(m->child, &st, 0) < 0 && errno == EINTR) {}
            break;
        }
        sleep_ms(50);
    }
    m->child = 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Spawning                                                                                   */
/* ------------------------------------------------------------------------------------------ */

enum { SP_PGID = 1, SP_DEVNULL, SP_STDOUT, SP_STDERR, SP_CHDIR, SP_EXEC };

typedef struct {
    int stage;
    int err;
} spawn_err_t;

static const char *stage_name (int stage) {
    switch (stage) {
    case SP_PGID: return "setpgid";
    case SP_DEVNULL: return "open /dev/null";
    case SP_STDOUT: return "open stdout log";
    case SP_STDERR: return "open stderr log";
    case SP_CHDIR: return "chdir to working directory";
    case SP_EXEC: return "exec /bin/bash";
    }
    return "child setup";
}

static void redirect (int stage, const char *path, int flags, int target, spawn_err_t *e) {
    if (e->stage) return;
    int fd = open(path, flags, S_IRUSR | S_IWUSR);
    if (fd < 0 || dup2(fd, target) < 0) {
        e->stage = stage;
        e->err   = errno;
    }
    if (fd > STDERR_FILENO) close(fd);
}

/*
 * Fork and exec the task in its own process group. A close-on-exec pipe reports setup/exec
 * failures, so success means bash was exec'd (not that the command itself is healthy).
 * Returns the child PID, or -1 with err set (the failed child is reaped).
 */
static pid_t spawn_child (monitor_t *m, char *err, size_t errlen) {
    int ep[2];
    if (pipe(ep) != 0) {
        snprintf(err, errlen, "pipe: %s", strerror(errno));
        return -1;
    }
    set_cloexec(ep[0]);
    set_cloexec(ep[1]);

    pid_t pid = fork();
    if (pid < 0) {
        snprintf(err, errlen, "fork: %s", strerror(errno));
        close(ep[0]);
        close(ep[1]);
        return -1;
    }
    if (pid == 0) {
        spawn_err_t e = { 0, 0 };

        /* Undo the monitor's signal setup so the task starts with a clean slate. */
        struct sigaction dfl;
        memset(&dfl, 0, sizeof(dfl));
        dfl.sa_handler = SIG_DFL;
        sigemptyset(&dfl.sa_mask);
        const int sigs[] = { SIGTERM, SIGINT, SIGHUP, SIGCHLD, SIGPIPE };
        for (size_t i = 0; i < sizeof(sigs) / sizeof(sigs[0]); ++i)
            sigaction(sigs[i], &dfl, NULL);
        sigset_t none;
        sigemptyset(&none);
        sigprocmask(SIG_SETMASK, &none, NULL);

        if (setpgid(0, 0) != 0) {
            e.stage = SP_PGID;
            e.err   = errno;
        }
        redirect(SP_DEVNULL, "/dev/null", O_RDONLY, STDIN_FILENO, &e);
        redirect(SP_STDOUT, m->stdout_path, O_WRONLY | O_CREAT | O_APPEND, STDOUT_FILENO, &e);
        redirect(SP_STDERR, m->stderr_path, O_WRONLY | O_CREAT | O_APPEND, STDERR_FILENO, &e);
        if (!e.stage && m->a->workdir != NULL && chdir(m->a->workdir) != 0) {
            e.stage = SP_CHDIR;
            e.err   = errno;
        }
        if (!e.stage) {
            execl("/bin/bash", "bash", "-c", m->a->command, (char *)NULL);
            e.stage = SP_EXEC;
            e.err   = errno;
        }
        ssize_t r = write(ep[1], &e, sizeof(e));
        (void)r;
        _exit(127);
    }

    setpgid(pid, pid); /* also from the parent, so the group exists before we ever signal it */
    close(ep[1]);
    spawn_err_t e;
    ssize_t n;
    do {
        n = read(ep[0], &e, sizeof(e));
    } while (n < 0 && errno == EINTR);
    close(ep[0]);
    if (n == 0) return pid; /* pipe closed by a successful exec */

    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
    if (n == (ssize_t)sizeof(e)) snprintf(err, errlen, "%s failed: %s", stage_name(e.stage), strerror(e.err));
    else snprintf(err, errlen, "child setup failed");
    return -1;
}

static const char *identity_of (pid_t pid, char *buf, size_t len) {
    return procid_get(pid, buf, len) == PROCID_OK ? buf : NULL;
}

/* ------------------------------------------------------------------------------------------ */
/* Transitions                                                                                */
/* ------------------------------------------------------------------------------------------ */

/* Record a terminal status, resolve outstanding requests and exit the monitor. */
static void finish (monitor_t *m, process_status_t status, const int *ws, bool ack_ok,
                    const char *error) {
    state_rc_t rc;
    PERSIST(m, rc,
            state_monitor_finish(db, m->a->id, m->a->generation, status, ws, m->op_seq, ack_ok,
                                 error));
    mlog(m, "info", "Monitor stopped (status=%s)", process_status_name(status));
    exit(rc == STATE_OK ? EXIT_SUCCESS : EXIT_FAILURE);
}

/* The row was deleted or relaunched under a newer generation: never write as its owner. */
static void ownership_lost (monitor_t *m) {
    mlog(m, "error", "task %lld generation %lld is no longer owned by this monitor; exiting",
         (long long)m->a->id, (long long)m->a->generation);
    terminate_and_reap(m);
    exit(EXIT_FAILURE);
}

/* Spawn a replacement child (manual restart or automatic restart after the delay). */
static void respawn (monitor_t *m) {
    char err[256];
    pid_t pid = spawn_child(m, err, sizeof(err));
    if (pid < 0) {
        mlog(m, "error", "restart failed: %s", err);
        finish(m, PS_FAILED, NULL, false, err);
    }
    m->child = pid;
    m->phase = PH_RUNNING;

    char ident[256];
    state_rc_t rc;
    PERSIST(m, rc,
            state_monitor_child_started(db, m->a->id, m->a->generation, pid,
                                        identity_of(pid, ident, sizeof(ident)), true, m->op_seq));
    if (rc == STATE_CONFLICT) ownership_lost(m);
    if (rc != STATE_OK) {
        /* Do not leave a child running that the registry does not know about. */
        terminate_and_reap(m);
        finish(m, PS_FAILED, NULL, false, "could not record the restarted child");
    }
    mlog(m, "info", "Process restarted (pid=%d)", (int)pid);
    m->op     = OP_NONE;
    m->op_seq = 0;
}

static void begin_terminate (monitor_t *m, op_t why) {
    signal_child(m, SIGTERM);
    m->phase         = PH_TERMINATING;
    m->term_for      = why;
    m->kill_deadline = now_ms() + STOP_GRACE_MS;
    m->killed        = false;
    state_rc_t rc;
    PERSIST(m, rc,
            state_monitor_transition(db, m->a->id, m->a->generation,
                                     why == OP_STOP ? PS_STOPPING : PS_RESTARTING));
    if (rc == STATE_CONFLICT) ownership_lost(m);
}

/* Stop takes precedence over everything, including a restart in progress. */
static void begin_stop (monitor_t *m, int64_t seq) {
    m->op     = OP_STOP;
    m->op_seq = seq;
    if (m->child <= 0) finish(m, PS_STOPPED, NULL, true, NULL); /* e.g. during restart delay */
    if (m->phase == PH_TERMINATING) {
        m->term_for = OP_STOP; /* already terminating: just do not respawn */
        return;
    }
    mlog(m, "info", "Stopping process (pid=%d)", (int)m->child);
    begin_terminate(m, OP_STOP);
}

static void begin_restart (monitor_t *m, int64_t seq) {
    m->op     = OP_RESTART;
    m->op_seq = seq;
    if (m->child <= 0) { /* waiting out the automatic restart delay: restart now */
        respawn(m);
        return;
    }
    mlog(m, "info", "Restarting process on request (pid=%d)", (int)m->child);
    begin_terminate(m, OP_RESTART);
}

static void on_child_exit (monitor_t *m, const int *ws) {
    log_exit_status(m, ws);
    state_rc_t rc;

    if (m->phase == PH_TERMINATING) {
        if (m->term_for == OP_STOP || g_terminate)
            finish(m, PS_STOPPED, ws, m->op == OP_STOP,
                   "monitor received a termination signal before the restart completed");
        if (ws) {
            PERSIST(m, rc,
                    state_monitor_child_exited(db, m->a->id, m->a->generation, *ws, PS_RESTARTING));
            if (rc == STATE_CONFLICT) ownership_lost(m);
        }
        respawn(m);
        return;
    }

    if (g_terminate) finish(m, PS_STOPPED, ws, true, NULL);

    if (m->auto_restart) {
        if (ws) {
            PERSIST(m, rc,
                    state_monitor_child_exited(db, m->a->id, m->a->generation, *ws, PS_RESTARTING));
            if (rc == STATE_CONFLICT) ownership_lost(m);
        }
        mlog(m, "info", "Restarting process in %d seconds", AUTO_RESTART_DELAY_MS / 1000);
        m->phase            = PH_DELAY;
        m->restart_deadline = now_ms() + AUTO_RESTART_DELAY_MS;
        return;
    }

    bool clean = ws != NULL && WIFEXITED(*ws) && WEXITSTATUS(*ws) == 0;
    finish(m, clean ? PS_EXITED : PS_FAILED, ws, true, NULL);
}

/*
 * Read our row and act on a pending request. Returns 0 after a successful read, -1 when the
 * database is unavailable (supervision continues; nothing new is spawned).
 */
static int poll_row (monitor_t *m) {
    state_db_t *db = NULL;
    process_info_t info;
    state_rc_t rc = state_open(&db, m->a->state_path, STATE_ROLE_MONITOR);
    if (rc == STATE_OK) rc = state_get(db, m->a->id, &info);
    if (rc != STATE_OK && rc != STATE_NOT_FOUND) {
        if (!m->db_failing) mlog(m, "error", "state read failed: %s", state_errmsg(db));
        m->db_failing = true;
        state_close(db);
        return -1;
    }
    state_close(db); /* before acting: acting may fork */
    if (m->db_failing) mlog(m, "info", "state database available again");
    m->db_failing = false;

    if (rc == STATE_NOT_FOUND) ownership_lost(m);
    if (info.generation != m->a->generation) {
        state_free_process(&info);
        ownership_lost(m);
    }

    if (strcmp(info.stdout_path, m->stdout_path) != 0) {
        free(m->stdout_path);
        m->stdout_path = xstrdup(info.stdout_path);
    }
    if (strcmp(info.stderr_path, m->stderr_path) != 0) {
        free(m->stderr_path);
        m->stderr_path = xstrdup(info.stderr_path);
    }
    m->auto_restart = info.auto_restart;

    bool pending      = info.request_seq > info.applied_seq;
    int64_t seq       = info.request_seq;
    bool want_running = info.desired_running;
    state_free_process(&info);

    if (pending && m->op == OP_NONE) {
        if (want_running) begin_restart(m, seq);
        else begin_stop(m, seq);
    }
    return 0;
}

/* ------------------------------------------------------------------------------------------ */
/* Monitor entry                                                                              */
/* ------------------------------------------------------------------------------------------ */

static void startup_ack (int *fd, bool ok, const char *msg) {
    if (*fd < 0) return;
    char buf[512];
    int n = snprintf(buf, sizeof(buf), "%c%s", ok ? '0' : '1', msg ? msg : "");
    if (n > 0) {
        ssize_t r = write(*fd, buf, (size_t)n < sizeof(buf) ? (size_t)n : sizeof(buf) - 1);
        (void)r;
    }
    close(*fd);
    *fd = -1;
}

static void install_signals (void) {
    if (pipe(g_wake) != 0) _exit(EXIT_FAILURE);
    for (int i = 0; i < 2; ++i) {
        set_cloexec(g_wake[i]);
        set_nonblock(g_wake[i]);
    }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    sigaction(SIGTERM, &sa, NULL);
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGHUP, &sa, NULL);
    sa.sa_flags |= SA_NOCLDSTOP; /* never SA_NOCLDWAIT/SIG_IGN: we reap our own child */
    sigaction(SIGCHLD, &sa, NULL);
    signal(SIGPIPE, SIG_IGN);
}

static void monitor_main (const daemonize_args_t *a, int ack_fd) {
    monitor_t m;
    memset(&m, 0, sizeof(m));
    m.a            = a;
    m.stdout_path  = xstrdup(a->stdout_path);
    m.stderr_path  = xstrdup(a->stderr_path);
    m.auto_restart = a->auto_restart;
    m.op           = OP_NONE;

    install_signals();
    int devnull = open("/dev/null", O_RDWR);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > STDERR_FILENO) close(devnull);
    }
    if (chdir("/") != 0) {} /* all paths are absolute; do not pin the caller's cwd */

    char ident[256], err[256];
    state_rc_t rc;

    /* 1. Publish monitor identity before starting the child. */
    PERSIST(&m, rc,
            state_monitor_claim(db, a->id, a->generation, getpid(),
                                identity_of(getpid(), ident, sizeof(ident))));
    if (rc != STATE_OK) {
        snprintf(err, sizeof(err), "could not claim task: %s", m.last_err);
        startup_ack(&ack_fd, false, err);
        exit(EXIT_FAILURE);
    }

    /* 2. Spawn and record the child. */
    pid_t pid = spawn_child(&m, err, sizeof(err));
    if (pid < 0) {
        mlog(&m, "error", "start failed: %s", err);
        startup_ack(&ack_fd, false, err);
        finish(&m, PS_FAILED, NULL, false, err);
    }
    m.child = pid;
    m.phase = PH_RUNNING;
    PERSIST(&m, rc,
            state_monitor_child_started(db, a->id, a->generation, pid,
                                        identity_of(pid, ident, sizeof(ident)), false, 0));
    if (rc != STATE_OK) {
        terminate_and_reap(&m);
        snprintf(err, sizeof(err), "could not record child: %s", m.last_err);
        startup_ack(&ack_fd, false, err);
        if (rc == STATE_CONFLICT) exit(EXIT_FAILURE);
        finish(&m, PS_FAILED, NULL, false, err);
    }
    startup_ack(&ack_fd, true, NULL);
    mlog(&m, "info", "Monitor started (task=%lld generation=%lld monitor=%d child=%d)",
         (long long)a->id, (long long)a->generation, (int)getpid(), (int)pid);

    /* 3. Supervise. */
    m.next_poll = now_ms() + MONITOR_POLL_INTERVAL_MS;
    for (;;) {
        drain_wake_pipe();

        /* Reap first, and forget the PID immediately. */
        if (m.child > 0) {
            int st;
            pid_t r = waitpid(m.child, &st, WNOHANG);
            if (r == m.child || (r < 0 && errno == ECHILD)) {
                m.child = 0;
                on_child_exit(&m, r > 0 ? &st : NULL);
                continue;
            }
        }

        /* A termination signal to the monitor is a local stop. */
        if (g_terminate && !(m.op == OP_STOP && (m.phase == PH_TERMINATING || m.child <= 0)))
            begin_stop(&m, 0);

        int64_t now = now_ms();
        if (now >= m.next_poll) {
            poll_row(&m);
            m.next_poll = now_ms() + MONITOR_POLL_INTERVAL_MS;
        }

        now = now_ms();
        if (m.phase == PH_TERMINATING && !m.killed && m.child > 0 && now >= m.kill_deadline) {
            mlog(&m, "info", "Grace period expired; sending SIGKILL (pid=%d)", (int)m.child);
            signal_child(&m, SIGKILL);
            m.killed = true;
        }
        if (m.phase == PH_DELAY && now >= m.restart_deadline) {
            /* Re-check intent and ownership right before spawning; never spawn blind. */
            if (poll_row(&m) == 0 && m.phase == PH_DELAY && m.op == OP_NONE) respawn(&m);
            else if (m.phase == PH_DELAY) m.restart_deadline = now_ms() + MONITOR_POLL_INTERVAL_MS;
        }

        /* Sleep until the next poll or deadline, or until a signal wakes us. */
        now          = now_ms();
        int64_t wake = m.next_poll;
        if (m.phase == PH_TERMINATING && !m.killed && m.kill_deadline < wake) wake = m.kill_deadline;
        if (m.phase == PH_DELAY && m.restart_deadline < wake) wake = m.restart_deadline;
        int timeout = wake > now ? (int)(wake - now) : 0;
        struct pollfd pfd = { .fd = g_wake[0], .events = POLLIN, .revents = 0 };
        poll(&pfd, 1, timeout);
    }
}

/* ------------------------------------------------------------------------------------------ */
/* Launch                                                                                     */
/* ------------------------------------------------------------------------------------------ */

int daemonize (const daemonize_args_t *args, char *errbuf, size_t errlen) {
    int ack[2];
    if (pipe(ack) != 0) {
        snprintf(errbuf, errlen, "pipe: %s", strerror(errno));
        return -1;
    }
    set_cloexec(ack[0]);
    set_cloexec(ack[1]);
    fflush(NULL); /* no duplicated buffered output in the forked processes */

    pid_t pid = fork();
    if (pid < 0) {
        snprintf(errbuf, errlen, "fork: %s", strerror(errno));
        close(ack[0]);
        close(ack[1]);
        return -1;
    }
    if (pid == 0) {
        close(ack[0]);
        if (setsid() < 0) _exit(EXIT_FAILURE);
        pid_t p2 = fork(); /* the monitor is not a session leader: it can't acquire a terminal */
        if (p2 < 0) _exit(EXIT_FAILURE);
        if (p2 > 0) _exit(EXIT_SUCCESS);
        monitor_main(args, ack[1]);
        _exit(EXIT_FAILURE);
    }

    close(ack[1]);
    char buf[512];
    size_t used = 0;
    for (;;) {
        ssize_t n = read(ack[0], buf + used, sizeof(buf) - 1 - used);
        if (n > 0) {
            used += (size_t)n;
            if (used == sizeof(buf) - 1) break;
        } else if (n == 0 || errno != EINTR) {
            break;
        }
    }
    close(ack[0]);
    int st;
    while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}

    buf[used] = '\0';
    if (used == 0) {
        snprintf(errbuf, errlen, "monitor exited during startup");
        return -1;
    }
    if (buf[0] == '0') return 0;
    snprintf(errbuf, errlen, "%s", buf + 1);
    return -1;
}
