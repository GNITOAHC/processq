#include <stdio.h>

#include "actions/list.h"
#include "cli/cli.h"

int handle_list_command (argparse_context_t *ctx) {
    list_cfg_t *cfg = (list_cfg_t *)ctx->userdata;
    if (cfg == NULL) {
        fprintf(stderr, "error: No configuration provided for list command\n");
        return 1;
    }
    if (cfg->id != NULL) {
        process_id_t id;
        if (parse_task_id(cfg->id, &id) != 0) return 1;
        return list_by_id(id);
    }
    return list(cfg->all);
}
