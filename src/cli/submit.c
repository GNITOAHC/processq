#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <argparse.h>

#include "actions/submit.h"
#include "cli/cli.h"
#include "render/colors.h"
#include "render/icons.h"

int handle_submit_command (argparse_context_t *ctx) {
    submit_cfg_t *cfg = (submit_cfg_t *)ctx->userdata;
    if (cfg == NULL) {
        fprintf(stderr, "error: No configuration provided for submit command\n");
        return 1;
    }
    if (ctx->argc <= 0) {
        fprintf(stderr, "%s%s%s Missing required argument.\n", color_red, icon_x, color_reset);
        argparse_print_help(ctx->command, stdout);
        return 1;
    }

    /* Join the remaining arguments into one shell command. */
    size_t total_len = 0;
    for (int i = 0; i < ctx->argc; i++)
        total_len += strlen(ctx->argv[i]) + 1;
    char *command = malloc(total_len);
    if (!command) {
        perror("malloc");
        return 1;
    }
    command[0] = '\0';
    for (int i = 0; i < ctx->argc; i++) {
        strcat(command, ctx->argv[i]);
        if (i < ctx->argc - 1) strcat(command, " ");
    }

    printf("%s Executing: %s\n", icon_exe, command);
    process_id_t id = 0;
    int rc = submit((subp_t) { .cmd = command, .logdir = cfg->out, .restart = cfg->restart }, &id);
    free(command);
    if (rc != 0) return 1;
    printf("%s%s%s Task %lld started.\n", color_green, icon_check, color_reset, (long long)id);
    return 0;
}
