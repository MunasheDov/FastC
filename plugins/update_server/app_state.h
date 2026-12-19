typedef struct {
    int  port_loaded;
    int  target_idx;
    int  scroll_y;
    char port_buf[16];
    char pub_version[32];
    char pub_notes[128];
    char new_user_name[48];
} AppState;
