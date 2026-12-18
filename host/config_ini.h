#ifndef FASTC_CONFIG_INI_H
#define FASTC_CONFIG_INI_H
#include "base.h"

#include "project_view.h"
#include <limits.h>
#include <stddef.h>

void config_options_defaults(ProjectOptions *out);
int  config_ini_user_path(char out_path[PATH_MAX], int create_dir);
int  config_ini_load_all(const char *project_root,
                         ProjectOptions *options,
                         ProjectHueRule *hue_rules, int *hue_rule_count,
                         char *out_path, usize out_path_cap,
                         char *out_diag, usize out_diag_cap);
int  config_ini_set_key(const char *file_path,
                        const char *section,
                        const char *key,
                        const char *value);
int  config_ini_reset_file(const char *file_path);

#endif /* FASTC_CONFIG_INI_H */
