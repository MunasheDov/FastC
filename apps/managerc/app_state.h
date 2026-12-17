typedef struct {
    uint8 path[256];
    int32 files_offset;
    int32 source_offset;
    int32 cursor;
    int32 modal;
    int32 choice;
    int32 pending;
    int32 failed;
    int32 reserved;
    uint64 open_revision;
} AppState;
