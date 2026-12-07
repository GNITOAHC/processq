/* Storage-layer tests. Every test uses its own temporary state directory. */
#include "core/procid.h"
#include "core/state.h"

#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include <sqlite3.h>

static int failures = 0;
static char tmproot[PATH_MAX];

/* snprintf for test paths: abort instead of silently truncating a path. */
__attribute__((format(printf, 3, 4))) static void path_fmt (char *buf, size_t len,
                                                             const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, len, fmt, ap);
    va_end(ap);
    if (n < 0 || (size_t)n >= len) {
        fprintf(stderr, "path too long: %s\n", buf);
        exit(2);
    }
}

#define CHECK(cond)                                                                            \
    do {                                                                                       \
        if (!(cond)) {                                                                         \
            fprintf(stderr, "  FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            ++failures;                                                                        \
        }                                                                                      \
    } while (0)

#define CHECK_RC(expr, want)                                                                   \
    do {                                                                                       \
        state_rc_t _rc = (expr);                                                               \
        if (_rc != (want)) {                                                                   \
            fprintf(stderr, "  FAIL %s:%d: %s = %s, want %s\n", __FILE__, __LINE__, #expr,     \
                    state_strerror(_rc), state_strerror(want));                                \
            ++failures;                                                                        \
        }                                                                                      \
    } while (0)

static void fresh_dir (const char *name, char *db_path, size_t len) {
    char dir[PATH_MAX];
    path_fmt(dir, sizeof(dir), "%s/%s", tmproot, name);
    mkdir(dir, 0700);
    setenv("XDG_STATE_HOME", dir, 1);
    char err[256];
    if (state_default_path(db_path, len, err, sizeof(err)) != STATE_OK) {
        fprintf(stderr, "state_default_path: %s\n", err);
        exit(2);
    }
}

static state_db_t *open_ok (const char *path) {
    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, path, STATE_ROLE_CLI);
    if (rc != STATE_OK) {
        fprintf(stderr, "state_open: %s\n", state_errmsg(db));
        exit(2);
    }
    return db;
}

static process_id_t create_task (state_db_t *db, const char *cmd) {
    process_id_t id      = 0;
    process_config_t cfg = { .command = cmd, .workdir = "/tmp", .logdir = "/tmp/logs" };
    CHECK_RC(state_create(db, &cfg, &id), STATE_OK);
    return id;
}

static void test_init_and_permissions (void) {
    char path[PATH_MAX];
    fresh_dir("init", path, sizeof(path));
    state_db_t *db = open_ok(path);
    state_close(db);

    struct stat st;
    CHECK(stat(path, &st) == 0 && (st.st_mode & 0777) == 0600);
    char dir[PATH_MAX];
    path_fmt(dir, sizeof(dir), "%s/init/processq", tmproot);
    CHECK(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);

    sqlite3 *raw;
    CHECK(sqlite3_open(path, &raw) == SQLITE_OK);
    sqlite3_stmt *q;
    sqlite3_prepare_v2(raw, "PRAGMA journal_mode", -1, &q, NULL);
    CHECK(sqlite3_step(q) == SQLITE_ROW && strcmp((const char *)sqlite3_column_text(q, 0), "wal") == 0);
    sqlite3_finalize(q);
    sqlite3_prepare_v2(raw, "PRAGMA user_version", -1, &q, NULL);
    CHECK(sqlite3_step(q) == SQLITE_ROW && sqlite3_column_int(q, 0) == 1);
    sqlite3_finalize(q);
    sqlite3_close(raw);
}

static void test_permissive_dir_is_tightened (void) {
    char dir[PATH_MAX], path[PATH_MAX], err[256];
    path_fmt(dir, sizeof(dir), "%s/legacy/processq", tmproot);
    path_fmt(path, sizeof(path), "%s/legacy", tmproot);
    mkdir(path, 0755);
    mkdir(dir, 0755);
    chmod(dir, 0755);
    setenv("XDG_STATE_HOME", path, 1);
    CHECK_RC(state_default_path(path, sizeof(path), err, sizeof(err)), STATE_OK);
    struct stat st;
    CHECK(stat(dir, &st) == 0 && (st.st_mode & 0777) == 0700);
}

static void test_relative_xdg_ignored (void) {
    char path[PATH_MAX], err[256], home[PATH_MAX];
    path_fmt(home, sizeof(home), "%s/home", tmproot);
    mkdir(home, 0700);
    char *old_home = getenv("HOME") ? strdup(getenv("HOME")) : NULL;
    setenv("HOME", home, 1);
    setenv("XDG_STATE_HOME", "relative/dir", 1);
    CHECK_RC(state_default_path(path, sizeof(path), err, sizeof(err)), STATE_OK);
    char want[PATH_MAX];
    path_fmt(want, sizeof(want), "%s/.local/state/processq/state.db", home);
    CHECK(strcmp(path, want) == 0);
    if (old_home) {
        setenv("HOME", old_home, 1);
        free(old_home);
    }
}

static void test_concurrent_init_and_ids (void) {
    char path[PATH_MAX];
    fresh_dir("concurrent", path, sizeof(path));
    enum { PROCS = 8, PER = 10 };
    for (int i = 0; i < PROCS; ++i) {
        pid_t pid = fork();
        if (pid == 0) {
            int bad = 0;
            for (int j = 0; j < PER; ++j) {
                state_db_t *db = NULL;
                process_id_t id;
                process_config_t cfg = { .command = "true", .workdir = "/", .logdir = "/tmp" };
                if (state_open(&db, path, STATE_ROLE_CLI) != STATE_OK ||
                    state_create(db, &cfg, &id) != STATE_OK) {
                    fprintf(stderr, "  child: %s\n", state_errmsg(db));
                    bad = 1;
                }
                state_close(db);
            }
            _exit(bad);
        }
    }
    for (int i = 0; i < PROCS; ++i) {
        int st;
        wait(&st);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    state_db_t *db = open_ok(path);
    process_info_t *items;
    size_t n;
    CHECK_RC(state_list(db, true, &items, &n), STATE_OK);
    CHECK(n == PROCS * PER);
    for (size_t i = 0; i < n; ++i)
        CHECK(items[i].id == (process_id_t)(i + 1)); /* unique, sorted, gap-free */
    state_free_list(items, n);
    state_close(db);
}

/* Many processes initializing the same fresh database at the same instant (released together
 * through a pipe). Regression test: switching to WAL could fail with "database is locked". */
static void test_simultaneous_first_open (void) {
    enum { ROUNDS = 10, PROCS = 32 };
    for (int r = 0; r < ROUNDS; ++r) {
        char name[32], path[PATH_MAX];
        snprintf(name, sizeof(name), "simultaneous%d", r);
        fresh_dir(name, path, sizeof(path));
        int go[2];
        if (pipe(go) != 0) {
            ++failures;
            return;
        }
        for (int i = 0; i < PROCS; ++i) {
            if (fork() == 0) {
                char c;
                close(go[1]);
                if (read(go[0], &c, 1) < 0) _exit(1); /* returns 0 (EOF) once released */
                state_db_t *db = NULL;
                state_rc_t rc  = state_open(&db, path, STATE_ROLE_CLI);
                if (rc != STATE_OK) fprintf(stderr, "  child: %s\n", state_errmsg(db));
                state_close(db);
                _exit(rc == STATE_OK ? 0 : 1);
            }
        }
        close(go[0]);
        close(go[1]); /* release all children at once */
        for (int i = 0; i < PROCS; ++i) {
            int st;
            wait(&st);
            CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
        }
    }
}

static void test_round_trip (void) {
    char path[PATH_MAX];
    fresh_dir("roundtrip", path, sizeof(path));
    state_db_t *db  = open_ok(path);
    const char *cmd = "echo \"it's\" 'quoted' \\\n  && printf '%s\\n' \"line two\"; echo ünïcødé";
    char longdir[1200];
    memset(longdir, 'a', sizeof(longdir));
    longdir[0]                   = '/';
    longdir[sizeof(longdir) - 1] = '\0';

    process_id_t id;
    process_config_t cfg = { .command = cmd, .workdir = longdir, .logdir = "/var/log/x y" };
    CHECK_RC(state_create(db, &cfg, &id), STATE_OK);

    process_info_t p;
    CHECK_RC(state_get(db, id, &p), STATE_OK);
    CHECK(strcmp(p.command, cmd) == 0);
    CHECK(strcmp(p.workdir, longdir) == 0);
    CHECK(strncmp(p.stdout_path, "/var/log/x y/queue-1-", 21) == 0);
    CHECK(strstr(p.stderr_path, ".err") != NULL);
    CHECK(p.status == PS_STARTING && p.generation == 1 && p.desired_running);
    CHECK(p.monitor_pid == 0 && p.child_pid == 0 && p.monitor_identity == NULL);
    CHECK(!p.has_exit_code && !p.has_exit_signal && p.started_at == 0);
    CHECK(p.request_result == REQ_RESULT_NONE && p.request_error == NULL);
    state_free_process(&p);

    CHECK_RC(state_get(db, 999, &p), STATE_NOT_FOUND);
    state_close(db);
}

static void test_lifecycle_and_guards (void) {
    char path[PATH_MAX];
    fresh_dir("lifecycle", path, sizeof(path));
    state_db_t *db  = open_ok(path);
    process_id_t id = create_task(db, "sleep 100");
    int64_t seq, seq2, gen;

    /* Requests are rejected while the guard does not match. */
    CHECK_RC(state_request_stop(db, id, 2, &seq), STATE_CONFLICT);
    CHECK_RC(state_monitor_claim(db, id, 2, 100, "m"), STATE_CONFLICT);
    CHECK_RC(state_monitor_claim(db, id, 1, 100, "m"), STATE_OK);
    CHECK_RC(state_monitor_claim(db, id, 1, 101, "m2"), STATE_CONFLICT); /* already claimed */
    CHECK_RC(state_monitor_child_started(db, id, 1, 200, "c", false, 0), STATE_OK);

    /* One pending request at a time. */
    CHECK_RC(state_request_restart(db, id, 1, NULL, &seq), STATE_OK);
    CHECK(seq == 1);
    CHECK_RC(state_request_stop(db, id, 1, &seq2), STATE_PENDING);

    /* Restart acknowledged together with the new child. */
    CHECK_RC(state_monitor_transition(db, id, 1, PS_RESTARTING), STATE_OK);
    CHECK_RC(state_monitor_child_started(db, id, 1, 201, "c2", true, 5), STATE_CONFLICT);
    CHECK_RC(state_monitor_child_started(db, id, 1, 201, "c2", true, seq), STATE_OK);

    process_info_t p;
    CHECK_RC(state_get(db, id, &p), STATE_OK);
    CHECK(p.status == PS_RUNNING && p.child_pid == 201 && p.restart_count == 1);
    CHECK(p.applied_seq == 1 && p.request_result == REQ_RESULT_OK);
    state_free_process(&p);

    /* Stop: acknowledged by finish. */
    CHECK_RC(state_request_stop(db, id, 1, &seq), STATE_OK);
    CHECK(seq == 2);
    int ws = 15; /* killed by SIGTERM */
    CHECK_RC(state_monitor_finish(db, id, 1, PS_STOPPED, &ws, seq, true, NULL), STATE_OK);
    CHECK_RC(state_get(db, id, &p), STATE_OK);
    CHECK(p.status == PS_STOPPED && !p.desired_running && p.monitor_pid == 0 && p.child_pid == 0);
    CHECK(p.applied_seq == 2 && p.request_result == REQ_RESULT_OK);
    CHECK(p.has_exit_signal && p.exit_signal == 15 && !p.has_exit_code);
    state_free_process(&p);

    /* Terminal tasks accept no requests; a stale monitor cannot write. */
    CHECK_RC(state_request_stop(db, id, 1, &seq), STATE_CONFLICT);
    CHECK_RC(state_monitor_child_started(db, id, 1, 300, "c", true, 0), STATE_CONFLICT);

    /* Relaunch claims generation 2 and applies overrides; generation 1 is fenced off. */
    process_overrides_t ov = { .logdir = "/new/logs", .auto_restart = 1 };
    CHECK_RC(state_claim_relaunch(db, id, 2, &ov, &gen), STATE_CONFLICT);
    CHECK_RC(state_claim_relaunch(db, id, 1, &ov, &gen), STATE_OK);
    CHECK(gen == 2);
    CHECK_RC(state_claim_relaunch(db, id, 1, &ov, &gen), STATE_CONFLICT);
    CHECK_RC(state_monitor_claim(db, id, 1, 100, "old"), STATE_CONFLICT);
    CHECK_RC(state_monitor_claim(db, id, 2, 400, "new"), STATE_OK);
    CHECK_RC(state_get(db, id, &p), STATE_OK);
    CHECK(p.generation == 2 && p.status == PS_STARTING && p.auto_restart && p.desired_running);
    CHECK(strncmp(p.stdout_path, "/new/logs/queue-1-", 18) == 0);
    state_free_process(&p);
    state_close(db);
}

static void test_finish_resolves_late_requests (void) {
    char path[PATH_MAX];
    fresh_dir("late", path, sizeof(path));
    state_db_t *db  = open_ok(path);
    process_id_t a  = create_task(db, "a");
    process_id_t b  = create_task(db, "b");
    int64_t seq;
    int ws = 0;
    process_info_t p;

    /* Stop committed after the monitor's last poll, then the task exits on its own. */
    CHECK_RC(state_monitor_claim(db, a, 1, 10, "m"), STATE_OK);
    CHECK_RC(state_monitor_child_started(db, a, 1, 11, "c", false, 0), STATE_OK);
    CHECK_RC(state_request_stop(db, a, 1, &seq), STATE_OK);
    CHECK_RC(state_monitor_finish(db, a, 1, PS_EXITED, &ws, 0, false, NULL), STATE_OK);
    CHECK_RC(state_get(db, a, &p), STATE_OK);
    CHECK(p.applied_seq == seq && p.request_result == REQ_RESULT_OK && p.has_exit_code);
    state_free_process(&p);

    /* Same for a restart: reported as an error, not silently successful. */
    CHECK_RC(state_monitor_claim(db, b, 1, 20, "m"), STATE_OK);
    CHECK_RC(state_monitor_child_started(db, b, 1, 21, "c", false, 0), STATE_OK);
    CHECK_RC(state_request_restart(db, b, 1, NULL, &seq), STATE_OK);
    CHECK_RC(state_monitor_finish(db, b, 1, PS_EXITED, &ws, 0, false, NULL), STATE_OK);
    CHECK_RC(state_get(db, b, &p), STATE_OK);
    CHECK(p.applied_seq == seq && p.request_result == REQ_RESULT_ERROR && p.request_error != NULL);
    state_free_process(&p);
    state_close(db);
}

static void test_lost_and_delete (void) {
    char path[PATH_MAX];
    fresh_dir("lost", path, sizeof(path));
    state_db_t *db  = open_ok(path);
    process_id_t id = create_task(db, "x");
    int64_t seq;

    CHECK_RC(state_monitor_claim(db, id, 1, 50, "m"), STATE_OK);
    CHECK_RC(state_delete(db, id), STATE_CONFLICT);          /* active */
    CHECK_RC(state_mark_lost(db, id, 1, 51), STATE_CONFLICT); /* different monitor */
    CHECK_RC(state_mark_lost(db, id, 1, 50), STATE_OK);
    CHECK_RC(state_request_stop(db, id, 1, &seq), STATE_CONFLICT);

    process_info_t *items;
    size_t n;
    CHECK_RC(state_list(db, false, &items, &n), STATE_OK);
    CHECK(n == 1 && items[0].status == PS_LOST); /* unresolved tasks stay in the default list */
    state_free_list(items, n);

    CHECK_RC(state_delete(db, id), STATE_OK);
    CHECK_RC(state_delete(db, id), STATE_NOT_FOUND);

    /* AUTOINCREMENT: deleted IDs are never reused. */
    process_id_t next = create_task(db, "y");
    CHECK(next == id + 1);

    /* Launch failure before the monitor claims. */
    CHECK_RC(state_mark_launch_failed(db, next, 1, "boom"), STATE_OK);
    CHECK_RC(state_mark_launch_failed(db, next, 1, "boom"), STATE_CONFLICT);
    CHECK_RC(state_list(db, false, &items, &n), STATE_OK);
    CHECK(n == 0); /* failed is terminal and hidden by default */
    state_free_list(items, n);
    CHECK_RC(state_list(db, true, &items, &n), STATE_OK);
    CHECK(n == 1 && items[0].status == PS_FAILED);
    state_free_list(items, n);
    state_close(db);
}

static void test_unsupported_and_corrupt (void) {
    char path[PATH_MAX];
    fresh_dir("newer", path, sizeof(path));
    state_close(open_ok(path));
    sqlite3 *raw;
    sqlite3_open(path, &raw);
    sqlite3_exec(raw, "PRAGMA user_version = 99", NULL, NULL, NULL);
    sqlite3_close(raw);
    state_db_t *db = NULL;
    CHECK_RC(state_open(&db, path, STATE_ROLE_CLI), STATE_UNSUPPORTED);
    state_close(db);

    fresh_dir("corrupt", path, sizeof(path));
    FILE *f = fopen(path, "w");
    fputs("this is definitely not a sqlite database, just some garbage bytes .........", f);
    fclose(f);
    chmod(path, 0600);
    db = NULL;
    CHECK_RC(state_open(&db, path, STATE_ROLE_CLI), STATE_ERROR);
    state_close(db);

    fresh_dir("symlink", path, sizeof(path));
    char target[PATH_MAX];
    path_fmt(target, sizeof(target), "%s/elsewhere.db", tmproot);
    CHECK(symlink(target, path) == 0);
    db = NULL;
    CHECK_RC(state_open(&db, path, STATE_ROLE_CLI), STATE_ERROR);
    state_close(db);
    struct stat st;
    CHECK(lstat(target, &st) != 0); /* nothing created through the link */
}

static void test_procid (void) {
    char ident[256];
    CHECK(procid_get(getpid(), ident, sizeof(ident)) == PROCID_OK);
    CHECK(procid_check(getpid(), ident) == PROCID_MATCH);
    CHECK(procid_check(getpid(), "linux:other:1") == PROCID_MISMATCH);
    CHECK(procid_check(getpid(), NULL) == PROCID_UNKNOWN);

    pid_t child = fork();
    if (child == 0) _exit(0);
    int st;
    waitpid(child, &st, 0);
    CHECK(procid_check(child, ident) == PROCID_MISMATCH);
}

int main (void) {
    const char *base = getenv("TMPDIR") ? getenv("TMPDIR") : "/tmp";
    snprintf(tmproot, sizeof(tmproot), "%s/processq-test-XXXXXX", base);
    if (mkdtemp(tmproot) == NULL) {
        perror("mkdtemp");
        return 2;
    }

    struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        { "init_and_permissions", test_init_and_permissions },
        { "permissive_dir_is_tightened", test_permissive_dir_is_tightened },
        { "relative_xdg_ignored", test_relative_xdg_ignored },
        { "concurrent_init_and_ids", test_concurrent_init_and_ids },
        { "simultaneous_first_open", test_simultaneous_first_open },
        { "round_trip", test_round_trip },
        { "lifecycle_and_guards", test_lifecycle_and_guards },
        { "finish_resolves_late_requests", test_finish_resolves_late_requests },
        { "lost_and_delete", test_lost_and_delete },
        { "unsupported_and_corrupt", test_unsupported_and_corrupt },
        { "procid", test_procid },
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); ++i) {
        int before = failures;
        tests[i].fn();
        printf("%s %s\n", failures == before ? "ok  " : "FAIL", tests[i].name);
    }

    char cmd[PATH_MAX + 16];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", tmproot);
    if (system(cmd) != 0) fprintf(stderr, "warning: could not remove %s\n", tmproot);

    printf(failures ? "%d check(s) failed\n" : "all storage tests passed\n", failures);
    return failures ? 1 : 0;
}
