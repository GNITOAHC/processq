#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/state.h"

/* subp_t: submit() parameters */
typedef struct {
    const char *cmd;
    const char *logdir;  /* NULL: current directory; relative paths are resolved against it */
    const char *workdir; /* NULL: current directory */
    bool restart;
} subp_t;

/* Record a new task and start its monitor. Returns 0 and sets *id on success, -1 on failure. */
int submit(subp_t p, process_id_t *id);

/*
 * Start a monitor for a task row already in 'starting' state at the given generation (new
 * submission or a claimed relaunch). On failure the row is marked failed. Returns 0 or -1.
 */
int launch_monitor(const char *state_path, const process_info_t *task, int64_t generation,
                   char *errbuf, size_t errlen);

/* Resolve a possibly relative directory against the cwd and create it. Caller frees. */
char *prepare_logdir(const char *logdir);
