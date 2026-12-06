#pragma once

#include <stdbool.h>

#include "core/state.h"

/* Ask the task's monitor to stop it and wait for the outcome.
 * Returns 0 (stopped or already terminal), 1 (error/refused) or 2 (outcome unknown). */
int stop(process_id_t id, bool assume_yes);
