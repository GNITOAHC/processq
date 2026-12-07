/* Command handlers: validate arguments, then delegate to the actions layer. */
#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "actions/delete.h"
#include "actions/list.h"
#include "actions/logs.h"
#include "actions/restart.h"
#include "actions/stop.h"
#include "actions/submit.h"
#include "cli/cli.h"
#include "render/colors.h"
#include "render/icons.h"

static void print_error (const char *msg) {
    fprintf(stderr, "%s%s%s %s\n", color_red, icon_x, color_reset, msg);
}

/* Every command gets its config as userdata in main.c; guard against a missing one anyway. */
static void *config_of (argparse_context_t *ctx, const char *command) {
    if (ctx->userdata == NULL)
        fprintf(stderr, "error: No configuration provided for %s command\n", command);
    return ctx->userdata;
}

int parse_task_id (const char *s, process_id_t *out) {
    if (s != NULL && isdigit((unsigned char)s[0])) {
        char *end;
        errno      = 0;
        intmax_t v = strtoimax(s, &end, 10);
        if (errno == 0 && *end == '\0' && v > 0 && v <= INT64_MAX) {
            *out = (process_id_t)v;
            return 0;
        }
    }
    fprintf(stderr, "%s%s%s Invalid task ID '%s': expected a positive integer.\n", color_red,
            icon_x, color_reset, s ? s : "");
    return -1;
}

/* Commands that take exactly one task ID: reject leftovers, then parse it. */
static int single_task_id (argparse_context_t *ctx, const char *s, process_id_t *id) {
    if (ctx->argc > 0) {
        print_error("Too many arguments. Only one task ID is allowed.");
        return -1;
    }
    return parse_task_id(s, id);
}

/* True if `s` can be passed to bash as a word unchanged. */
static bool shell_safe_word (const char *s) {
    if (s[0] == '\0') return false;
    for (; *s; ++s) {
        if (!isalnum((unsigned char)*s) && strchr("@%+=:,./-_", *s) == NULL) return false;
    }
    return true;
}

/*
 * Build the shell command to run. A single argument is a shell command line and is used as is
 * (queue submit "make && ./run"). Several arguments are an argument vector: each one is quoted
 * where needed so it reaches the program unchanged (queue submit python3 -c "print('hi')").
 * Returns a malloc'd string, or NULL on allocation failure.
 */
static char *build_command (int argc, char **argv) {
    if (argc == 1) return strdup(argv[0]);

    size_t total = 1;
    for (int i = 0; i < argc; i++) {
        /* Worst case: two quotes, plus each ' becomes '\'' (4 chars), plus a separator. */
        total += strlen(argv[i]) * 4 + 3;
    }
    char *cmd = malloc(total);
    if (cmd == NULL) return NULL;

    char *p = cmd;
    for (int i = 0; i < argc; i++) {
        if (i > 0) *p++ = ' ';
        const char *a = argv[i];
        if (shell_safe_word(a)) {
            size_t n = strlen(a);
            memcpy(p, a, n);
            p += n;
            continue;
        }
        *p++ = '\'';
        for (; *a; ++a) {
            if (*a == '\'') {
                memcpy(p, "'\\''", 4);
                p += 4;
            } else {
                *p++ = *a;
            }
        }
        *p++ = '\'';
    }
    *p = '\0';
    return cmd;
}

int handle_submit_command (argparse_context_t *ctx) {
    submit_cfg_t *cfg = config_of(ctx, "submit");
    if (cfg == NULL) return 1;
    if (ctx->argc <= 0) {
        print_error("Missing required argument.");
        argparse_print_help(ctx->command, stdout);
        return 1;
    }

    char *command = build_command(ctx->argc, ctx->argv);
    if (!command) {
        perror("malloc");
        return 1;
    }

    printf("%s Executing: %s\n", icon_exe, command);
    process_id_t id = 0;
    int rc = submit((subp_t) { .cmd = command, .logdir = cfg->out, .restart = cfg->restart }, &id);
    free(command);
    if (rc != 0) return 1;
    printf("%s%s%s Task %lld started.\n", color_green, icon_check, color_reset, (long long)id);
    return 0;
}

int handle_list_command (argparse_context_t *ctx) {
    list_cfg_t *cfg = config_of(ctx, "list");
    if (cfg == NULL) return 1;
    if (cfg->id == NULL) return list(cfg->all);
    process_id_t id;
    if (parse_task_id(cfg->id, &id) != 0) return 1;
    return list_by_id(id);
}

int handle_stop_command (argparse_context_t *ctx) {
    stop_cfg_t *cfg = config_of(ctx, "stop");
    process_id_t id;
    if (cfg == NULL || single_task_id(ctx, cfg->id, &id) != 0) return 1;
    return stop(id, cfg->yes);
}

int handle_restart_command (argparse_context_t *ctx) {
    restart_cfg_t *cfg = config_of(ctx, "restart");
    process_id_t id;
    if (cfg == NULL || single_task_id(ctx, cfg->id, &id) != 0) return 1;
    if (cfg->restart && cfg->no_restart) {
        print_error("--restart and --no-restart are mutually exclusive.");
        return 1;
    }
    /* Only an explicit flag changes the stored policy. */
    int auto_restart = cfg->restart ? 1 : (cfg->no_restart ? 0 : -1);
    return restart(id, cfg->out, auto_restart, cfg->yes);
}

int handle_delete_command (argparse_context_t *ctx) {
    delete_cfg_t *cfg = config_of(ctx, "delete");
    process_id_t id;
    if (cfg == NULL || single_task_id(ctx, cfg->id, &id) != 0) return 1;
    return delete_task(id, cfg->yes);
}

int handle_logs_command (argparse_context_t *ctx) {
    logs_cfg_t *cfg = config_of(ctx, "logs");
    process_id_t id;
    if (cfg == NULL || single_task_id(ctx, cfg->id, &id) != 0) return 1;
    if (cfg->lines < 0) {
        print_error("--lines must be 0 (all) or positive.");
        return 1;
    }
    return show_logs(id, cfg->err, cfg->lines, cfg->follow);
}
