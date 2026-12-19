#ifndef FASTC_KEYMAP_H
#define FASTC_KEYMAP_H

/* Shared Declarative Keymap Matcher & Shortcut Formatter.
 * Apps declare a flat KeymapBinding[] table mapping (trigger, require_ctx,
 * forbid_ctx) -> (verb, placement, arg) and query the same table for both
 * per-frame input dispatch and UI/palette shortcut hints so hints never drift. */

#include "fastc.h"

typedef enum {
    TRIG_KEY = 0,
    TRIG_NAV = 1, /* 0 = Mouse/Alt Back, 1 = Mouse/Alt Forward */
} KeyTriggerKind;

typedef struct {
    u8  kind;         /* KeyTriggerKind */
    u8  mods;         /* exact MODIFIER_* bitmask required */
    u8  allow_repeat; /* 1 = fire on key_repeat too */
    u8  pad;
    i32 code;         /* KEY_* or lowercase ASCII, or 0/1 for TRIG_NAV */
} KeyTrigger;

typedef struct {
    KeyTrigger trigger;
    u32        require_ctx;
    u32        forbid_ctx;
    i32        verb;
    i32        placement;
    i32        arg;
} KeymapBinding;

#define KM_KEY(c, m, rep)  { TRIG_KEY, (u8)(m), (u8)(rep), 0, (i32)(c) }
#define KM_NAV(dir)        { TRIG_NAV, 0, 0, 0, (i32)(dir) }

static inline i32 keymap_popcount_u32(u32 v) {
    i32 n = 0;
    while (v) {
        v &= (v - 1u);
        n++;
    }
    return n;
}

static inline u8 keymap_current_mods(const App *app) {
    if (!app) return 0;
    u8 m = (u8)(app->input.modifiers & (MODIFIER_SHIFT | MODIFIER_CTRL | MODIFIER_ALT));
    if (key_is_held(&app->input, KEY_SHIFT)) m |= MODIFIER_SHIFT;
    if (key_is_held(&app->input, KEY_CTRL))  m |= MODIFIER_CTRL;
    if (key_is_held(&app->input, KEY_ALT))   m |= MODIFIER_ALT;
    return m;
}

static inline b32 keymap_trigger_fired(const App *app, const KeyTrigger *t, u8 mods) {
    if (!app || !t) return 0;
    if (t->kind == TRIG_NAV) {
        return t->code == 0 ? (app->input.nav_back != 0) : (app->input.nav_forward != 0);
    }
    if (t->kind == TRIG_KEY) {
        if (mods != t->mods) return 0;
        if (t->allow_repeat) {
            return (key_went_down(&app->input, t->code) || key_repeat(&app->input, t->code)) ? 1 : 0;
        }
        return key_went_down(&app->input, t->code) ? 1 : 0;
    }
    return 0;
}

/* Resolve the highest-specificity matching binding fired on this frame. */
static inline b32 keymap_resolve_table(const App *app, const KeymapBinding *table, i32 count,
                                u32 ctx, KeymapBinding *out) {
    if (!app || !table || count <= 0 || !out) return 0;
    u8 mods = keymap_current_mods(app);
    i32 best_idx = -1;
    i32 best_spec = -1;

    for (i32 i = 0; i < count; ++i) {
        const KeymapBinding *b = &table[i];
        if ((ctx & b->require_ctx) != b->require_ctx) continue;
        if ((ctx & b->forbid_ctx) != 0) continue;
        if (!keymap_trigger_fired(app, &b->trigger, mods)) continue;
        i32 spec = keymap_popcount_u32(b->require_ctx) * 4 + keymap_popcount_u32((u32)b->trigger.mods);
        if (spec > best_spec) {
            best_spec = spec;
            best_idx = i;
        }
    }
    if (best_idx < 0) return 0;
    *out = table[best_idx];
    return 1;
}

static inline void keymap_format_trigger(const KeyTrigger *t, char *out, i32 cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    if (!t) return;
    StrBuf sb = sb_from_buf(out, (u64)cap);
    if (t->kind == TRIG_NAV) {
        sb_cstr(&sb, t->code == 0 ? "Alt+Left" : "Alt+Right");
        return;
    }
    if (t->mods & MODIFIER_CTRL)  sb_cstr(&sb, "Ctrl+");
    if (t->mods & MODIFIER_ALT)   sb_cstr(&sb, "Alt+");
    if (t->mods & MODIFIER_SHIFT) sb_cstr(&sb, "Shift+");
    switch (t->code) {
        case KEY_SPACE:     sb_cstr(&sb, "Space"); break;
        case KEY_TAB:       sb_cstr(&sb, "Tab"); break;
        case KEY_ENTER:     sb_cstr(&sb, "Enter"); break;
        case KEY_ESCAPE:    sb_cstr(&sb, "Esc"); break;
        case KEY_F1:        sb_cstr(&sb, "F1"); break;
        case KEY_BACKSPACE: sb_cstr(&sb, "Backspace"); break;
        case KEY_DELETE:    sb_cstr(&sb, "Del"); break;
        case KEY_LEFT:      sb_cstr(&sb, "Left"); break;
        case KEY_RIGHT:     sb_cstr(&sb, "Right"); break;
        case KEY_UP:        sb_cstr(&sb, "Up"); break;
        case KEY_DOWN:      sb_cstr(&sb, "Down"); break;
        case KEY_HOME:      sb_cstr(&sb, "Home"); break;
        case KEY_END:       sb_cstr(&sb, "End"); break;
        case KEY_PAGEUP:    sb_cstr(&sb, "PgUp"); break;
        case KEY_PAGEDOWN:  sb_cstr(&sb, "PgDn"); break;
        default:
            if (t->code >= 'a' && t->code <= 'z') sb_char(&sb, (char)(t->code - 'a' + 'A'));
            else if (t->code >= 33 && t->code <= 126) sb_char(&sb, (char)t->code);
            break;
    }
}

static inline void keymap_format_shortcut_table(const KeymapBinding *table, i32 count,
                                         i32 verb, u32 ctx, char *out, i32 cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    if (!table || count <= 0) return;
    i32 best = -1;
    i32 best_spec = -1;
    for (i32 i = 0; i < count; ++i) {
        const KeymapBinding *b = &table[i];
        if (b->verb != verb) continue;
        if (ctx != 0 && (ctx & b->require_ctx) != b->require_ctx) continue;
        i32 spec = keymap_popcount_u32(b->require_ctx);
        if (spec > best_spec) {
            best_spec = spec;
            best = i;
        }
    }
    if (best < 0) {
        for (i32 i = 0; i < count; ++i) {
            if (table[i].verb == verb) {
                best = i;
                break;
            }
        }
    }
    if (best >= 0) keymap_format_trigger(&table[best].trigger, out, cap);
}

#endif /* FASTC_KEYMAP_H */
