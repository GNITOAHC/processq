#pragma once

#include "core/state.h"

/*
 * Conservative reconciliation of one task row.
 *
 * An active task whose recorded monitor is gone, or whose PID now belongs to a different process
 * (start time or boot identity changed), is marked 'lost'. So is a task that has been 'starting'
 * without any monitor for longer than the startup grace period. Nothing is ever signaled and
 * nothing is restarted. When the monitor identity cannot be determined, the row is left alone.
 *
 * Updates t in place (re-reading it if the row changed concurrently).
 */
void reconcile_task(const char *state_path, process_info_t *t);

/* Describe whether a lost task's recorded child still appears to be running. */
const char *child_liveness(const process_info_t *t);
