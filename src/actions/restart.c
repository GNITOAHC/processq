#include "actions/restart.h"
#include "actions/control.h"
#include "actions/reconcile.h"
#include "actions/submit.h"

#include <stdio.h>
#include <stdlib.h>

static int restart_active (const char *path, const process_info_t *t,
                           const process_overrides_t *ov) {
    char err[512];
    int64_t seq    = 0;
    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, path, STATE_ROLE_CLI);
    if (rc == STATE_OK) rc = state_request_restart(db, t->id, t->generation, ov, &seq);
    if (rc != STATE_OK) snprintf(err, sizeof(err), "%s", state_errmsg(db));
    state_close(db);
    if (rc != STATE_OK) {
        fprintf(stderr, "error: %s\n", rc == STATE_PENDING ? state_strerror(rc) : err);
        return 1;
    }

    printf("Restart requested; waiting for the monitor...\n");
    switch (wait_for_ack(path, t->id, t->generation, seq, err, sizeof(err))) {
    case WAIT_OK: {
        process_info_t now;
        if (fetch_task(path, t->id, &now) == STATE_OK) {
            printf("Task %lld restarted (pid %d).\n", (long long)t->id, (int)now.child_pid);
            state_free_process(&now);
        }
        return 0;
    }
    case WAIT_FAILED:
        fprintf(stderr, "error: restart failed: %s\n", err[0] ? err : "unknown error");
        return 1;
    case WAIT_SUPERSEDED:
        fprintf(stderr, "error: the restart result is no longer available (superseded by a later "
                        "request)\n");
        return 2;
    case WAIT_RELAUNCHED:
        fprintf(stderr, "error: task %lld was relaunched while waiting\n", (long long)t->id);
        return 2;
    case WAIT_GONE:
        fprintf(stderr, "error: task %lld was deleted while waiting\n", (long long)t->id);
        return 2;
    case WAIT_LOST:
        fprintf(stderr, "error: task %lld is lost: its monitor is gone and cannot restart it\n",
                (long long)t->id);
        return 1;
    case WAIT_TIMEOUT:
        fprintf(stderr, "error: timed out waiting for the monitor. The restart request remains "
                        "pending; the outcome is unknown.\n");
        return 2;
    }
    return 1;
}

static int relaunch (const char *path, const process_info_t *t, const process_overrides_t *ov) {
    char err[512];
    int64_t gen    = 0;
    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, path, STATE_ROLE_CLI);
    if (rc == STATE_OK) rc = state_claim_relaunch(db, t->id, t->generation, ov, &gen);
    if (rc != STATE_OK) fprintf(stderr, "error: %s\n", state_errmsg(db));
    state_close(db);
    if (rc != STATE_OK) return 1;

    process_info_t now;
    if (fetch_task(path, t->id, &now) != STATE_OK) return 1;
    printf("OUT: %s\nERR: %s\n", now.stdout_path, now.stderr_path);
    int ret = launch_monitor(path, &now, gen, err, sizeof(err));
    if (ret == 0) printf("Task %lld relaunched.\n", (long long)t->id);
    else fprintf(stderr, "error: task %lld failed to start: %s\n", (long long)t->id, err);
    state_free_process(&now);
    return ret == 0 ? 0 : 1;
}

int restart (process_id_t id, const char *logdir, int auto_restart, bool assume_yes) {
    char path[4096];
    if (state_path_or_report(path, sizeof(path)) != 0) return 1;

    process_info_t t;
    if (fetch_task(path, id, &t) != STATE_OK) return 1;
    reconcile_task(path, &t);
    printf("RESTARTING: [%lld] %s, CMD: %s\n", (long long)t.id, process_status_name(t.status),
           t.command);

    int ret       = 1;
    char *abs_dir = NULL;
    if (t.status == PS_LOST) {
        fprintf(stderr,
                "error: task %lld is lost: its monitor is gone and the command may still be "
                "running.\nVerify and clean it up manually, then 'queue delete %lld' and submit "
                "it again.\n",
                (long long)id, (long long)id);
        goto out;
    }
    if (t.status == PS_STOPPING || t.request_seq != t.applied_seq) {
        fprintf(stderr, "error: task %lld is busy with another request; try again shortly\n",
                (long long)id);
        goto out;
    }
    if (!assume_yes && !confirm("Are you sure you want to restart this task?", false)) {
        printf("Task not restarted\n");
        goto out;
    }
    if (logdir != NULL && (abs_dir = prepare_logdir(logdir)) == NULL) goto out;

    process_overrides_t ov = { .logdir = abs_dir, .auto_restart = auto_restart };
    ret = process_status_is_terminal(t.status) ? relaunch(path, &t, &ov)
                                               : restart_active(path, &t, &ov);
out:
    free(abs_dir);
    state_free_process(&t);
    return ret;
}
