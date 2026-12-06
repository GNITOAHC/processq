#pragma once

#include <stdint.h>
#include <sys/types.h>

/*
 * Create a directory and any missing parents with checked mkdir() calls (no shell).
 * Existing components must be directories. Returns 0 on success, -1 with errno set.
 */
int mkdir_p(const char *path, mode_t mode);

/* Monotonic clock in milliseconds, for timers and deadlines (never wall-clock time). */
int64_t now_ms(void);

/* Sleep for ms milliseconds, resuming after signal interruptions. */
void sleep_ms(int64_t ms);
