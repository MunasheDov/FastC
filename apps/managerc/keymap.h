#ifndef MANAGERC_KEYMAP_H
#define MANAGERC_KEYMAP_H

/* ManagerC Declarative Keymap Table built on the shared include/fastc_keymap.h engine.
 * Every hotkey binding lives once in DEFAULT_KEYMAP[]; both input dispatch and
 * UI shortcut / footer hints query this table directly so hints never drift. */

#include "fastc_keymap.h"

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

static b32 keymap_resolve(const App *app, u32 ctx, KeymapBinding *out) {
    return keymap_resolve_table(app, DEFAULT_KEYMAP,
                                (i32)(sizeof(DEFAULT_KEYMAP) / sizeof(DEFAULT_KEYMAP[0])),
                                ctx, out);
}

static void keymap_format_shortcut(ActionId verb, u32 ctx, char *out, i32 cap) {
    keymap_format_shortcut_table(DEFAULT_KEYMAP,
                                 (i32)(sizeof(DEFAULT_KEYMAP) / sizeof(DEFAULT_KEYMAP[0])),
                                 (i32)verb, ctx, out, cap);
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
