#include "actions/stop.h"
#include "actions/control.h"
#include "actions/reconcile.h"

#include <stdio.h>

static void print_task (const char *verb, const process_info_t *t) {
    printf("%s: [%lld] %s, CMD: %s\n", verb, (long long)t->id, process_status_name(t->status),
           t->command);
}

int stop (process_id_t id, bool assume_yes) {
    char path[4096], err[512];
    if (state_path_or_report(path, sizeof(path)) != 0) return 1;

    process_info_t t;
    if (fetch_task(path, id, &t) != STATE_OK) return 1;
    reconcile_task(path, &t);
    print_task("STOPPING", &t);

    int ret = 1;
    if (process_status_is_terminal(t.status)) {
        printf("Task %lld is already %s.\n", (long long)id, process_status_name(t.status));
        ret = 0;
        goto out;
    }
    if (t.status == PS_LOST) {
        fprintf(stderr,
                "error: task %lld is lost: its monitor is gone, so it cannot be stopped through "
                "processq.\nThe command may still be running; check for it manually "
                "(e.g. ps) before deleting the record with 'queue delete %lld'.\n",
                (long long)id, (long long)id);
        goto out;
    }
    if (t.request_seq != t.applied_seq || t.status == PS_STOPPING) {
        fprintf(stderr, "error: task %lld is busy with another request; try again shortly\n",
                (long long)id);
        goto out;
    }
    if (!assume_yes && !confirm("Are you sure you want to stop this task?", true)) {
        printf("Task not stopped\n");
        goto out;
    }

    int64_t seq    = 0;
    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, path, STATE_ROLE_CLI);
    if (rc == STATE_OK) rc = state_request_stop(db, id, t.generation, &seq);
    if (rc != STATE_OK) snprintf(err, sizeof(err), "%s", state_errmsg(db));
    state_close(db);
    if (rc == STATE_CONFLICT) {
        process_info_t now;
        if (fetch_task(path, id, &now) == STATE_OK && process_status_is_terminal(now.status) &&
            now.generation == t.generation) {
            printf("Task %lld is already %s.\n", (long long)id, process_status_name(now.status));
            state_free_process(&now);
            ret = 0;
            goto out;
        }
        state_free_process(&now);
    }
    if (rc != STATE_OK) {
        fprintf(stderr, "error: %s\n", rc == STATE_PENDING ? state_strerror(rc) : err);
        goto out;
    }

    printf("Stop requested; waiting for the monitor...\n");
    switch (wait_for_ack(path, id, t.generation, seq, err, sizeof(err))) {
    case WAIT_OK:
        printf("Task %lld stopped.\n", (long long)id);
        ret = 0;
        break;
    case WAIT_FAILED:
        fprintf(stderr, "error: stop failed: %s\n", err[0] ? err : "unknown error");
        break;
    case WAIT_SUPERSEDED:
        fprintf(stderr, "error: the stop result is no longer available (superseded by a later "
                        "request); check 'queue list --id %lld'\n",
                (long long)id);
        ret = 2;
        break;
    case WAIT_RELAUNCHED:
        fprintf(stderr, "error: task %lld was relaunched while waiting\n", (long long)id);
        ret = 2;
        break;
    case WAIT_GONE:
        fprintf(stderr, "error: task %lld was deleted while waiting\n", (long long)id);
        ret = 2;
        break;
    case WAIT_LOST:
        fprintf(stderr, "error: task %lld is lost: its monitor is gone and cannot confirm the "
                        "stop. The command may still be running.\n",
                (long long)id);
        break;
    case WAIT_TIMEOUT:
        fprintf(stderr,
                "error: timed out waiting for the monitor. The stop request remains pending; "
                "the outcome is unknown.\n");
        ret = 2;
        break;
    }
out:
    state_free_process(&t);
    return ret;
}
