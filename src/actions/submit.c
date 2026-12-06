#include "actions/submit.h"
#include "actions/control.h"
#include "core/daemonize.h"
#include "core/util.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

char *prepare_logdir (const char *logdir) {
    char *abs = NULL;
    if (logdir != NULL && logdir[0] == '/') {
        abs = strdup(logdir);
    } else {
        char *cwd = getcwd(NULL, 0);
        if (cwd == NULL) {
            perror("getcwd");
            return NULL;
        }
        if (logdir == NULL || logdir[0] == '\0') {
            abs = cwd;
            cwd = NULL;
        } else {
            size_t len = strlen(cwd) + strlen(logdir) + 2;
            abs        = malloc(len);
            if (abs) snprintf(abs, len, "%s/%s", cwd, logdir);
        }
        free(cwd);
    }
    if (abs == NULL) {
        perror("malloc");
        return NULL;
    }
    if (mkdir_p(abs, 0755) != 0) {
        fprintf(stderr, "error: cannot create log directory %s: %s\n", abs, strerror(errno));
        free(abs);
        return NULL;
    }
    return abs;
}

int launch_monitor (const char *state_path, const process_info_t *task, int64_t generation,
                    char *errbuf, size_t errlen) {
    daemonize_args_t args = {
        .state_path   = state_path,
        .id           = task->id,
        .generation   = generation,
        .command      = task->command,
        .workdir      = task->workdir,
        .stdout_path  = task->stdout_path,
        .stderr_path  = task->stderr_path,
        .auto_restart = task->auto_restart,
    };
    if (daemonize(&args, errbuf, errlen) == 0) return 0;

    /* If the monitor never claimed the row, record the failure here. A monitor that did claim it
     * has already recorded its own outcome, so a conflict is expected and harmless. */
    state_db_t *db = NULL;
    if (state_open(&db, state_path, STATE_ROLE_CLI) == STATE_OK)
        state_mark_launch_failed(db, task->id, generation, errbuf);
    state_close(db);
    return -1;
}

int submit (subp_t p, process_id_t *id) {
    char path[STATE_PATH_MAX], err[512];
    if (state_default_path(path, sizeof(path), err, sizeof(err)) != STATE_OK) {
        fprintf(stderr, "error: %s\n", err);
        return -1;
    }

    char *workdir = p.workdir ? strdup(p.workdir) : getcwd(NULL, 0);
    char *logdir  = prepare_logdir(p.logdir);
    if (workdir == NULL || logdir == NULL) {
        if (workdir == NULL) perror("getcwd");
        free(workdir);
        free(logdir);
        return -1;
    }

    process_config_t cfg = {
        .command      = p.cmd,
        .workdir      = workdir,
        .logdir       = logdir,
        .auto_restart = p.restart,
    };
    process_info_t task;
    state_db_t *db = NULL;
    state_rc_t rc  = state_open(&db, path, STATE_ROLE_CLI);
    if (rc == STATE_OK) rc = state_create(db, &cfg, id);
    if (rc == STATE_OK) rc = state_get(db, *id, &task);
    if (rc != STATE_OK) fprintf(stderr, "error: %s\n", state_errmsg(db));
    state_close(db); /* never fork with an open connection */
    free(workdir);
    free(logdir);
    if (rc != STATE_OK) return -1;

    printf("ID:  %lld\n", (long long)task.id);
    printf("OUT: %s\n", task.stdout_path);
    printf("ERR: %s\n", task.stderr_path);

    int ret = launch_monitor(path, &task, task.generation, err, sizeof(err));
    if (ret != 0) fprintf(stderr, "error: task %lld failed to start: %s\n", (long long)task.id, err);
    state_free_process(&task);
    return ret;
}
