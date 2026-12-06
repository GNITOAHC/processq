#include "cli/cli.h"
#include "render/colors.h"
#include "render/icons.h"

#include <ctype.h>
#include <errno.h>
#include <inttypes.h>
#include <stdio.h>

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
