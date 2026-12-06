#include <stdio.h>

#include "actions/stop.h"
#include "cli/cli.h"
#include "render/colors.h"
#include "render/icons.h"

int handle_stop_command (argparse_context_t *ctx) {
    stop_cfg_t *cfg = (stop_cfg_t *)ctx->userdata;
    if (cfg == NULL) {
        fprintf(stderr, "error: No configuration provided for stop command\n");
        return 1;
    }
    if (ctx->argc > 0) {
        fprintf(stderr, "%s%s%s Too many arguments. Only one task ID is allowed.\n", color_red,
                icon_x, color_reset);
        return 1;
    }
    process_id_t id;
    if (parse_task_id(cfg->id, &id) != 0) return 1;
    return stop(id, cfg->yes);
}
