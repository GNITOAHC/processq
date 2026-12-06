#pragma once

#include <stdbool.h>

#include "core/state.h"

/* Print the last `lines` lines (0 = whole file) of a task's stdout or stderr log, optionally
 * following it like `tail -f`. Returns 0 or 1. */
int show_logs(process_id_t id, bool use_stderr, int lines, bool follow);
