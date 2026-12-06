#include "actions/delete.h"
#include "actions/control.h"
#include "actions/reconcile.h"

#include <stdio.h>

int delete_task (process_id_t id, bool assume_yes) {
    char path[4096];
    if (state_path_or_report(path, sizeof(path)) != 0) return 1;
    process_info_t t;
    if (fetch_task(path, id, &t) != STATE_OK) return 1;
    reconcile_task(path, &t);
    printf("DELETING: [%lld] %s, CMD: %s\n", (long long)t.id, process_status_name(t.status),
           t.command);

    int ret = 1;
    if (!process_status_is_terminal(t.status) && t.status != PS_LOST) {
        fprintf(stderr, "error: task %lld is %s; stop it first\n", (long long)id,
                process_status_name(t.status));
        goto out;
    }
    if (t.status == PS_LOST) {
        fprintf(stderr, "warning: the monitor of task %lld is gone.", (long long)id);
        if (t.child_pid > 0)
            fprintf(stderr, " Its last child PID was %d (%s).", (int)t.child_pid, child_liveness(&t));
        fprintf(stderr, "\nprocessq will not signal it; make sure it is cleaned up yourself.\n");
    }
    if (!assume_yes && !confirm("Delete this task record?", false)) {
        printf("Task not deleted\n");
        goto out;
    }

    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, path, STATE_ROLE_CLI);
    if (rc == STATE_OK) rc = state_delete(db, id);
    if (rc == STATE_OK) printf("Task %lld deleted. Its log files were kept.\n", (long long)id);
    else fprintf(stderr, "error: %s\n", state_errmsg(db));
    state_close(db);
    ret = rc == STATE_OK ? 0 : 1;
out:
    state_free_process(&t);
    return ret;
}
