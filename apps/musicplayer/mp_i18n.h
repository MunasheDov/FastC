#ifndef MP_I18N_H
#define MP_I18N_H

/* Handwritten MusicPlayer i18n wrapper over the packed FCI1 asset blob.
 * Call mp_i18n_bind(app) from setup and the start of draw; no generated data. */
#include "fc_i18n.h"
#include "mp_i18n_ids.h"

#define MP_I18N_MAX_LOCALES 16

static const App *g_mp_i18n_app;
static FcI18n g_mp_i18n;
static const char *g_mp_i18n_names[MP_I18N_MAX_LOCALES];
static i32 g_mp_i18n_name_count;

static inline void mp_i18n_bind(App *app) {
    if (g_mp_i18n_app == app && g_mp_i18n.data) return;
    g_mp_i18n_app = app;
    MemoryZeroStruct(&g_mp_i18n);
    g_mp_i18n_name_count = 0;
    for (i32 i = 0; i < MP_I18N_MAX_LOCALES; i++) g_mp_i18n_names[i] = "";
    if (!app || !app->host || !app->host->asset_get) return;
    usize len = 0;
    const void *blob = app->host->asset_get("mp_i18n.fcbin", &len);
    if (!fc_i18n_open(blob, len, &g_mp_i18n)) return;
    u32 count = fc_i18n_locale_count(&g_mp_i18n);
    if (count > MP_I18N_MAX_LOCALES) count = MP_I18N_MAX_LOCALES;
    g_mp_i18n_name_count = (i32)count;
    for (i32 i = 0; i < g_mp_i18n_name_count; i++) {
        g_mp_i18n_names[i] = fc_i18n_locale_name(&g_mp_i18n, i);
    }
}

static inline const char *mp_tr(i32 lang_idx, MpStrId id) {
    return fc_i18n_str(&g_mp_i18n, lang_idx, (u32)id);
}

static inline i32 mp_i18n_count(void) {
    return g_mp_i18n_name_count > 0 ? g_mp_i18n_name_count : 1;
}

static inline const char *const *mp_i18n_names(void) {
    return g_mp_i18n_names;
}

static inline const char *mp_i18n_code(i32 idx) {
    return fc_i18n_locale_code(&g_mp_i18n, idx);
}

static inline i32 mp_lang_index_by_code(const char *code) {
    return fc_i18n_lang_index_by_code(&g_mp_i18n, code);
}

#endif
