#ifndef FASTC_SCHEMA_H
#define FASTC_SCHEMA_H

#include "os.h"

enum {
    FC_SCHEMA_MAX_FIELDS        = 2048,
    FC_SCHEMA_MAX_STRUCTS       = 64,
    FC_SCHEMA_MAX_DEFINES       = 128,
    FC_SCHEMA_MAX_BYTES         = 16u * 1024u * 1024u,
    FC_SCHEMA_MAX_PATH          = 128,
    FC_SCHEMA_MAX_DEPTH         = 8,
    FC_SCHEMA_MAX_MIGRATE_STEPS = 32,
    FC_SCHEMA_MAX_ALIASES       = 64,
};

enum {
    FC_WIRE_MAGIC_0      = 'F',
    FC_WIRE_MAGIC_1      = 'C',
    FC_WIRE_MAGIC_2      = 'S',
    FC_WIRE_MAGIC_3      = 'C',
    FC_WIRE_VER          = 1,
    FC_WIRE_HEADER_BYTES = 32,
    FC_WIRE_HAS_TABLE    = 1u << 0,
    FC_WIRE_NATIVE_FAST  = 1u << 1,
};

typedef enum {
    FC_TYPE_NONE = 0,
    FC_TYPE_U8   = 1,
    FC_TYPE_U16  = 2,
    FC_TYPE_U32  = 3,
    FC_TYPE_U64  = 4,
    FC_TYPE_I8   = 5,
    FC_TYPE_I16  = 6,
    FC_TYPE_I32  = 7,
    FC_TYPE_I64  = 8,
    FC_TYPE_F32  = 9,
    FC_TYPE_F64  = 10,
    FC_TYPE_B32  = 11,
    FC_TYPE_CHAR = 12,
    FC_TYPE_BOOL = 13,
} FcTypeId;

typedef struct {
    char     path[FC_SCHEMA_MAX_PATH];
    u64      path_hash;
    char     alias_from[FC_SCHEMA_MAX_PATH];
    u64      alias_hash;
    FcTypeId type;
    u32      count;
    u32      elem_size;
    u32      offset;
    u32      byte_size;
    u32      wire_offset;
} FcField;

typedef struct {
    char     name[64];
    u64      schema_id;
    u32      schema_ver;
    u64      schema_hash;
    u32      struct_size;
    u32      struct_align;
    u32      wire_payload_bytes;
    u32      field_count;
    FcField *fields;
} FcSchema;

typedef struct {
    u8  magic[4];
    u16 wire_ver;
    u16 flags;
    u64 schema_id;
    u32 schema_ver;
    u64 schema_hash;
    u32 crc32;
} FcWireHeader;

typedef struct {
    const char *old_path;
    const char *new_path;
} FcFieldAlias;

typedef struct {
    char     path[FC_SCHEMA_MAX_PATH];
    u64      path_hash;
    FcTypeId type;
    u32      count;
    u32      elem_size;
    u32      byte_size;
    u8      *data;
} FcDocField;

typedef struct {
    u64         schema_id;
    u32         schema_ver;
    u32         field_count;
    u32         field_cap;
    FcDocField *fields;
} FcDoc;

typedef b32 (*FcMigrateStepFn)(FcDoc *doc, void *user_ctx);

typedef struct {
    u32             from_ver;
    u32             to_ver;
    FcMigrateStepFn fn;
    void           *user_ctx;
} FcMigrateStep;

typedef struct {
    const FcFieldAlias  *aliases;
    u32                  alias_count;
    const FcMigrateStep *steps;
    u32                  step_count;
    b32                  reject_non_finite_floats;
} FcMigrateOpts;

/* Type helpers */
u32         fc_type_size(FcTypeId t);
u32         fc_type_align(FcTypeId t);
const char *fc_type_name(FcTypeId t);
b32         fc_type_is_valid(FcTypeId t);
u32         fc_crc32(const void *data, usize len);

/* C11 Flat-POD Parser & Lifecycle */
b32  fc_schema_parse_c(const char *src, usize src_len,
                       const char *root_struct_or_null,
                       FcSchema *out, char *err, usize err_cap);
void fc_schema_free(FcSchema *s);
const FcField *fc_schema_find_field(const FcSchema *s, const char *path);

/* Inspection, Dump, Diff & Fault Lookup (OutBuf-direct, zero FILE *) */
void fc_schema_dump(const FcSchema *s, const void *state, usize state_bytes,
                    const char *filter_or_null, OutBuf *out);
void fc_schema_diff(const FcSchema *s, const void *prev, const void *cur,
                    usize state_bytes, OutBuf *out);
b32  fc_schema_describe_offset(const FcSchema *s, usize offset,
                               char *name_out, usize name_cap,
                               usize *field_off_out, usize *field_size_out);
b32  fc_schema_has_non_finite(const FcSchema *s, const void *state, usize state_bytes);

/* Intermediate Migration Document (for Tier 3 hooks) */
void        fc_doc_free(FcDoc *doc);
FcDocField *fc_doc_find(FcDoc *doc, const char *path);
b32         fc_doc_rename(FcDoc *doc, const char *old_path, const char *new_path);
b32         fc_doc_get_i64(const FcDoc *doc, const char *path, i64 *out_value);
b32         fc_doc_set_i64(FcDoc *doc, const char *path, FcTypeId type, i64 value);
b32         fc_doc_get_f64(const FcDoc *doc, const char *path, f64 *out_value);
b32         fc_doc_set_f64(FcDoc *doc, const char *path, FcTypeId type, f64 value);
b32         fc_doc_get_cstr(const FcDoc *doc, const char *path, char *out, usize cap);
b32         fc_doc_set_cstr(FcDoc *doc, const char *path, u32 max_count, const char *str);

/* Portable Self-Describing FCSC v1 Binary Codec & Validation */
b32 fc_schema_pack(const FcSchema *s, const void *state, usize state_bytes, OutBuf *out);
b32 fc_schema_validate_blob(const u8 *blob, usize blob_len,
                            FcWireHeader *hdr_out, char *err, usize err_cap);
b32 fc_schema_unpack(const FcSchema *dst_schema, const u8 *blob, usize blob_len,
                     void *dst_state, usize dst_bytes,
                     const FcMigrateOpts *opts_or_null,
                     char *err, usize err_cap);

/* Direct in-memory hot-reload migration (zero wire encode/decode overhead) */
b32 fc_schema_migrate_mem(const FcSchema *src_schema, const void *src_state, usize src_bytes,
                          const FcSchema *dst_schema, void *dst_state, usize dst_bytes,
                          const FcMigrateOpts *opts_or_null);

/* Unified INI Text Projection & Rollback-Safe Backup */
b32 fc_schema_save_ini(const FcSchema *s, const void *state, usize state_bytes,
                       const char *existing_text_or_null, OutBuf *out);
b32 fc_schema_load_ini(const FcSchema *s, const char *text, usize text_len,
                       void *dst_state, usize dst_bytes,
                       u32 *out_loaded_ver, const FcMigrateOpts *opts_or_null);
b32 fc_schema_backup_versioned(const char *file_path, u32 old_ver);

#endif /* FASTC_SCHEMA_H */
