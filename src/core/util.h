#pragma once

#include <stdint.h>
#include <sys/types.h>

/*
 * Create a directory and any missing parents with checked mkdir() calls (no shell).
 * Existing components must be directories. Returns 0 on success, -1 with errno set.
 */
int mkdir_p(const char *path, mode_t mode);

/*
 * Close every file descriptor above stderr except `keep` (-1 for none). Used by a freshly forked
 * monitor so descriptors inherited from whoever ran `queue` never reach the task.
 */
void close_inherited_fds(int keep);

/* Monotonic clock in milliseconds, for timers and deadlines (never wall-clock time). */
int64_t now_ms(void);

/* Sleep for ms milliseconds, resuming after signal interruptions. */
void sleep_ms(int64_t ms);
