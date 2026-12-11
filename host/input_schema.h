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
    { "U32",  "uint32", "struct_size",      ""   },
    { "S32",  "int32",  "screen_w",         ""   },
    { "S32",  "int32",  "screen_h",         ""   },
    { "F32",  "float",  "dt",               ""   },
    { "U64",  "uint64", "time_ns",          ""   },
    { "F32",  "float",  "mouse_x",          ""   },
    { "F32",  "float",  "mouse_y",          ""   },
    { "F32",  "float",  "mouse_dx",         ""   },
    { "F32",  "float",  "mouse_dy",         ""   },
    { "F32",  "float",  "wheel_x",          ""   },
    { "F32",  "float",  "wheel_y",          ""   },
    { "U32",  "uint32", "keys_held",        "[4]" },
    { "U32",  "uint32", "keys_went_down",   "[4]" },
    { "U32",  "uint32", "keys_went_up",     "[4]" },
    { "U32",  "uint32", "keys_repeat",      "[4]" },
    { "U32",  "uint32", "mouse_held",       ""   },
    { "U32",  "uint32", "mouse_went_down",  ""   },
    { "U32",  "uint32", "mouse_went_up",    ""   },
    { "U32",  "uint32", "modifiers",        ""   },
    { "U8",   "uint8",  "text",             "[64]" },
    { "U32",  "uint32", "text_len",         ""   },
    { "U8",   "uint8",  "has_events",       ""   },
    { "U8",   "uint8",  "resized",          ""   },
    { "U8",   "uint8",  "nav_back",         ""   },
    { "U8",   "uint8",  "nav_forward",      ""   },
    { "U8",   "uint8",  "font_inc",         ""   },
    { "U8",   "uint8",  "font_dec",         ""   },
    { "U8",   "uint8",  "font_reset",       ""   },
    { "U8",   "uint8",  "reserved",         "[5]" },
};

#define INPUT_SCHEMA_FIELD_COUNT ((int)(sizeof(INPUT_SCHEMA_FIELDS) / sizeof(INPUT_SCHEMA_FIELDS[0])))

/* Renders "typedef struct { ... } FrameInput;" for marshal_parser_from_c_code.
   Caller frees. Returns NULL on overflow. */
static inline char *input_schema_render(void) {
    char buf[4096];
    int off = 0;
    off += snprintf(buf + off, sizeof(buf) - (size_t)off, "typedef struct {\n");
    for (int i = 0; i < INPUT_SCHEMA_FIELD_COUNT; i++) {
        const InputSchemaField *f = &INPUT_SCHEMA_FIELDS[i];
        off += snprintf(buf + off, sizeof(buf) - (size_t)off, "  %s %s%s;\n",
                        f->dec_type, f->name, f->array);
        if (off < 0 || (size_t)off >= sizeof(buf)) return NULL;
    }
    off += snprintf(buf + off, sizeof(buf) - (size_t)off, "} FrameInput;\n");
    if (off < 0 || (size_t)off >= sizeof(buf)) return NULL;
    char *out = (char *)malloc((size_t)off + 1);
    if (!out) return NULL;
    memcpy(out, buf, (size_t)off + 1);
    return out;
}

/* True iff packed Marshal size equals the C sizeof. Guards the
   alignment-free layout rule (packed == C iff no padding anywhere). */
static inline unsigned int input_schema_packed_size(void) {
    unsigned int packed = 0;
    for (int i = 0; i < INPUT_SCHEMA_FIELD_COUNT; i++) {
        const InputSchemaField *f = &INPUT_SCHEMA_FIELDS[i];
        unsigned int elem;
        if (strcmp(f->dec_type, "uint64") == 0 || strcmp(f->dec_type, "int64") == 0) elem = 8;
        else if (strcmp(f->dec_type, "uint8") == 0 || strcmp(f->dec_type, "int8") == 0) elem = 1;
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
