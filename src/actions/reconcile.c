#include "actions/reconcile.h"
#include "core/procid.h"

#include <time.h>

#define STARTUP_GRACE_S 30 /* a 'starting' row without a monitor is not lost before this */

static bool monitor_is_gone (const process_info_t *t) {
    if (t->monitor_pid > 0) return procid_check(t->monitor_pid, t->monitor_identity) == PROCID_MISMATCH;
    /* No monitor recorded: only a launch that never claimed the row, after the grace period. */
    return t->status == PS_STARTING && t->updated_at > 0 &&
           (int64_t)time(NULL) - t->updated_at > STARTUP_GRACE_S;
}

void reconcile_task (const char *state_path, process_info_t *t) {
    if (!process_status_is_active(t->status) || !monitor_is_gone(t)) return;

    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, state_path, STATE_ROLE_CLI);
    if (rc == STATE_OK) rc = state_mark_lost(db, t->id, t->generation, t->monitor_pid);
    if (rc == STATE_OK) {
        t->status = PS_LOST;
    } else if (rc == STATE_CONFLICT) {
        /* The row moved on (e.g. the monitor finished normally): show the fresh state. */
        process_info_t fresh;
        if (state_get(db, t->id, &fresh) == STATE_OK) {
            state_free_process(t);
            *t = fresh;
        }
    }
    state_close(db);
}

const char *child_liveness (const process_info_t *t) {
    if (t->child_pid <= 0) return "none recorded";
    switch (procid_check(t->child_pid, t->child_identity)) {
    case PROCID_MATCH: return "appears to still be running";
    case PROCID_MISMATCH: return "no longer running (or PID reused)";
    default: return "unknown";
    }
}
