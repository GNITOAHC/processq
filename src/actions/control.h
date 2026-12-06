#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "core/state.h"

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

/* Poll the row until request `seq` of `generation` is acknowledged or the deadline passes. */
wait_rc_t wait_for_ack(const char *state_path, process_id_t id, int64_t generation, int64_t seq,
                       char *errbuf, size_t errlen);

/* Ask a yes/no question on stdin; EOF counts as "no". */
bool confirm(const char *question, bool default_yes);

/* Resolve the default state path, printing an error on failure. Returns 0 or -1. */
int state_path_or_report(char *buf, size_t len);

/* Open the database, fetch one task, close. Prints errors. Returns the state_rc_t. */
state_rc_t fetch_task(const char *state_path, process_id_t id, process_info_t *out);
