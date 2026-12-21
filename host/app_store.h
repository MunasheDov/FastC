#ifndef FASTC_APP_STORE_H
#define FASTC_APP_STORE_H

#include "app_store_api.h"

const AppStoreAPI *app_store_api(void);
void app_store_init(const char *app_name);
void app_store_shutdown(void);

#endif
