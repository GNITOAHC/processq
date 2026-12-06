#pragma once

/*
 * SQLite-backed task registry.
 *
 * The database lives at ${XDG_STATE_HOME:-$HOME/.local/state}/processq/state.db and holds one
 * row per submitted task: its configuration, durable control requests (stop/restart) and the
 * last observed lifecycle state. SQLite is private to state.c; callers only see this API.
 *
 * Connections are short-lived: open, run one operation, close. Never keep a connection open
 * across fork(), sleep, or a user prompt.
 *
 * Every monitor-side write is guarded by (id, generation). The generation is a fencing token:
 * a monitor that no longer owns the current generation cannot overwrite the row.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

typedef int64_t process_id_t;
typedef struct state_db state_db_t;

typedef enum {
    STATE_OK = 0,
    STATE_NOT_FOUND,   /* no row with this ID */
    STATE_CONFLICT,    /* guard failed: stale generation or status does not allow the operation */
    STATE_PENDING,     /* another control request is still pending for this task */
    STATE_BUSY,        /* database locked beyond the busy timeout */
    STATE_UNSUPPORTED, /* database schema is newer than this binary */
    STATE_ERROR,       /* I/O, corruption, permission, allocation or misuse */
} state_rc_t;

typedef enum {
    PS_STARTING,
    PS_RUNNING,
    PS_RESTARTING,
    PS_STOPPING,
    PS_STOPPED,
    PS_EXITED,
    PS_FAILED,
    PS_LOST,
} process_status_t;

typedef enum {
    REQ_RESULT_NONE,
    REQ_RESULT_OK,
    REQ_RESULT_ERROR,
} request_result_t;

typedef enum {
    STATE_ROLE_CLI,     /* long busy timeout (5 s) */
    STATE_ROLE_MONITOR, /* short busy timeout (100 ms); retry on a later poll */
} state_role_t;

/* A task row. All strings are owned by the struct; release with state_free_process(). */
typedef struct {
    process_id_t id;
    char *command;
    char *workdir;
    char *stdout_path;
    char *stderr_path;
    bool auto_restart;
    bool desired_running;
    process_status_t status;
    pid_t monitor_pid; /* 0 when NULL */
    char *monitor_identity;
    pid_t child_pid; /* 0 when NULL */
    char *child_identity;
    int64_t generation;
    int64_t request_seq;
    int64_t applied_seq;
    request_result_t request_result;
    char *request_error;
    int64_t restart_count;
    bool has_exit_code;
    int exit_code;
    bool has_exit_signal;
    int exit_signal;
    int64_t created_at; /* Unix timestamps; 0 when NULL */
    int64_t started_at;
    int64_t exited_at;
    int64_t updated_at;
} process_info_t;

/* Configuration for a new task. logdir must be absolute; log file names are derived from the ID. */
typedef struct {
    const char *command;
    const char *workdir;
    const char *logdir;
    bool auto_restart;
} process_config_t;

/* Optional configuration changes applied with a restart. */
typedef struct {
    const char *logdir; /* NULL: keep current log paths; else new paths in this absolute dir */
    int auto_restart;   /* -1: keep, 0/1: set */
} process_overrides_t;

#define PROCESS_OVERRIDES_NONE ((process_overrides_t) { .logdir = NULL, .auto_restart = -1 })

const char *state_backend_version(void);
const char *state_strerror(state_rc_t rc);
const char *process_status_name(process_status_t status);
bool process_status_is_terminal(process_status_t status); /* stopped, exited, failed */
bool process_status_is_active(process_status_t status);   /* starting .. stopping */

/*
 * Resolve the default database path and create its directory (0700, owner-only, no symlink).
 * Returns STATE_OK or STATE_ERROR; on error a message is written to errbuf.
 */
state_rc_t state_default_path(char *buf, size_t len, char *errbuf, size_t errlen);

/*
 * Open (and on first use, initialize) the database at an absolute path. On failure *db may still
 * be set so state_errmsg() can be read; always call state_close().
 */
state_rc_t state_open(state_db_t **db, const char *path, state_role_t role);
void state_close(state_db_t *db);
const char *state_errmsg(const state_db_t *db); /* message for the last failure on this handle */

/* ---- Queries and CLI-side requests ---- */

state_rc_t state_create(state_db_t *db, const process_config_t *cfg, process_id_t *id);
state_rc_t state_get(state_db_t *db, process_id_t id, process_info_t *out);
state_rc_t state_list(state_db_t *db, bool include_inactive, process_info_t **out, size_t *count);

/* Durable stop request for an active task. *seq receives the request sequence to wait for. */
state_rc_t state_request_stop(state_db_t *db, process_id_t id, int64_t generation, int64_t *seq);

/* Durable restart request for an active task, executed by its existing monitor. */
state_rc_t state_request_restart(state_db_t *db, process_id_t id, int64_t generation,
                                 const process_overrides_t *ov, int64_t *seq);

/*
 * Claim a new generation for a terminal task (stopped/exited/failed, no monitor) so a new
 * monitor can be launched for the same ID. *new_generation receives the claimed generation.
 */
state_rc_t state_claim_relaunch(state_db_t *db, process_id_t id, int64_t generation,
                                const process_overrides_t *ov, int64_t *new_generation);

/* Record that launching a monitor failed before it claimed the task (status starting -> failed). */
state_rc_t state_mark_launch_failed(state_db_t *db, process_id_t id, int64_t generation,
                                    const char *error);

/*
 * Mark an active task lost because its recorded monitor (monitor_pid, 0 = none) is gone or no
 * longer matches. Guarded so it only applies to that exact generation and monitor.
 */
state_rc_t state_mark_lost(state_db_t *db, process_id_t id, int64_t generation, pid_t monitor_pid);

/* Delete a terminal or lost task record. */
state_rc_t state_delete(state_db_t *db, process_id_t id);

/* ---- Monitor-side transitions (all guarded by id + generation) ---- */

/* starting, unclaimed -> publish monitor PID and identity. */
state_rc_t state_monitor_claim(state_db_t *db, process_id_t id, int64_t generation,
                               pid_t monitor_pid, const char *identity);

/*
 * A child was spawned and exec'd. respawn increments restart_count. ack_seq > 0 also
 * acknowledges that request as successful in the same transaction.
 */
state_rc_t state_monitor_child_started(state_db_t *db, process_id_t id, int64_t generation,
                                       pid_t child_pid, const char *identity, bool respawn,
                                       int64_t ack_seq);

/* The child was reaped and the monitor will keep running (next: restarting). */
state_rc_t state_monitor_child_exited(state_db_t *db, process_id_t id, int64_t generation,
                                      int wait_status, process_status_t next);

/* Mark an in-progress transition (stopping or restarting) while the child is terminating. */
state_rc_t state_monitor_transition(state_db_t *db, process_id_t id, int64_t generation,
                                    process_status_t status);

/*
 * The monitor is exiting: record a terminal status (stopped/exited/failed), clear runtime
 * identity, optionally record the last wait status and acknowledge ack_seq (> 0) with the given
 * outcome. error may be NULL.
 */
state_rc_t state_monitor_finish(state_db_t *db, process_id_t id, int64_t generation,
                                process_status_t final_status, const int *wait_status,
                                int64_t ack_seq, bool ack_ok, const char *error);

void state_free_process(process_info_t *info);
void state_free_list(process_info_t *items, size_t count);
