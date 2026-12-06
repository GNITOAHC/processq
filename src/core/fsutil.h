#pragma once

#include <sys/types.h>

/*
 * Create a directory and any missing parents with checked mkdir() calls (no shell).
 * Existing components must be directories. Returns 0 on success, -1 with errno set.
 */
int mkdir_p(const char *path, mode_t mode);
