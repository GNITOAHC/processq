#include "actions/control.h"
#include "actions/reconcile.h"
#include "core/util.h"
#include "globals.h"

#include <stdio.h>
#include <string.h>

int state_path_or_report (char *buf, size_t len) {
    char err[512];
    if (state_default_path(buf, len, err, sizeof(err)) != STATE_OK) {
        fprintf(stderr, "error: %s\n", err);
        return -1;
    }
    return 0;
}

state_rc_t fetch_task (const char *state_path, process_id_t id, process_info_t *out) {
    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, state_path, STATE_ROLE_CLI);
    if (rc == STATE_OK) rc = state_get(db, id, out);
    if (rc == STATE_NOT_FOUND) fprintf(stderr, "error: no task with ID %lld\n", (long long)id);
    else if (rc != STATE_OK) fprintf(stderr, "error: %s\n", state_errmsg(db));
    state_close(db);
    return rc;
}

int load_task (char *path, process_id_t id, bool reconcile, process_info_t *out) {
    if (state_path_or_report(path, STATE_PATH_MAX) != 0) return -1;
    if (fetch_task(path, id, out) != STATE_OK) return -1;
    if (reconcile) reconcile_task(path, out);
    return 0;
}

void print_task (const char *verb, const process_info_t *t) {
    printf("%s: [%lld] %s, CMD: %s\n", verb, (long long)t->id, process_status_name(t->status),
           t->command);
}

bool task_busy (const process_info_t *t) {
    if (t->request_seq == t->applied_seq && t->status != PS_STOPPING) return false;
    fprintf(stderr, "error: task %lld is busy with another request; try again shortly\n",
            (long long)t->id);
    return true;
}

state_rc_t send_request (const char *state_path, const process_info_t *t, bool stop,
                         const process_overrides_t *ov, int64_t *seq, char *errbuf,
                         size_t errlen) {
    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, state_path, STATE_ROLE_CLI);
    if (rc == STATE_OK)
        rc = stop ? state_request_stop(db, t->id, t->generation, seq)
                  : state_request_restart(db, t->id, t->generation, ov, seq);
    if (rc != STATE_OK)
        snprintf(errbuf, errlen, "%s", rc == STATE_PENDING ? state_strerror(rc) : state_errmsg(db));
    state_close(db);
    return rc;
}

int report_wait (wait_rc_t rc, const char *verb, process_id_t id, const char *err) {
    long long n = (long long)id;
    switch (rc) {
    case WAIT_OK: return 0;
    case WAIT_FAILED:
        fprintf(stderr, "error: %s failed: %s\n", verb, err[0] ? err : "unknown error");
        return 1;
    case WAIT_SUPERSEDED:
        fprintf(stderr, "error: the %s result is no longer available (superseded by a later "
                        "request); check 'queue list --id %lld'\n",
                verb, n);
        return 2;
    case WAIT_RELAUNCHED: fprintf(stderr, "error: task %lld was relaunched while waiting\n", n); return 2;
    case WAIT_GONE: fprintf(stderr, "error: task %lld was deleted while waiting\n", n); return 2;
    case WAIT_LOST:
        fprintf(stderr, "error: task %lld is lost: its monitor is gone and cannot confirm the %s. "
                        "The command may still be running.\n",
                n, verb);
        return 1;
    case WAIT_TIMEOUT:
        fprintf(stderr, "error: timed out waiting for the monitor. The %s request remains pending; "
                        "the outcome is unknown.\n",
                verb);
        return 2;
    }
    return 1;
}

bool confirm (const char *question, bool default_yes) {
    printf("%s %s ", question, default_yes ? "[Y/n]" : "[y/N]");
    fflush(stdout);
    char line[64];
    if (fgets(line, sizeof(line), stdin) == NULL) {
        printf("\n");
        return false;
    }
    if (line[0] == '\n') return default_yes;
    return line[0] == 'y' || line[0] == 'Y';
}

wait_rc_t wait_for_ack (const char *state_path, process_id_t id, int64_t generation, int64_t seq,
                        char *errbuf, size_t errlen) {
    int64_t deadline = now_ms() + CLI_ACK_TIMEOUT_MS;
    errbuf[0]        = '\0';
    for (;;) {
        state_db_t *db = NULL;
        process_info_t p;
        state_rc_t rc = state_open(&db, state_path, STATE_ROLE_CLI);
        if (rc == STATE_OK) rc = state_get(db, id, &p);
        if (rc != STATE_OK && rc != STATE_NOT_FOUND)
            snprintf(errbuf, errlen, "%s", state_errmsg(db)); /* transient: keep waiting */
        state_close(db);

        if (rc == STATE_NOT_FOUND) return WAIT_GONE;
        if (rc == STATE_OK) {
            if (p.generation == generation && p.applied_seq < seq) reconcile_task(state_path, &p);
            wait_rc_t out = WAIT_TIMEOUT;
            bool done     = true;
            if (p.generation != generation) out = WAIT_RELAUNCHED;
            else if (p.applied_seq > seq) out = WAIT_SUPERSEDED;
            else if (p.applied_seq == seq) {
                out = p.request_result == REQ_RESULT_ERROR ? WAIT_FAILED : WAIT_OK;
                if (p.request_error) snprintf(errbuf, errlen, "%s", p.request_error);
            } else if (p.status == PS_LOST) out = WAIT_LOST;
            else done = false;
            state_free_process(&p);
            if (done) return out;
        }
        if (now_ms() >= deadline) return WAIT_TIMEOUT;
        sleep_ms(CLI_ACK_POLL_MS);
    }
}
