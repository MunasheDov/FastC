#ifndef FASTC_TREEMAP_SERVICES_INTERNAL_H
#define FASTC_TREEMAP_SERVICES_INTERNAL_H

#include "../include/treemap_services.h"

void treemap_services_init(const char *app_name, i32 headless, i32 stdio_mode,
                           i32 ctl_enabled, const char *socket_override);
void treemap_services_shutdown(void);
const TreemapServices *treemap_services_api(void);
i32  treemap_services_needs_redraw(void);
i32  treemap_services_quit_requested(void);
i32  treemap_services_cli(i32 argc, char **argv);

#endif
