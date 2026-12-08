#pragma once

/*
 * Kernel-derived process identity: boot identity plus process start time.
 *
 * Used to detect that a recorded monitor is gone or that its PID now belongs to a different
 * process. Identity checks are diagnostics, not a guarantee against PID reuse races: processq
 * never signals a PID read from persistent storage.
 */

#include <stddef.h>
#include <sys/types.h>

typedef enum {
    PROCID_OK,    /* identity written to buf */
    PROCID_GONE,  /* no such process (or a zombie) */
    PROCID_ERROR, /* unsupported platform or lookup failed: identity unknown */
} procid_rc_t;

procid_rc_t procid_get(pid_t pid, char *buf, size_t len);

typedef enum {
    PROCID_MATCH,    /* pid is alive and has the recorded identity */
    PROCID_MISMATCH, /* pid is gone, or now belongs to a different process */
    PROCID_UNKNOWN,  /* cannot tell */
} procid_check_t;

procid_check_t procid_check(pid_t pid, const char *identity);
