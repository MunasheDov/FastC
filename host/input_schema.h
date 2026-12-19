#ifndef HOST_INPUT_SCHEMA_H
#define HOST_INPUT_SCHEMA_H

/*
 * Marshal schema for FrameInput (include/plugin_api.h).
 *
 * This is the dependably-typed twin of the C struct: identical field order
 * and names, Dependable-C spellings, no Vec2 nesting (mouse is flattened to
 * mouse_x/y/dx/dy). The sole U64 (time_ns, offset 16) is padding-free. The
 * host generates it from INPUT_SCHEMA_FIELDS below so the C struct and the
 * schema can never drift apart silently — `dump input` and old->new input
 * migration both parse this text via marshal_parser_from_c_code(), exactly
 * like AppState. Marshal lays fields out packed; FrameInput is kept
 * alignment-free (4-byte fields, then U8 flags) so packed == C layout.
 */

typedef struct {
    const char *c_type;    /* plugin_api.h spelling (documentation) */
    const char *dec_type;  /* Dependable-C spelling for the schema */
    const char *name;
    const char *array;     /* "[4]" / "[64]" or "" */
} InputSchemaField;

static const InputSchemaField INPUT_SCHEMA_FIELDS[] = {
    { "u32",  "uint32", "struct_size",      ""   },
    { "i32",  "int32",  "screen_w",         ""   },
    { "i32",  "int32",  "screen_h",         ""   },
    { "f32",  "float",  "dt",               ""   },
    { "u64",  "uint64", "time_ns",          ""   },
    { "f32",  "float",  "mouse_x",          ""   },
    { "f32",  "float",  "mouse_y",          ""   },
    { "f32",  "float",  "mouse_dx",         ""   },
    { "f32",  "float",  "mouse_dy",         ""   },
    { "f32",  "float",  "wheel_x",          ""   },
    { "f32",  "float",  "wheel_y",          ""   },
    { "f32",  "float",  "scroll_lines",     ""   },
    { "u32",  "uint32", "keys_held",        "[4]" },
    { "u32",  "uint32", "keys_went_down",   "[4]" },
    { "u32",  "uint32", "keys_went_up",     "[4]" },
    { "u32",  "uint32", "keys_repeat",      "[4]" },
    { "u32",  "uint32", "mouse_held",       ""   },
    { "u32",  "uint32", "mouse_went_down",  ""   },
    { "u32",  "uint32", "mouse_went_up",    ""   },
    { "u32",  "uint32", "modifiers",        ""   },
    { "u8",   "uint8",  "text",             "[256]" },
    { "u32",  "uint32", "text_len",         ""   },
    { "u8",   "uint8",  "has_events",       ""   },
    { "u8",   "uint8",  "resized",          ""   },
    { "u8",   "uint8",  "nav_back",         ""   },
    { "u8",   "uint8",  "nav_forward",      ""   },
    { "u8",   "uint8",  "font_inc",         ""   },
    { "u8",   "uint8",  "font_dec",         ""   },
    { "u8",   "uint8",  "font_reset",       ""   },
    { "u8",   "uint8",  "reserved",         "[1]" },
};

#define INPUT_SCHEMA_FIELD_COUNT ((int)(sizeof(INPUT_SCHEMA_FIELDS) / sizeof(INPUT_SCHEMA_FIELDS[0])))

/* Renders "typedef struct { ... } FrameInput;" for marshal_parser_from_c_code.
   Caller frees. Returns NULL on overflow. */
static inline char *input_schema_render(void) {
    char buf[4096];
    StrBuf sb = sb_from_buf(buf, sizeof(buf));
    sb_cstr(&sb, "typedef struct {\n");
    for (int i = 0; i < INPUT_SCHEMA_FIELD_COUNT; i++) {
        const InputSchemaField *f = &INPUT_SCHEMA_FIELDS[i];
        sb_cstr(&sb, "  ");
        sb_cstr(&sb, f->dec_type);
        sb_char(&sb, ' ');
        sb_cstr(&sb, f->name);
        sb_cstr(&sb, f->array);
        sb_cstr(&sb, ";\n");
        if (sb.len + 1 >= sb.cap) return NULL;
    }
    sb_cstr(&sb, "} FrameInput;\n");
    if (sb.len + 1 >= sb.cap) return NULL;
    extern void *os_mem_alloc(usize size);
    char *out = (char *)os_mem_alloc((usize)sb.len + 1);
    if (!out) return NULL;
    MemoryCopy(out, buf, sb.len + 1);
    return out;
}

/* True iff packed Marshal size equals the C sizeof. Guards the
   alignment-free layout rule (packed == C iff no padding anywhere). */
static inline unsigned int input_schema_packed_size(void) {
    unsigned int packed = 0;
    for (int i = 0; i < INPUT_SCHEMA_FIELD_COUNT; i++) {
        const InputSchemaField *f = &INPUT_SCHEMA_FIELDS[i];
        s8 ty = s8_from_cstr(f->dec_type);
        unsigned int elem;
        if (s8_eq(ty, s8_lit("uint64")) || s8_eq(ty, s8_lit("int64"))) elem = 8;
        else if (s8_eq(ty, s8_lit("uint8")) || s8_eq(ty, s8_lit("int8"))) elem = 1;
        else elem = 4; /* uint32/int32/float */
        unsigned int count = 1;
        if (f->array[0] == '[') {
            unsigned int n = 0;
            for (const char *p = f->array + 1; *p >= '0' && *p <= '9'; p++) n = n * 10u + (unsigned int)(*p - '0');
            count = n;
        }
        packed += elem * count;
    }
    return packed;
}

static inline int input_schema_layout_matches(unsigned int c_sizeof) {
    return input_schema_packed_size() == c_sizeof;
}

#endif /* HOST_INPUT_SCHEMA_H */
