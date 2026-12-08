#include "actions/stop.h"
#include "actions/control.h"

#include <stdio.h>

int stop (process_id_t id, bool assume_yes) {
    char path[STATE_PATH_MAX], err[512];
    process_info_t t;
    if (load_task(path, id, true, &t) != 0) return 1;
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
    if (task_busy(&t)) goto out;
    if (!assume_yes && !confirm("Are you sure you want to stop this task?", true)) {
        printf("Task not stopped\n");
        goto out;
    }

    int64_t seq   = 0;
    state_rc_t rc = send_request(path, &t, true, NULL, &seq, err, sizeof(err));
    if (rc == STATE_CONFLICT) {
        /* The task may have finished on its own since we read it: stopping it is then a no-op. */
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
        fprintf(stderr, "error: %s\n", err);
        goto out;
    }

    printf("Stop requested; waiting for the monitor...\n");
    ret = report_wait(wait_for_ack(path, id, t.generation, seq, err, sizeof(err)), "stop", id, err);
    if (ret == 0) printf("Task %lld stopped.\n", (long long)id);
out:
    state_free_process(&t);
    return ret;
}
