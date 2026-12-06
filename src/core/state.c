#include "core/state.h"
#include "core/fsutil.h"

#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <sqlite3.h>

#define SCHEMA_VERSION      1
#define CLI_BUSY_TIMEOUT_MS 5000
#define MON_BUSY_TIMEOUT_MS 100

struct state_db {
    sqlite3 *conn;
    char err[512];
};

/* ------------------------------------------------------------------------------------------ */
/* Names                                                                                      */
/* ------------------------------------------------------------------------------------------ */

static const char *const status_names[] = {
    [PS_STARTING] = "starting", [PS_RUNNING] = "running", [PS_RESTARTING] = "restarting",
    [PS_STOPPING] = "stopping", [PS_STOPPED] = "stopped", [PS_EXITED] = "exited",
    [PS_FAILED] = "failed",     [PS_LOST] = "lost",
};
#define STATUS_COUNT ((int)(sizeof(status_names) / sizeof(status_names[0])))

const char *process_status_name (process_status_t s) {
    return ((int)s >= 0 && (int)s < STATUS_COUNT) ? status_names[s] : "unknown";
}

static int status_from_name (const char *name, process_status_t *out) {
    for (int i = 0; name != NULL && i < STATUS_COUNT; ++i) {
        if (strcmp(name, status_names[i]) == 0) {
            *out = (process_status_t)i;
            return 0;
        }
    }
    return -1;
}

bool process_status_is_terminal (process_status_t s) {
    return s == PS_STOPPED || s == PS_EXITED || s == PS_FAILED;
}

bool process_status_is_active (process_status_t s) {
    return s == PS_STARTING || s == PS_RUNNING || s == PS_RESTARTING || s == PS_STOPPING;
}

const char *state_backend_version (void) { return sqlite3_libversion(); }

const char *state_strerror (state_rc_t rc) {
    switch (rc) {
    case STATE_OK: return "ok";
    case STATE_NOT_FOUND: return "task not found";
    case STATE_CONFLICT: return "task state changed or does not allow this operation";
    case STATE_PENDING: return "another request is still pending for this task";
    case STATE_BUSY: return "state database is busy";
    case STATE_UNSUPPORTED: return "state database was created by a newer version of processq";
    case STATE_ERROR: return "state database error";
    }
    return "unknown error";
}

const char *state_errmsg (const state_db_t *db) {
    if (db == NULL) return "out of memory";
    return db->err[0] ? db->err : "no error";
}

/* ------------------------------------------------------------------------------------------ */
/* Error helpers                                                                              */
/* ------------------------------------------------------------------------------------------ */

static void set_err (state_db_t *db, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(db->err, sizeof(db->err), fmt, ap);
    va_end(ap);
}

/* Map a SQLite result code to state_rc_t, recording the SQLite message on failure. */
static state_rc_t sql_fail (state_db_t *db, int rc, const char *what) {
    set_err(db, "%s: %s", what, db->conn ? sqlite3_errmsg(db->conn) : sqlite3_errstr(rc));
    switch (rc & 0xff) {
    case SQLITE_BUSY:
    case SQLITE_LOCKED: return STATE_BUSY;
    default: return STATE_ERROR;
    }
}

static state_rc_t exec_sql (state_db_t *db, const char *sql) {
    int rc = sqlite3_exec(db->conn, sql, NULL, NULL, NULL);
    return rc == SQLITE_OK ? STATE_OK : sql_fail(db, rc, sql);
}

static state_rc_t prepare (state_db_t *db, const char *sql, sqlite3_stmt **st) {
    int rc = sqlite3_prepare_v2(db->conn, sql, -1, st, NULL);
    return rc == SQLITE_OK ? STATE_OK : sql_fail(db, rc, "prepare");
}

static state_rc_t begin_immediate (state_db_t *db) { return exec_sql(db, "BEGIN IMMEDIATE"); }

static state_rc_t commit (state_db_t *db) {
    state_rc_t rc = exec_sql(db, "COMMIT");
    if (rc != STATE_OK) sqlite3_exec(db->conn, "ROLLBACK", NULL, NULL, NULL);
    return rc;
}

static void rollback (state_db_t *db) {
    if (!sqlite3_get_autocommit(db->conn)) sqlite3_exec(db->conn, "ROLLBACK", NULL, NULL, NULL);
}

/* Run a prepared write statement to completion, finalize it and report changed rows. */
static state_rc_t step_done (state_db_t *db, sqlite3_stmt *st, int *changes) {
    int rc = sqlite3_step(st);
    sqlite3_finalize(st);
    if (rc != SQLITE_DONE) return sql_fail(db, rc, "step");
    if (changes) *changes = sqlite3_changes(db->conn);
    return STATE_OK;
}

static void bind_text_or_null (sqlite3_stmt *st, int idx, const char *s) {
    if (s) sqlite3_bind_text(st, idx, s, -1, SQLITE_TRANSIENT);
    else sqlite3_bind_null(st, idx);
}

static void bind_pid_or_null (sqlite3_stmt *st, int idx, pid_t pid) {
    if (pid > 0) sqlite3_bind_int64(st, idx, (sqlite3_int64)pid);
    else sqlite3_bind_null(st, idx);
}

/* ------------------------------------------------------------------------------------------ */
/* Paths                                                                                      */
/* ------------------------------------------------------------------------------------------ */

state_rc_t state_default_path (char *buf, size_t len, char *errbuf, size_t errlen) {
    const char *xdg = getenv("XDG_STATE_HOME");
    char base[PATH_MAX];
    int n;

    if (xdg != NULL && xdg[0] == '/') {
        n = snprintf(base, sizeof(base), "%s", xdg);
    } else {
        const char *home = getenv("HOME");
        if (home == NULL || home[0] != '/') {
            struct passwd *pw = getpwuid(getuid());
            home              = pw ? pw->pw_dir : NULL;
        }
        if (home == NULL || home[0] != '/') {
            snprintf(errbuf, errlen, "cannot determine an absolute home directory");
            return STATE_ERROR;
        }
        n = snprintf(base, sizeof(base), "%s/.local/state", home);
    }
    if (n < 0 || (size_t)n >= sizeof(base)) {
        snprintf(errbuf, errlen, "state directory path too long");
        return STATE_ERROR;
    }

    char dir[PATH_MAX];
    n = snprintf(dir, sizeof(dir), "%s/processq", base);
    if (n < 0 || (size_t)n >= sizeof(dir)) {
        snprintf(errbuf, errlen, "state directory path too long");
        return STATE_ERROR;
    }

    mode_t old = umask(077);
    int rc     = mkdir_p(base, 0700);
    if (rc == 0 && mkdir(dir, 0700) != 0 && errno != EEXIST) rc = -1;
    int saved = errno;
    umask(old);
    if (rc != 0) {
        snprintf(errbuf, errlen, "cannot create %s: %s", dir, strerror(saved));
        return STATE_ERROR;
    }

    struct stat st;
    if (lstat(dir, &st) != 0) {
        snprintf(errbuf, errlen, "cannot stat %s: %s", dir, strerror(errno));
        return STATE_ERROR;
    }
    if (!S_ISDIR(st.st_mode)) {
        snprintf(errbuf, errlen, "%s is not a directory (symlinks are rejected)", dir);
        return STATE_ERROR;
    }
    if (st.st_uid != geteuid()) {
        snprintf(errbuf, errlen, "%s is not owned by the current user", dir);
        return STATE_ERROR;
    }
    /* Tighten directories created by older versions or a permissive umask. */
    if ((st.st_mode & 077) != 0 && chmod(dir, 0700) != 0) {
        snprintf(errbuf, errlen, "cannot restrict permissions of %s: %s", dir, strerror(errno));
        return STATE_ERROR;
    }

    n = snprintf(buf, len, "%s/state.db", dir);
    if (n < 0 || (size_t)n >= len) {
        snprintf(errbuf, errlen, "state database path too long");
        return STATE_ERROR;
    }
    return STATE_OK;
}

/* Reject a pre-existing database that is a symlink, not a regular file or not ours. */
static state_rc_t check_db_file (state_db_t *db, const char *path) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        if (errno == ENOENT) return STATE_OK; /* will be created */
        set_err(db, "cannot stat %s: %s", path, strerror(errno));
        return STATE_ERROR;
    }
    if (!S_ISREG(st.st_mode)) {
        set_err(db, "%s is not a regular file (symlinks are rejected)", path);
        return STATE_ERROR;
    }
    if (st.st_uid != geteuid()) {
        set_err(db, "%s is not owned by the current user", path);
        return STATE_ERROR;
    }
    if ((st.st_mode & 077) != 0 && chmod(path, 0600) != 0) {
        set_err(db, "cannot restrict permissions of %s: %s", path, strerror(errno));
        return STATE_ERROR;
    }
    return STATE_OK;
}

/* ------------------------------------------------------------------------------------------ */
/* Open / schema                                                                              */
/* ------------------------------------------------------------------------------------------ */

static const char *const schema_v1 =
    "CREATE TABLE processes ("
    "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
    "  command TEXT NOT NULL,"
    "  workdir TEXT NOT NULL,"
    "  stdout_path TEXT NOT NULL,"
    "  stderr_path TEXT NOT NULL,"
    "  auto_restart INTEGER NOT NULL DEFAULT 0 CHECK (auto_restart IN (0,1)),"
    "  desired_running INTEGER NOT NULL DEFAULT 1 CHECK (desired_running IN (0,1)),"
    "  status TEXT NOT NULL DEFAULT 'starting' CHECK (status IN ("
    "    'starting','running','restarting','stopping','stopped','exited','failed','lost')),"
    "  monitor_pid INTEGER CHECK (monitor_pid > 0),"
    "  monitor_identity TEXT,"
    "  child_pid INTEGER CHECK (child_pid > 0),"
    "  child_identity TEXT,"
    "  generation INTEGER NOT NULL DEFAULT 1 CHECK (generation > 0),"
    "  request_seq INTEGER NOT NULL DEFAULT 0,"
    "  applied_seq INTEGER NOT NULL DEFAULT 0 CHECK (applied_seq <= request_seq),"
    "  request_result TEXT CHECK (request_result IN ('ok','error')),"
    "  request_error TEXT,"
    "  restart_count INTEGER NOT NULL DEFAULT 0 CHECK (restart_count >= 0),"
    "  exit_code INTEGER,"
    "  exit_signal INTEGER,"
    "  created_at INTEGER NOT NULL DEFAULT (unixepoch()),"
    "  started_at INTEGER,"
    "  exited_at INTEGER,"
    "  updated_at INTEGER NOT NULL DEFAULT (unixepoch())"
    ");"
    "PRAGMA user_version = 1;";

static state_rc_t read_user_version (state_db_t *db, int *version) {
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db, "PRAGMA user_version", &st);
    if (rc != STATE_OK) return rc;
    int r = sqlite3_step(st);
    if (r != SQLITE_ROW) {
        sqlite3_finalize(st);
        return sql_fail(db, r, "read schema version");
    }
    *version = sqlite3_column_int(st, 0);
    sqlite3_finalize(st);
    return STATE_OK;
}

static state_rc_t ensure_wal (state_db_t *db) {
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db, "PRAGMA journal_mode=WAL", &st);
    if (rc != STATE_OK) return rc;
    int r = sqlite3_step(st);
    if (r != SQLITE_ROW) {
        sqlite3_finalize(st);
        return sql_fail(db, r, "enable WAL");
    }
    const char *mode = (const char *)sqlite3_column_text(st, 0);
    bool ok          = mode != NULL && sqlite3_stricmp(mode, "wal") == 0;
    if (!ok) set_err(db, "could not enable WAL (journal mode is %s)", mode ? mode : "unknown");
    sqlite3_finalize(st);
    return ok ? STATE_OK : STATE_ERROR;
}

static state_rc_t init_schema (state_db_t *db) {
    int version   = 0;
    state_rc_t rc = read_user_version(db, &version);
    if (rc != STATE_OK) return rc;
    if (version == SCHEMA_VERSION) return STATE_OK;
    if (version > SCHEMA_VERSION) {
        set_err(db, "schema version %d is newer than supported version %d", version,
                SCHEMA_VERSION);
        return STATE_UNSUPPORTED;
    }

    /* journal_mode cannot change inside a transaction. */
    if ((rc = ensure_wal(db)) != STATE_OK) return rc;
    if ((rc = begin_immediate(db)) != STATE_OK) return rc;
    /* Another process may have initialized it while we waited for the lock. */
    if ((rc = read_user_version(db, &version)) != STATE_OK) goto fail;
    if (version == 0) {
        if ((rc = exec_sql(db, schema_v1)) != STATE_OK) goto fail;
    } else if (version != SCHEMA_VERSION) {
        set_err(db, "unsupported schema version %d", version);
        rc = version > SCHEMA_VERSION ? STATE_UNSUPPORTED : STATE_ERROR;
        goto fail;
    }
    return commit(db);
fail:
    rollback(db);
    return rc;
}

state_rc_t state_open (state_db_t **out, const char *path, state_role_t role) {
    *out          = NULL;
    state_db_t *db = calloc(1, sizeof(*db));
    if (db == NULL) return STATE_ERROR;
    *out = db;

    if (path == NULL || path[0] != '/') {
        set_err(db, "state database path must be absolute");
        return STATE_ERROR;
    }
    /* Canonicalize the directory (it may legitimately contain symlinks, e.g. /var on macOS);
     * the database file itself must not be a symlink, which NOFOLLOW enforces. */
    char resolved[PATH_MAX];
    {
        const char *slash = strrchr(path, '/');
        char dir[PATH_MAX], real[PATH_MAX];
        size_t dlen = (size_t)(slash - path);
        if (dlen == 0) dlen = 1;
        if (dlen >= sizeof(dir)) {
            set_err(db, "state database path too long");
            return STATE_ERROR;
        }
        memcpy(dir, path, dlen);
        dir[dlen] = '\0';
        if (realpath(dir, real) == NULL) {
            set_err(db, "cannot resolve %s: %s", dir, strerror(errno));
            return STATE_ERROR;
        }
        int n = snprintf(resolved, sizeof(resolved), "%s/%s", strcmp(real, "/") ? real : "",
                         slash + 1);
        if (n < 0 || (size_t)n >= sizeof(resolved)) {
            set_err(db, "state database path too long");
            return STATE_ERROR;
        }
        path = resolved;
    }
    state_rc_t rc = check_db_file(db, path);
    if (rc != STATE_OK) return rc;

    /* Database and its WAL/SHM sidecars are created owner-only. */
    mode_t old = umask(077);
    int r      = sqlite3_open_v2(path, &db->conn,
                                 SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE | SQLITE_OPEN_NOFOLLOW,
                                 NULL);
    umask(old);
    if (r != SQLITE_OK) return sql_fail(db, r, "open state database");

    sqlite3_extended_result_codes(db->conn, 1);
    sqlite3_busy_timeout(db->conn,
                         role == STATE_ROLE_MONITOR ? MON_BUSY_TIMEOUT_MS : CLI_BUSY_TIMEOUT_MS);
    /* Keep the WAL file between short-lived connections instead of recreating it every poll. */
    int persist = 1;
    sqlite3_file_control(db->conn, "main", SQLITE_FCNTL_PERSIST_WAL, &persist);

    if ((rc = exec_sql(db, "PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON;")) != STATE_OK)
        return rc;
    return init_schema(db);
}

void state_close (state_db_t *db) {
    if (db == NULL) return;
    if (db->conn) {
        rollback(db);
        sqlite3_close(db->conn);
    }
    free(db);
}

/* ------------------------------------------------------------------------------------------ */
/* Row decoding                                                                               */
/* ------------------------------------------------------------------------------------------ */

#define SELECT_COLUMNS                                                                         \
    "SELECT id, command, workdir, stdout_path, stderr_path, auto_restart, desired_running, "  \
    "status, monitor_pid, monitor_identity, child_pid, child_identity, generation, "          \
    "request_seq, applied_seq, request_result, request_error, restart_count, exit_code, "     \
    "exit_signal, created_at, started_at, exited_at, updated_at FROM processes "

/* Copy a text column; *ok becomes false on allocation failure. */
static char *col_text (sqlite3_stmt *st, int col, bool *ok) {
    const unsigned char *t = sqlite3_column_text(st, col);
    if (t == NULL) return NULL;
    char *s = strdup((const char *)t);
    if (s == NULL) *ok = false;
    return s;
}

static int64_t col_int_or_zero (sqlite3_stmt *st, int col) {
    return sqlite3_column_type(st, col) == SQLITE_NULL ? 0 : sqlite3_column_int64(st, col);
}

static state_rc_t decode_row (state_db_t *db, sqlite3_stmt *st, process_info_t *p) {
    bool ok = true;
    memset(p, 0, sizeof(*p));
    p->id               = sqlite3_column_int64(st, 0);
    p->command          = col_text(st, 1, &ok);
    p->workdir          = col_text(st, 2, &ok);
    p->stdout_path      = col_text(st, 3, &ok);
    p->stderr_path      = col_text(st, 4, &ok);
    p->auto_restart     = sqlite3_column_int(st, 5) != 0;
    p->desired_running  = sqlite3_column_int(st, 6) != 0;
    const char *status  = (const char *)sqlite3_column_text(st, 7);
    p->monitor_pid      = (pid_t)col_int_or_zero(st, 8);
    p->monitor_identity = col_text(st, 9, &ok);
    p->child_pid        = (pid_t)col_int_or_zero(st, 10);
    p->child_identity   = col_text(st, 11, &ok);
    p->generation       = sqlite3_column_int64(st, 12);
    p->request_seq      = sqlite3_column_int64(st, 13);
    p->applied_seq      = sqlite3_column_int64(st, 14);
    const char *result  = (const char *)sqlite3_column_text(st, 15);
    p->request_error    = col_text(st, 16, &ok);
    p->restart_count    = sqlite3_column_int64(st, 17);
    p->has_exit_code    = sqlite3_column_type(st, 18) != SQLITE_NULL;
    p->exit_code        = sqlite3_column_int(st, 18);
    p->has_exit_signal  = sqlite3_column_type(st, 19) != SQLITE_NULL;
    p->exit_signal      = sqlite3_column_int(st, 19);
    p->created_at       = col_int_or_zero(st, 20);
    p->started_at       = col_int_or_zero(st, 21);
    p->exited_at        = col_int_or_zero(st, 22);
    p->updated_at       = col_int_or_zero(st, 23);

    p->request_result = REQ_RESULT_NONE;
    if (result != NULL) p->request_result = strcmp(result, "ok") == 0 ? REQ_RESULT_OK : REQ_RESULT_ERROR;

    if (!ok || status_from_name(status, &p->status) != 0) {
        state_free_process(p);
        set_err(db, ok ? "invalid status in task %lld" : "out of memory reading task %lld",
                (long long)sqlite3_column_int64(st, 0));
        return STATE_ERROR;
    }
    return STATE_OK;
}

void state_free_process (process_info_t *p) {
    if (p == NULL) return;
    free(p->command);
    free(p->workdir);
    free(p->stdout_path);
    free(p->stderr_path);
    free(p->monitor_identity);
    free(p->child_identity);
    free(p->request_error);
    memset(p, 0, sizeof(*p));
}

void state_free_list (process_info_t *items, size_t count) {
    if (items == NULL) return;
    for (size_t i = 0; i < count; ++i)
        state_free_process(&items[i]);
    free(items);
}

/* ------------------------------------------------------------------------------------------ */
/* Queries                                                                                    */
/* ------------------------------------------------------------------------------------------ */

state_rc_t state_get (state_db_t *db, process_id_t id, process_info_t *out) {
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db, SELECT_COLUMNS "WHERE id = ?1", &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    int r = sqlite3_step(st);
    if (r == SQLITE_ROW) {
        rc = decode_row(db, st, out);
    } else if (r == SQLITE_DONE) {
        set_err(db, "task %lld not found", (long long)id);
        rc = STATE_NOT_FOUND;
    } else {
        rc = sql_fail(db, r, "read task");
    }
    sqlite3_finalize(st);
    return rc;
}

state_rc_t state_list (state_db_t *db, bool include_inactive, process_info_t **out,
                       size_t *count) {
    *out   = NULL;
    *count = 0;
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db,
                            SELECT_COLUMNS
                            "WHERE ?1 OR status NOT IN ('stopped','exited','failed') ORDER BY id",
                            &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int(st, 1, include_inactive ? 1 : 0);

    process_info_t *items = NULL;
    size_t n = 0, cap = 0;
    int r;
    while ((r = sqlite3_step(st)) == SQLITE_ROW) {
        if (n == cap) {
            size_t ncap         = cap ? cap * 2 : 8;
            process_info_t *tmp = realloc(items, ncap * sizeof(*items));
            if (tmp == NULL) {
                set_err(db, "out of memory");
                rc = STATE_ERROR;
                break;
            }
            items = tmp;
            cap   = ncap;
        }
        if ((rc = decode_row(db, st, &items[n])) != STATE_OK) break;
        ++n;
    }
    if (rc == STATE_OK && r != SQLITE_DONE) rc = sql_fail(db, r, "list tasks");
    sqlite3_finalize(st);
    if (rc != STATE_OK) {
        state_free_list(items, n);
        return rc;
    }
    *out   = items;
    *count = n;
    return STATE_OK;
}

/* ------------------------------------------------------------------------------------------ */
/* Creation and CLI-side requests                                                             */
/* ------------------------------------------------------------------------------------------ */

/* Build unique log paths: <logdir>/queue-<id>-<YYYYmmdd-HHMMSS>.{out,err}. */
static state_rc_t build_log_paths (state_db_t *db, const char *logdir, process_id_t id,
                                   char **out_path, char **err_path) {
    if (logdir == NULL || logdir[0] != '/') {
        set_err(db, "log directory must be an absolute path");
        return STATE_ERROR;
    }
    time_t now = time(NULL);
    struct tm tm;
    char ts[32];
    localtime_r(&now, &tm);
    strftime(ts, sizeof(ts), "%Y%m%d-%H%M%S", &tm);

    size_t len = strlen(logdir) + 64;
    if (len > PATH_MAX) {
        set_err(db, "log directory path too long");
        return STATE_ERROR;
    }
    *out_path = malloc(len);
    *err_path = malloc(len);
    if (*out_path == NULL || *err_path == NULL) {
        free(*out_path);
        free(*err_path);
        *out_path = *err_path = NULL;
        set_err(db, "out of memory");
        return STATE_ERROR;
    }
    const char *sep = logdir[strlen(logdir) - 1] == '/' ? "" : "/";
    snprintf(*out_path, len, "%s%squeue-%lld-%s.out", logdir, sep, (long long)id, ts);
    snprintf(*err_path, len, "%s%squeue-%lld-%s.err", logdir, sep, (long long)id, ts);
    return STATE_OK;
}

/* Apply overrides to a row inside an open transaction. */
static state_rc_t apply_overrides (state_db_t *db, process_id_t id, const process_overrides_t *ov) {
    if (ov == NULL) return STATE_OK;
    state_rc_t rc;
    sqlite3_stmt *st;
    if (ov->logdir != NULL) {
        char *out_path = NULL, *err_path = NULL;
        if ((rc = build_log_paths(db, ov->logdir, id, &out_path, &err_path)) != STATE_OK) return rc;
        rc = prepare(db, "UPDATE processes SET stdout_path=?2, stderr_path=?3 WHERE id=?1", &st);
        if (rc == STATE_OK) {
            sqlite3_bind_int64(st, 1, id);
            sqlite3_bind_text(st, 2, out_path, -1, SQLITE_TRANSIENT);
            sqlite3_bind_text(st, 3, err_path, -1, SQLITE_TRANSIENT);
            rc = step_done(db, st, NULL);
        }
        free(out_path);
        free(err_path);
        if (rc != STATE_OK) return rc;
    }
    if (ov->auto_restart == 0 || ov->auto_restart == 1) {
        if ((rc = prepare(db, "UPDATE processes SET auto_restart=?2 WHERE id=?1", &st)) != STATE_OK)
            return rc;
        sqlite3_bind_int64(st, 1, id);
        sqlite3_bind_int(st, 2, ov->auto_restart);
        if ((rc = step_done(db, st, NULL)) != STATE_OK) return rc;
    }
    return STATE_OK;
}

state_rc_t state_create (state_db_t *db, const process_config_t *cfg, process_id_t *id) {
    if (cfg == NULL || cfg->command == NULL || cfg->workdir == NULL || cfg->logdir == NULL) {
        set_err(db, "incomplete task configuration");
        return STATE_ERROR;
    }
    state_rc_t rc = begin_immediate(db);
    if (rc != STATE_OK) return rc;

    sqlite3_stmt *st;
    char *out_path = NULL, *err_path = NULL;
    rc = prepare(db,
                 "INSERT INTO processes (command, workdir, stdout_path, stderr_path, auto_restart) "
                 "VALUES (?1, ?2, '', '', ?3)",
                 &st);
    if (rc != STATE_OK) goto fail;
    sqlite3_bind_text(st, 1, cfg->command, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 2, cfg->workdir, -1, SQLITE_TRANSIENT);
    sqlite3_bind_int(st, 3, cfg->auto_restart ? 1 : 0);
    if ((rc = step_done(db, st, NULL)) != STATE_OK) goto fail;

    process_id_t new_id = sqlite3_last_insert_rowid(db->conn);
    if ((rc = build_log_paths(db, cfg->logdir, new_id, &out_path, &err_path)) != STATE_OK)
        goto fail;
    rc = prepare(db, "UPDATE processes SET stdout_path=?2, stderr_path=?3 WHERE id=?1", &st);
    if (rc != STATE_OK) goto fail;
    sqlite3_bind_int64(st, 1, new_id);
    sqlite3_bind_text(st, 2, out_path, -1, SQLITE_TRANSIENT);
    sqlite3_bind_text(st, 3, err_path, -1, SQLITE_TRANSIENT);
    if ((rc = step_done(db, st, NULL)) != STATE_OK) goto fail;
    if ((rc = commit(db)) != STATE_OK) goto fail;

    free(out_path);
    free(err_path);
    *id = new_id;
    return STATE_OK;
fail:
    free(out_path);
    free(err_path);
    rollback(db);
    return rc;
}

typedef struct {
    int64_t generation, request_seq, applied_seq;
    process_status_t status;
    pid_t monitor_pid;
} row_head_t;

static state_rc_t read_head (state_db_t *db, process_id_t id, row_head_t *h) {
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db,
                            "SELECT generation, request_seq, applied_seq, status, monitor_pid "
                            "FROM processes WHERE id=?1",
                            &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    int r = sqlite3_step(st);
    if (r == SQLITE_ROW) {
        h->generation  = sqlite3_column_int64(st, 0);
        h->request_seq = sqlite3_column_int64(st, 1);
        h->applied_seq = sqlite3_column_int64(st, 2);
        h->monitor_pid = (pid_t)col_int_or_zero(st, 4);
        if (status_from_name((const char *)sqlite3_column_text(st, 3), &h->status) != 0) {
            set_err(db, "invalid status in task %lld", (long long)id);
            rc = STATE_ERROR;
        }
    } else if (r == SQLITE_DONE) {
        set_err(db, "task %lld not found", (long long)id);
        rc = STATE_NOT_FOUND;
    } else {
        rc = sql_fail(db, r, "read task");
    }
    sqlite3_finalize(st);
    return rc;
}

static state_rc_t request_common (state_db_t *db, process_id_t id, int64_t generation,
                                  bool desired_running, const process_overrides_t *ov,
                                  int64_t *seq) {
    state_rc_t rc = begin_immediate(db);
    if (rc != STATE_OK) return rc;

    row_head_t h;
    if ((rc = read_head(db, id, &h)) != STATE_OK) goto fail;
    if (h.generation != generation) {
        set_err(db, "task %lld was relaunched (generation %lld, expected %lld)", (long long)id,
                (long long)h.generation, (long long)generation);
        rc = STATE_CONFLICT;
        goto fail;
    }
    if (h.request_seq != h.applied_seq) {
        set_err(db, "task %lld already has a pending request", (long long)id);
        rc = STATE_PENDING;
        goto fail;
    }
    if (h.status != PS_STARTING && h.status != PS_RUNNING && h.status != PS_RESTARTING) {
        set_err(db, "task %lld is %s", (long long)id, process_status_name(h.status));
        rc = STATE_CONFLICT;
        goto fail;
    }
    if ((rc = apply_overrides(db, id, ov)) != STATE_OK) goto fail;

    sqlite3_stmt *st;
    rc = prepare(db,
                 "UPDATE processes SET desired_running=?3, request_seq=request_seq+1, "
                 "request_result=NULL, request_error=NULL, updated_at=unixepoch() "
                 "WHERE id=?1 AND generation=?2 AND request_seq=applied_seq "
                 "AND status IN ('starting','running','restarting')",
                 &st);
    if (rc != STATE_OK) goto fail;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    sqlite3_bind_int(st, 3, desired_running ? 1 : 0);
    int changes = 0;
    if ((rc = step_done(db, st, &changes)) != STATE_OK) goto fail;
    if (changes != 1) {
        set_err(db, "task %lld changed concurrently", (long long)id);
        rc = STATE_CONFLICT;
        goto fail;
    }
    if ((rc = commit(db)) != STATE_OK) return rc;
    *seq = h.request_seq + 1;
    return STATE_OK;
fail:
    rollback(db);
    return rc;
}

state_rc_t state_request_stop (state_db_t *db, process_id_t id, int64_t generation, int64_t *seq) {
    return request_common(db, id, generation, false, NULL, seq);
}

state_rc_t state_request_restart (state_db_t *db, process_id_t id, int64_t generation,
                                  const process_overrides_t *ov, int64_t *seq) {
    return request_common(db, id, generation, true, ov, seq);
}

state_rc_t state_claim_relaunch (state_db_t *db, process_id_t id, int64_t generation,
                                 const process_overrides_t *ov, int64_t *new_generation) {
    state_rc_t rc = begin_immediate(db);
    if (rc != STATE_OK) return rc;

    row_head_t h;
    if ((rc = read_head(db, id, &h)) != STATE_OK) goto fail;
    if (h.generation != generation || !process_status_is_terminal(h.status) ||
        h.monitor_pid != 0 || h.request_seq != h.applied_seq) {
        set_err(db, "task %lld is %s and cannot be relaunched", (long long)id,
                process_status_name(h.status));
        rc = STATE_CONFLICT;
        goto fail;
    }
    if ((rc = apply_overrides(db, id, ov)) != STATE_OK) goto fail;

    sqlite3_stmt *st;
    rc = prepare(db,
                 "UPDATE processes SET generation=generation+1, status='starting', "
                 "desired_running=1, request_result=NULL, request_error=NULL, "
                 "monitor_pid=NULL, monitor_identity=NULL, child_pid=NULL, child_identity=NULL, "
                 "restart_count=restart_count+1, updated_at=unixepoch() "
                 "WHERE id=?1 AND generation=?2 AND status IN ('stopped','exited','failed') "
                 "AND monitor_pid IS NULL",
                 &st);
    if (rc != STATE_OK) goto fail;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    int changes = 0;
    if ((rc = step_done(db, st, &changes)) != STATE_OK) goto fail;
    if (changes != 1) {
        set_err(db, "task %lld changed concurrently", (long long)id);
        rc = STATE_CONFLICT;
        goto fail;
    }
    if ((rc = commit(db)) != STATE_OK) return rc;
    *new_generation = generation + 1;
    return STATE_OK;
fail:
    rollback(db);
    return rc;
}

/* Run a single guarded UPDATE; zero changed rows means the guard failed. */
static state_rc_t guarded_update (state_db_t *db, sqlite3_stmt *st, process_id_t id) {
    int changes   = 0;
    state_rc_t rc = step_done(db, st, &changes);
    if (rc != STATE_OK) return rc;
    if (changes == 0) {
        set_err(db, "task %lld: guarded update did not apply (stale generation or state)",
                (long long)id);
        return STATE_CONFLICT;
    }
    return STATE_OK;
}

state_rc_t state_mark_launch_failed (state_db_t *db, process_id_t id, int64_t generation,
                                     const char *error) {
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db,
                            "UPDATE processes SET status='failed', desired_running=0, "
                            "request_result=CASE WHEN request_seq>applied_seq THEN 'error' "
                            "  ELSE request_result END, "
                            "request_error=CASE WHEN request_seq>applied_seq THEN ?3 "
                            "  ELSE request_error END, "
                            "applied_seq=request_seq, monitor_pid=NULL, monitor_identity=NULL, "
                            "child_pid=NULL, child_identity=NULL, updated_at=unixepoch() "
                            "WHERE id=?1 AND generation=?2 AND status='starting'",
                            &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    bind_text_or_null(st, 3, error);
    return guarded_update(db, st, id);
}

state_rc_t state_mark_lost (state_db_t *db, process_id_t id, int64_t generation,
                            pid_t monitor_pid) {
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db,
                            "UPDATE processes SET status='lost', updated_at=unixepoch() "
                            "WHERE id=?1 AND generation=?2 AND monitor_pid IS ?3 "
                            "AND status IN ('starting','running','restarting','stopping')",
                            &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    bind_pid_or_null(st, 3, monitor_pid);
    return guarded_update(db, st, id);
}

state_rc_t state_delete (state_db_t *db, process_id_t id) {
    state_rc_t rc = begin_immediate(db);
    if (rc != STATE_OK) return rc;
    row_head_t h;
    if ((rc = read_head(db, id, &h)) != STATE_OK) goto fail;
    if (!process_status_is_terminal(h.status) && h.status != PS_LOST) {
        set_err(db, "task %lld is %s; stop it before deleting", (long long)id,
                process_status_name(h.status));
        rc = STATE_CONFLICT;
        goto fail;
    }
    sqlite3_stmt *st;
    if ((rc = prepare(db,
                      "DELETE FROM processes WHERE id=?1 "
                      "AND status IN ('stopped','exited','failed','lost')",
                      &st)) != STATE_OK)
        goto fail;
    sqlite3_bind_int64(st, 1, id);
    if ((rc = guarded_update(db, st, id)) != STATE_OK) goto fail;
    return commit(db);
fail:
    rollback(db);
    return rc;
}

/* ------------------------------------------------------------------------------------------ */
/* Monitor-side transitions                                                                   */
/* ------------------------------------------------------------------------------------------ */

static void bind_wait_status (sqlite3_stmt *st, int code_idx, int sig_idx, const int *ws) {
    sqlite3_bind_null(st, code_idx);
    sqlite3_bind_null(st, sig_idx);
    if (ws == NULL) return;
    if (WIFEXITED(*ws)) sqlite3_bind_int(st, code_idx, WEXITSTATUS(*ws));
    else if (WIFSIGNALED(*ws)) sqlite3_bind_int(st, sig_idx, WTERMSIG(*ws));
}

state_rc_t state_monitor_claim (state_db_t *db, process_id_t id, int64_t generation,
                                pid_t monitor_pid, const char *identity) {
    if (monitor_pid <= 0) {
        set_err(db, "invalid monitor pid");
        return STATE_ERROR;
    }
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db,
                            "UPDATE processes SET monitor_pid=?3, monitor_identity=?4, "
                            "updated_at=unixepoch() "
                            "WHERE id=?1 AND generation=?2 AND status='starting' "
                            "AND monitor_pid IS NULL",
                            &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    sqlite3_bind_int64(st, 3, monitor_pid);
    bind_text_or_null(st, 4, identity);
    return guarded_update(db, st, id);
}

state_rc_t state_monitor_child_started (state_db_t *db, process_id_t id, int64_t generation,
                                        pid_t child_pid, const char *identity, bool respawn,
                                        int64_t ack_seq) {
    if (child_pid <= 0) {
        set_err(db, "invalid child pid");
        return STATE_ERROR;
    }
    sqlite3_stmt *st;
    state_rc_t rc = prepare(
        db,
        "UPDATE processes SET status='running', child_pid=?3, child_identity=?4, "
        "started_at=unixepoch(), exit_code=NULL, exit_signal=NULL, exited_at=NULL, "
        "restart_count=restart_count+?5, "
        "applied_seq=CASE WHEN ?6>0 THEN ?6 ELSE applied_seq END, "
        "request_result=CASE WHEN ?6>0 THEN 'ok' ELSE request_result END, "
        "request_error=CASE WHEN ?6>0 THEN NULL ELSE request_error END, "
        "updated_at=unixepoch() "
        "WHERE id=?1 AND generation=?2 AND status IN ('starting','running','restarting','lost') "
        "AND (?6=0 OR (?6>applied_seq AND ?6<=request_seq))",
        &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    sqlite3_bind_int64(st, 3, child_pid);
    bind_text_or_null(st, 4, identity);
    sqlite3_bind_int(st, 5, respawn ? 1 : 0);
    sqlite3_bind_int64(st, 6, ack_seq);
    return guarded_update(db, st, id);
}

state_rc_t state_monitor_child_exited (state_db_t *db, process_id_t id, int64_t generation,
                                       int wait_status, process_status_t next) {
    if (next != PS_RESTARTING && next != PS_STOPPING) {
        set_err(db, "invalid transition after child exit");
        return STATE_ERROR;
    }
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db,
                            "UPDATE processes SET status=?3, child_pid=NULL, child_identity=NULL, "
                            "exit_code=?4, exit_signal=?5, exited_at=unixepoch(), "
                            "updated_at=unixepoch() "
                            "WHERE id=?1 AND generation=?2 "
                            "AND status IN ('starting','running','restarting','stopping','lost')",
                            &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    sqlite3_bind_text(st, 3, process_status_name(next), -1, SQLITE_STATIC);
    bind_wait_status(st, 4, 5, &wait_status);
    return guarded_update(db, st, id);
}

state_rc_t state_monitor_transition (state_db_t *db, process_id_t id, int64_t generation,
                                     process_status_t status) {
    if (status != PS_STOPPING && status != PS_RESTARTING) {
        set_err(db, "invalid monitor transition");
        return STATE_ERROR;
    }
    sqlite3_stmt *st;
    state_rc_t rc = prepare(db,
                            "UPDATE processes SET status=?3, updated_at=unixepoch() "
                            "WHERE id=?1 AND generation=?2 "
                            "AND status IN ('starting','running','restarting','stopping','lost')",
                            &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    sqlite3_bind_text(st, 3, process_status_name(status), -1, SQLITE_STATIC);
    return guarded_update(db, st, id);
}

state_rc_t state_monitor_finish (state_db_t *db, process_id_t id, int64_t generation,
                                 process_status_t final_status, const int *wait_status,
                                 int64_t ack_seq, bool ack_ok, const char *error) {
    if (!process_status_is_terminal(final_status)) {
        set_err(db, "monitor must finish with a terminal status");
        return STATE_ERROR;
    }
    sqlite3_stmt *st;
    state_rc_t rc = prepare(
        db,
        "UPDATE processes SET status=?3, "
        "desired_running=CASE WHEN ?3='stopped' THEN 0 ELSE desired_running END, "
        "monitor_pid=NULL, monitor_identity=NULL, child_pid=NULL, child_identity=NULL, "
        "exit_code=CASE WHEN ?9 THEN ?4 ELSE exit_code END, "
        "exit_signal=CASE WHEN ?9 THEN ?5 ELSE exit_signal END, "
        "exited_at=CASE WHEN ?9 THEN unixepoch() ELSE exited_at END, "
        /* Resolve every outstanding request: the explicit one with the given outcome, and one
         * committed after the last poll by what the exit means for it (a stop is satisfied, a
         * restart is not). Expressions see the pre-update row. */
        "applied_seq=request_seq, "
        "request_result=CASE WHEN ?6>0 THEN (CASE WHEN ?7 THEN 'ok' ELSE 'error' END) "
        "  WHEN request_seq>applied_seq THEN (CASE WHEN desired_running=0 THEN 'ok' ELSE 'error' END) "
        "  ELSE request_result END, "
        "request_error=CASE WHEN ?6>0 THEN ?8 "
        "  WHEN request_seq>applied_seq AND desired_running=1 "
        "    THEN 'task exited before the restart was applied' "
        "  ELSE request_error END, "
        "updated_at=unixepoch() "
        "WHERE id=?1 AND generation=?2 "
        "AND status IN ('starting','running','restarting','stopping','lost') "
        "AND (?6=0 OR (?6>applied_seq AND ?6<=request_seq))",
        &st);
    if (rc != STATE_OK) return rc;
    sqlite3_bind_int64(st, 1, id);
    sqlite3_bind_int64(st, 2, generation);
    sqlite3_bind_text(st, 3, process_status_name(final_status), -1, SQLITE_STATIC);
    bind_wait_status(st, 4, 5, wait_status);
    sqlite3_bind_int64(st, 6, ack_seq);
    sqlite3_bind_int(st, 7, ack_ok ? 1 : 0);
    bind_text_or_null(st, 8, ack_ok ? NULL : error);
    sqlite3_bind_int(st, 9, wait_status != NULL ? 1 : 0);
    return guarded_update(db, st, id);
}
