#include <stdio.h>

#include "actions/logs.h"
#include "cli/cli.h"
#include "render/colors.h"
#include "render/icons.h"

int handle_logs_command (argparse_context_t *ctx) {
    logs_cfg_t *cfg = (logs_cfg_t *)ctx->userdata;
    if (cfg == NULL) {
        fprintf(stderr, "error: No configuration provided for logs command\n");
        return 1;
    }
    if (ctx->argc > 0) {
        fprintf(stderr, "%s%s%s Too many arguments. Only one task ID is allowed.\n", color_red,
                icon_x, color_reset);
        return 1;
    }
    if (cfg->lines < 0) {
        fprintf(stderr, "%s%s%s --lines must be 0 (all) or positive.\n", color_red, icon_x,
                color_reset);
        return 1;
    }
    process_id_t id;
    if (parse_task_id(cfg->id, &id) != 0) return 1;
    return show_logs(id, cfg->err, cfg->lines, cfg->follow);
}
