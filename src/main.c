#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <argparse.h>

#ifndef VERSION
#define VERSION "dev"
#endif

#include "cli/cli.h"
#include "core/state.h"

static bool show_version = false;
int root_handler (argparse_context_t *ctx) {
    if (show_version) {
        printf("processq %s (sqlite %s)\n", VERSION, state_backend_version());
    } else {
        argparse_print_help(ctx->command, stdout);
    }
    return 0;
}

int cli (int argc, char *argv[]) {
    argparse_t *parser       = argparse_new("queue", "A simple task daemonizer");
    argparse_command_t *root = argparse_root(parser);
    argparse_command_t *submit, *list, *stop, *restart, *del, *logs;
    argparse_pos_t *pos;

    if (parser == NULL) { return 1; }

    /* root command flags */
    argparse_flag_bool(root, 'v', "version", &show_version, "Show version information");
    argparse_command_set_handler(root, root_handler);

    /* queue submit */
    submit_cfg_t submit_cfg = { .out = NULL, .restart = false };

    submit = argparse_command_add(root, "submit", "Submit a task");
    argparse_command_add_alias(submit, "sub");
    argparse_command_add_alias(submit, "s");
    argparse_flag_string(submit, 'o', "out", &submit_cfg.out, "Output directory");
    argparse_flag_bool(submit, 'r', "restart", &submit_cfg.restart, "Restart on exit");
    argparse_command_set_userdata(submit, &submit_cfg);
    argparse_command_set_handler(submit, handle_submit_command);

    /* queue list */
    list_cfg_t list_cfg = { .id = NULL, .all = false };

    list = argparse_command_add(root, "list", "List tasks (active and lost by default)");
    argparse_command_add_alias(list, "ls");
    argparse_command_add_alias(list, "l");
    argparse_flag_string(list, 'i', "id", &list_cfg.id, "Show one task in detail");
    argparse_flag_bool(list, 'a', "all", &list_cfg.all, "Include stopped, exited and failed tasks");
    argparse_command_set_userdata(list, &list_cfg);
    argparse_command_set_handler(list, handle_list_command);

    /* queue stop */
    stop_cfg_t stop_cfg = { .id = NULL, .yes = false };

    stop = argparse_command_add(root, "stop", "Stop a task and wait for confirmation");
    argparse_command_add_alias(stop, "t");
    argparse_command_add_alias(stop, "x");
    argparse_flag_bool(stop, 'y', "yes", &stop_cfg.yes, "Do not ask for confirmation");
    pos = argparse_positional_string(stop, "id", &stop_cfg.id, "Task ID");
    argparse_positional_required(pos, true);
    argparse_command_set_userdata(stop, &stop_cfg);
    argparse_command_set_handler(stop, handle_stop_command);

    /* queue restart */
    restart_cfg_t restart_cfg = { .id = NULL, .out = NULL, .restart = false, .no_restart = false, .yes = false };

    restart = argparse_command_add(root, "restart", "Restart a task, keeping its ID");
    argparse_command_add_alias(restart, "r");
    argparse_flag_string(restart, 'o', "out", &restart_cfg.out, "New output directory");
    argparse_flag_bool(restart, 'r', "restart", &restart_cfg.restart, "Enable restart on exit");
    argparse_flag_bool(restart, 'n', "no-restart", &restart_cfg.no_restart, "Disable restart on exit");
    argparse_flag_bool(restart, 'y', "yes", &restart_cfg.yes, "Do not ask for confirmation");
    pos = argparse_positional_string(restart, "id", &restart_cfg.id, "Task ID");
    argparse_positional_required(pos, true);
    argparse_command_set_userdata(restart, &restart_cfg);
    argparse_command_set_handler(restart, handle_restart_command);

    /* queue delete */
    delete_cfg_t delete_cfg = { .id = NULL, .yes = false };

    del = argparse_command_add(root, "delete", "Delete a finished or lost task record");
    argparse_command_add_alias(del, "rm");
    argparse_flag_bool(del, 'y', "yes", &delete_cfg.yes, "Do not ask for confirmation");
    pos = argparse_positional_string(del, "id", &delete_cfg.id, "Task ID");
    argparse_positional_required(pos, true);
    argparse_command_set_userdata(del, &delete_cfg);
    argparse_command_set_handler(del, handle_delete_command);

    /* queue logs */
    logs_cfg_t logs_cfg = { .id = NULL, .err = false, .lines = 20, .follow = false };

    logs = argparse_command_add(root, "logs", "Show a task's output log");
    argparse_flag_bool(logs, 'e', "err", &logs_cfg.err, "Show the stderr log instead of stdout");
    argparse_flag_int(logs, 'n', "lines", &logs_cfg.lines, "Number of lines (0 = all, default 20)");
    argparse_flag_bool(logs, 'f', "follow", &logs_cfg.follow, "Keep printing new output");
    pos = argparse_positional_string(logs, "id", &logs_cfg.id, "Task ID");
    argparse_positional_required(pos, true);
    argparse_command_set_userdata(logs, &logs_cfg);
    argparse_command_set_handler(logs, handle_logs_command);

    const int rc = argparse_run(parser, argc, argv);
    argparse_free(parser);
    return (rc < 0) ? 1 : rc;
}

int main (int argc, char *argv[]) {
    return cli(argc, argv);
}
