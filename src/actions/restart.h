#pragma once

#include <stdbool.h>

#include "core/state.h"

/*
 * Restart a task by ID. An active task is restarted by its own monitor (same ID, no second
 * monitor); a stopped/exited/failed task is relaunched under a new generation.
 * Returns 0 (success), 1 (error/refused) or 2 (outcome unknown).
 */
int restart(process_id_t id, const char *logdir, int auto_restart, bool assume_yes);
