#pragma once

#include <stdbool.h>

#include "core/state.h"

/* List tasks: active and unresolved (lost) by default, everything with all=true. 0/1. */
int list(bool all);

/* Show one task in detail. Returns 0 or 1. */
int list_by_id(process_id_t id);
