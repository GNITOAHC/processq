#include <stdio.h>

#include "actions/restart.h"
#include "cli/cli.h"
#include "render/colors.h"
#include "render/icons.h"

int handle_restart_command (argparse_context_t *ctx) {
    restart_cfg_t *cfg = (restart_cfg_t *)ctx->userdata;
    if (cfg == NULL) {
        fprintf(stderr, "error: No configuration provided for restart command\n");
        return 1;
    }
    if (ctx->argc > 0) {
        fprintf(stderr, "%s%s%s Too many arguments. Only one task ID is allowed.\n", color_red,
                icon_x, color_reset);
        return 1;
    }
    if (cfg->restart && cfg->no_restart) {
        fprintf(stderr, "%s%s%s --restart and --no-restart are mutually exclusive.\n", color_red,
                icon_x, color_reset);
        return 1;
    }
    process_id_t id;
    if (parse_task_id(cfg->id, &id) != 0) return 1;

    /* Only an explicit flag changes the stored policy. */
    int auto_restart = cfg->restart ? 1 : (cfg->no_restart ? 0 : -1);
    return restart(id, cfg->out, auto_restart, cfg->yes);
}
