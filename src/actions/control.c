#include "actions/control.h"
#include "actions/reconcile.h"
#include "globals.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

static int64_t now_ms (void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void sleep_ms (int64_t ms) {
    struct timespec ts = { .tv_sec = ms / 1000, .tv_nsec = (ms % 1000) * 1000000 };
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {}
}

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
