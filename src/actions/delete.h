#pragma once

#include <stdbool.h>

#include "core/state.h"

/* Delete a stopped/exited/failed or lost task record (never a running one). Returns 0 or 1. */
int delete_task(process_id_t id, bool assume_yes);
