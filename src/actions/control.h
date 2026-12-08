#pragma once

/* Helpers shared by the CLI actions: loading tasks, prompting, and request/acknowledgement. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/state.h"

#define STATE_PATH_MAX 4096

/* Outcome of waiting for a monitor to acknowledge a request. */
typedef enum {
    WAIT_OK,         /* request completed successfully */
    WAIT_FAILED,     /* monitor reported an error (message in errbuf) */
    WAIT_SUPERSEDED, /* a later request replaced the result before we read it */
    WAIT_RELAUNCHED, /* task generation changed while waiting */
    WAIT_GONE,       /* task record deleted while waiting */
    WAIT_LOST,       /* the monitor is gone; the request cannot complete */
    WAIT_TIMEOUT,    /* no acknowledgement in time: outcome unknown, request still pending */
} wait_rc_t;

/* Resolve the default state path, printing an error on failure. Returns 0 or -1. */
int state_path_or_report(char *buf, size_t len);

/* Open the database, fetch one task, close. Prints errors. Returns the state_rc_t. */
state_rc_t fetch_task(const char *state_path, process_id_t id, process_info_t *out);

/*
 * Resolve the state path into path (STATE_PATH_MAX bytes) and fetch a task, reconciling it
 * (lost-monitor detection) when asked. Prints errors. Returns 0, or -1 with nothing to free.
 */
int load_task(char *path, process_id_t id, bool reconcile, process_info_t *out);

/* Print the "VERB: [id] status, CMD: command" header shown before acting on a task. */
void print_task(const char *verb, const process_info_t *t);

/* Ask a yes/no question on stdin; EOF counts as "no". */
bool confirm(const char *question, bool default_yes);

/* True, after printing an error, when the task has a pending request or a stop in progress. */
bool task_busy(const process_info_t *t);

/*
 * Commit a durable stop or restart request (ov only applies to restart) for t's generation.
 * On failure errbuf holds a printable reason.
 */
state_rc_t send_request(const char *state_path, const process_info_t *t, bool stop,
                        const process_overrides_t *ov, int64_t *seq, char *errbuf, size_t errlen);

/* Poll the row until request `seq` of `generation` is acknowledged or the deadline passes. */
wait_rc_t wait_for_ack(const char *state_path, process_id_t id, int64_t generation, int64_t seq,
                       char *errbuf, size_t errlen);

/*
 * Print the outcome of a wait that did not succeed ("stop"/"restart" as verb) and return the exit
 * code: 1 for a definite failure, 2 when the outcome is unknown. Returns 0 for WAIT_OK.
 */
int report_wait(wait_rc_t rc, const char *verb, process_id_t id, const char *err);
