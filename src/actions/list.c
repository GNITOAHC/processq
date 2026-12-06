#include "actions/list.h"
#include "actions/control.h"
#include "actions/reconcile.h"

#include <stdio.h>
#include <string.h>
#include <time.h>

/* First line of the command, truncated for the table. */
static void short_command (const char *cmd, char *buf, size_t len) {
    size_t n     = strcspn(cmd, "\n");
    bool more    = cmd[n] != '\0';
    size_t limit = len - 4;
    if (n > limit) {
        n    = limit;
        more = true;
    }
    memcpy(buf, cmd, n);
    strcpy(buf + n, more ? "..." : "");
}

int list (bool all) {
    char path[4096];
    if (state_path_or_report(path, sizeof(path)) != 0) return 1;

    process_info_t *items = NULL;
    size_t count          = 0;
    state_db_t *db        = NULL;
    state_rc_t rc         = state_open(&db, path, STATE_ROLE_CLI);
    if (rc == STATE_OK) rc = state_list(db, all, &items, &count);
    if (rc != STATE_OK) fprintf(stderr, "error: %s\n", state_errmsg(db));
    state_close(db);
    if (rc != STATE_OK) return 1;

    if (count == 0) {
        printf(all ? "No tasks.\n" : "No active tasks. Use --all to include finished tasks.\n");
        return 0;
    }
    size_t lost = 0;
    for (size_t i = 0; i < count; ++i) {
        reconcile_task(path, &items[i]);
        if (items[i].status == PS_LOST) ++lost;
    }

    printf("%-6s %-11s %-8s %-8s %s\n", "ID", "STATUS", "RESTARTS", "PID", "COMMAND");
    for (size_t i = 0; i < count; ++i) {
        const process_info_t *t = &items[i];
        char pid[16], cmd[64];
        if (t->child_pid > 0) snprintf(pid, sizeof(pid), "%d", (int)t->child_pid);
        else snprintf(pid, sizeof(pid), "-");
        short_command(t->command, cmd, sizeof(cmd));
        printf("%-6lld %-11s %-8lld %-8s %s\n", (long long)t->id, process_status_name(t->status),
               (long long)t->restart_count, pid, cmd);
    }
    state_free_list(items, count);
    if (lost > 0)
        fprintf(stderr,
                "\nwarning: %zu task(s) lost their monitor; their commands may still be running.\n"
                "Inspect with 'queue list --id <id>', clean up manually, then 'queue delete <id>'.\n",
                lost);
    return 0;
}

static void print_time (const char *label, int64_t ts) {
    if (ts <= 0) {
        printf("%-18s -\n", label);
        return;
    }
    time_t t = (time_t)ts;
    struct tm tm;
    char buf[64];
    localtime_r(&t, &tm);
    strftime(buf, sizeof(buf), "%Y-%m-%d %H:%M:%S", &tm);
    printf("%-18s %s\n", label, buf);
}

int list_by_id (process_id_t id) {
    char path[4096];
    if (state_path_or_report(path, sizeof(path)) != 0) return 1;
    process_info_t t;
    if (fetch_task(path, id, &t) != STATE_OK) return 1;
    reconcile_task(path, &t);

    printf("%-18s %lld\n", "ID:", (long long)t.id);
    printf("%-18s %s\n", "Status:", process_status_name(t.status));
    printf("%-18s %s\n", "Command:", t.command);
    printf("%-18s %s\n", "Working directory:", t.workdir);
    printf("%-18s %s\n", "Stdout:", t.stdout_path);
    printf("%-18s %s\n", "Stderr:", t.stderr_path);
    printf("%-18s %s\n", "Auto restart:", t.auto_restart ? "yes" : "no");
    printf("%-18s %lld\n", "Restarts:", (long long)t.restart_count);
    printf("%-18s %lld\n", "Generation:", (long long)t.generation);
    if (t.monitor_pid > 0) printf("%-18s %d\n", "Monitor PID:", (int)t.monitor_pid);
    else printf("%-18s -\n", "Monitor PID:");
    if (t.child_pid > 0 && t.status == PS_LOST)
        printf("%-18s %d (unverified: %s)\n", "Child PID:", (int)t.child_pid, child_liveness(&t));
    else if (t.child_pid > 0) printf("%-18s %d\n", "Child PID:", (int)t.child_pid);
    else printf("%-18s -\n", "Child PID:");
    if (t.has_exit_code) printf("%-18s exit code %d\n", "Last exit:", t.exit_code);
    else if (t.has_exit_signal) printf("%-18s signal %d\n", "Last exit:", t.exit_signal);
    else printf("%-18s -\n", "Last exit:");
    if (t.request_seq > t.applied_seq)
        printf("%-18s pending (%s)\n", "Request:", t.desired_running ? "restart" : "stop");
    else if (t.request_result == REQ_RESULT_ERROR)
        printf("%-18s error: %s\n", "Last request:", t.request_error ? t.request_error : "?");
    else if (t.request_result == REQ_RESULT_OK) printf("%-18s ok\n", "Last request:");
    print_time("Created:", t.created_at);
    print_time("Started:", t.started_at);
    print_time("Exited:", t.exited_at);
    print_time("Updated:", t.updated_at);
    state_free_process(&t);
    return 0;
}
