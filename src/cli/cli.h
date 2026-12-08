#pragma once

#include <argparse.h>
#include <stdbool.h>

#include "core/state.h"

/* Parse a task ID: a positive base-10 64-bit integer with no sign or extra characters.
 * Prints an error and returns -1 on failure. */
int parse_task_id(const char *s, process_id_t *out);

// list [-h] [--all] [--id <id>]
typedef struct {
    const char *id;
    bool all;
} list_cfg_t;
int handle_list_command(argparse_context_t *ctx);

// restart [-h] [--out <dir>] [--restart | --no-restart] [--yes] <id>
typedef struct {
    const char *id;
    const char *out;
    bool restart;
    bool no_restart;
    bool yes;
} restart_cfg_t;
int handle_restart_command(argparse_context_t *ctx);

// stop [-h] [--yes] <id>
typedef struct {
    const char *id;
    bool yes;
} stop_cfg_t;
int handle_stop_command(argparse_context_t *ctx);

// delete [-h] [--yes] <id>
typedef struct {
    const char *id;
    bool yes;
} delete_cfg_t;
int handle_delete_command(argparse_context_t *ctx);

// logs [-h] [--err] [--lines <n>] [--follow] <id>
typedef struct {
    const char *id;
    bool err;
    int lines;
    bool follow;
} logs_cfg_t;
int handle_logs_command(argparse_context_t *ctx);

// submit [-h] [--out <dir>] [--restart] <command>
// command will be collected from the leftover arguments
typedef struct {
    const char *out;
    bool restart;
} submit_cfg_t;
int handle_submit_command(argparse_context_t *ctx);
