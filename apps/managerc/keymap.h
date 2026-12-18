#ifndef MANAGERC_KEYMAP_H
#define MANAGERC_KEYMAP_H

/* Declarative Keymap Table & Single Specificity-Based Dispatcher.
 * Every hotkey binding lives once in DEFAULT_KEYMAP[]; both input dispatch
 * and UI shortcut / footer hints query this table directly so displayed hints
 * can never drift from real behavior. */

typedef enum {
    TRIG_KEY   = 0,
    TRIG_NAV   = 1, /* 0 = Mouse/Alt Back, 1 = Mouse/Alt Forward */
} TriggerKind;

typedef struct {
    u8  kind;         /* TriggerKind */
    u8  mods;         /* exact MODIFIER_* bitmask required */
    u8  allow_repeat; /* 1 = fire on key_repeat too */
    u8  pad;
    i32 code;         /* KEY_* or lowercase ASCII, or 0/1 for TRIG_NAV */
} KeyTrigger;

typedef struct {
    KeyTrigger      trigger;
    u32             require_ctx;
    u32             forbid_ctx;
    ActionId        verb;
    ActionPlacement placement;
    i32             arg;
} KeymapBinding;

#define KM_KEY(c, m, rep)  { TRIG_KEY, (u8)(m), (u8)(rep), 0, (i32)(c) }
#define KM_NAV(dir)        { TRIG_NAV, 0, 0, 0, (i32)(dir) }

static const KeymapBinding DEFAULT_KEYMAP[] = {
    /* Global / Omnibar (Ctrl+P yields to a focused Applet Preview; Ctrl+Shift+P always stays global) */
    { KM_KEY('p', MODIFIER_CTRL, 0),                   CTX_GLOBAL,      CTX_EMBEDDED_FOCUS,        ACT_QUICK_JUMP,      PLACE_IN_PLACE, 0 },
    { KM_KEY('p', MODIFIER_CTRL | MODIFIER_SHIFT, 0),  CTX_GLOBAL,      0,                         ACT_COMMAND_PALETTE, PLACE_IN_PLACE, 0 },

    /* Navigation Back / Forward (Alt+Left/Right + Mouse buttons 8/9) */
    { KM_NAV(0),                                       CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT | CTX_EMBEDDED_FOCUS, ACT_NAV_BACK,       PLACE_IN_PLACE, 0 },
    { KM_NAV(1),                                       CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT | CTX_EMBEDDED_FOCUS, ACT_NAV_FORWARD,    PLACE_IN_PLACE, 0 },

    /* Panel-specific Find (Treemap -> pulsing find, Source -> in-file find, else -> Quick-Jump) */
    { KM_KEY('f', MODIFIER_CTRL, 0),                   CTX_VIEW_TREEMAP, CTX_MODAL | CTX_EMBEDDED_FOCUS, ACT_FIND,       PLACE_IN_PLACE, 0 },
    { KM_KEY('f', MODIFIER_CTRL, 0),                   CTX_VIEW_SOURCE,  CTX_MODAL | CTX_EMBEDDED_FOCUS, ACT_FIND,       PLACE_IN_PLACE, 0 },
    { KM_KEY('f', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,    CTX_MODAL | CTX_EMBEDDED_FOCUS, ACT_FIND,       PLACE_IN_PLACE, 0 },

    /* Workspace toggles & project picker */
    { KM_KEY(',', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT | CTX_EMBEDDED_FOCUS, ACT_TOGGLE_OPTIONS,   PLACE_IN_PLACE, 0 },
    { KM_KEY('d', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT | CTX_EMBEDDED_FOCUS, ACT_TOGGLE_DECISIONS, PLACE_IN_PLACE, 0 },
    { KM_KEY('b', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT | CTX_EMBEDDED_FOCUS, ACT_TOGGLE_FILE_RAIL, PLACE_IN_PLACE, 0 },
    { KM_KEY('o', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT | CTX_EMBEDDED_FOCUS, ACT_OPEN_PROJECT,     PLACE_IN_PLACE, 0 },

    /* Tab lifecycle */
    { KM_KEY('t', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_NEW,          PLACE_IN_PLACE, 0 },
    { KM_KEY('t', MODIFIER_CTRL | MODIFIER_SHIFT, 0),  CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_REOPEN,       PLACE_IN_PLACE, 0 },
    { KM_KEY('w', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_CLOSE,        PLACE_IN_PLACE, 0 },
    { KM_KEY(KEY_TAB, MODIFIER_CTRL, 1),               CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_NEXT,         PLACE_IN_PLACE, 0 },
    { KM_KEY(KEY_TAB, MODIFIER_CTRL | MODIFIER_SHIFT, 1), CTX_WORKSPACE, CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_PREV,        PLACE_IN_PLACE, 0 },
    { KM_KEY('1', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 0 },
    { KM_KEY('2', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 1 },
    { KM_KEY('3', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 2 },
    { KM_KEY('4', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 3 },
    { KM_KEY('5', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 4 },
    { KM_KEY('6', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 5 },
    { KM_KEY('7', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 6 },
    { KM_KEY('8', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 7 },
    { KM_KEY('9', MODIFIER_CTRL, 0),                   CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_TAB_SELECT_SLOT,  PLACE_IN_PLACE, 8 },

    /* Git animation simulation shortcuts */
    { KM_KEY('e', MODIFIER_CTRL | MODIFIER_SHIFT, 0),  CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_SIM_FAKE_EDIT,    PLACE_IN_PLACE, 0 },
    { KM_KEY('g', MODIFIER_CTRL | MODIFIER_SHIFT, 0),  CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_SIM_FAKE_COMMIT,  PLACE_IN_PLACE, 0 },
    { KM_KEY('d', MODIFIER_CTRL | MODIFIER_SHIFT, 0),  CTX_WORKSPACE,   CTX_MODAL | CTX_TEXT_INPUT, ACT_SIM_SHOWCASE,     PLACE_IN_PLACE, 0 },
};

static i32 keymap_popcount_u32(u32 v) {
    i32 n = 0;
    while (v) {
        v &= (v - 1u);
        n++;
    }
    return n;
}

static u8 keymap_current_mods(const App *app) {
    if (!app) return 0;
    u8 m = 0;
    if (key_is_held(&app->input, KEY_SHIFT)) m |= MODIFIER_SHIFT;
    if (key_is_held(&app->input, KEY_CTRL))  m |= MODIFIER_CTRL;
    if (key_is_held(&app->input, KEY_ALT))   m |= MODIFIER_ALT;
    return m;
}

static i32 keymap_trigger_fired(const App *app, const KeyTrigger *t, u8 mods) {
    if (!app || !t) return 0;
    if (t->kind == TRIG_NAV) {
        return t->code == 0 ? (app->input.nav_back != 0) : (app->input.nav_forward != 0);
    }
    if (t->kind == TRIG_KEY) {
        if (mods != t->mods) return 0;
        if (t->allow_repeat) {
            return key_went_down(&app->input, t->code) || key_repeat(&app->input, t->code);
        }
        return key_went_down(&app->input, t->code);
    }
    return 0;
}

/* Resolve the highest-specificity matching binding fired on this frame. */
static i32 keymap_resolve(const App *app, u32 ctx, KeymapBinding *out) {
    if (!app || !out) return 0;
    u8 mods = keymap_current_mods(app);
    i32 count = (i32)(sizeof(DEFAULT_KEYMAP) / sizeof(DEFAULT_KEYMAP[0]));
    i32 best_idx = -1;
    i32 best_spec = -1;

    for (i32 i = 0; i < count; ++i) {
        const KeymapBinding *b = &DEFAULT_KEYMAP[i];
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
    *out = DEFAULT_KEYMAP[best_idx];
    return 1;
}

static void keymap_format_trigger(const KeyTrigger *t, char *out, i32 cap) {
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
    if (t->code == KEY_TAB) sb_cstr(&sb, "Tab");
    else if (t->code == KEY_ENTER) sb_cstr(&sb, "Enter");
    else if (t->code == KEY_ESCAPE) sb_cstr(&sb, "Esc");
    else if (t->code == KEY_BACKSPACE) sb_cstr(&sb, "Backspace");
    else if (t->code >= 'a' && t->code <= 'z') sb_char(&sb, (char)(t->code - 'a' + 'A'));
    else if (t->code >= 33 && t->code <= 126) sb_char(&sb, (char)t->code);
}

static void keymap_format_shortcut(ActionId verb, u32 ctx, char *out, i32 cap) {
    if (!out || cap <= 0) return;
    out[0] = '\0';
    i32 count = (i32)(sizeof(DEFAULT_KEYMAP) / sizeof(DEFAULT_KEYMAP[0]));
    i32 best = -1;
    i32 best_spec = -1;
    for (i32 i = 0; i < count; ++i) {
        const KeymapBinding *b = &DEFAULT_KEYMAP[i];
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
            if (DEFAULT_KEYMAP[i].verb == verb) {
                best = i;
                break;
            }
        }
    }
    if (best >= 0) keymap_format_trigger(&DEFAULT_KEYMAP[best].trigger, out, cap);
}

/* Generate bottom footer hotkey hints directly from the live keymap table. */
static void keymap_format_footer_hints(u32 ctx, char *out, i32 cap) {
    if (!out || cap <= 0) return;
    static const struct { ActionId verb; const char *short_lbl; } ITEMS[] = {
        { ACT_QUICK_JUMP,       "Jump"     },
        { ACT_COMMAND_PALETTE,  "Commands" },
        { ACT_FIND,             "Find"     },
        { ACT_TOGGLE_FILE_RAIL, "Sidebar"  },
        { ACT_TOGGLE_OPTIONS,   "Options"  },
    };
    StrBuf sb = sb_from_buf(out, (u64)cap);
    for (i32 i = 0; i < (i32)(sizeof(ITEMS) / sizeof(ITEMS[0])); ++i) {
        char kbuf[32];
        keymap_format_shortcut(ITEMS[i].verb, ctx, kbuf, (i32)sizeof kbuf);
        if (!kbuf[0]) continue;
        if (sb.len > 0) sb_cstr(&sb, "  \xc2\xb7  ");
        sb_cstr(&sb, kbuf);
        sb_char(&sb, ' ');
        sb_cstr(&sb, ITEMS[i].short_lbl);
    }
}

#endif /* MANAGERC_KEYMAP_H */
