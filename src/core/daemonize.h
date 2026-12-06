#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/state.h"

/* Everything a monitor needs; copied into the monitor by fork(). */
typedef struct {
    const char *state_path; /* absolute database path, resolved before daemonizing */
    process_id_t id;
    int64_t generation; /* ownership epoch the monitor claims */
    const char *command;
    const char *workdir;
    const char *stdout_path;
    const char *stderr_path;
    bool auto_restart;
} daemonize_args_t;

/*
 * Start an independent monitor for an already-recorded task (status 'starting').
 *
 * The monitor detaches (double fork + setsid), claims the task row for args->generation, spawns
 * the child in its own process group and records it. This call returns only after that startup
 * acknowledgement: 0 on success, -1 on failure with a message in errbuf. It is not application
 * readiness: the command may still exit immediately after a successful exec.
 *
 * The caller must not hold an open state connection: the process forks.
 */
int daemonize(const daemonize_args_t *args, char *errbuf, size_t errlen);
