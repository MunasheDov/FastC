#include "mpris_linux.h"

#if defined(__linux__) || defined(__FreeBSD__)

#include "os.h"

/* Loaded dynamically via libdl so FastC has zero link-time dependency on libdbus. */
extern void *dlopen(const char *filename, i32 flags);

#define MPRIS_RTLD_LAZY 1

#define MPRIS_OBJ_PATH   "/org/mpris/MediaPlayer2"
#define MPRIS_IFACE_ROOT "org.mpris.MediaPlayer2"
#define MPRIS_IFACE_PLYR "org.mpris.MediaPlayer2.Player"
#define MPRIS_IFACE_PROP "org.freedesktop.DBus.Properties"
#define MPRIS_IFACE_INTR "org.freedesktop.DBus.Introspectable"

#define MPRIS_DBUS_ERR_INVALID_ARGS "org.freedesktop.DBus.Error.InvalidArgs"
#define MPRIS_DBUS_ERR_UNKNOWN_IF   "org.freedesktop.DBus.Error.UnknownInterface"
#define MPRIS_DBUS_ERR_UNKNOWN_PROP "org.freedesktop.DBus.Error.UnknownProperty"
#define MPRIS_DBUS_ERR_READ_ONLY    "org.freedesktop.DBus.Error.PropertyReadOnly"
#define MPRIS_DBUS_ERR_FAILED       "org.freedesktop.DBus.Error.Failed"

#define MPRIS_DBUS_DISPATCH_DATA_REMAINS 0

#define MPRIS_DBUS_BUS_SESSION                 0
#define MPRIS_DBUS_HANDLER_RESULT_HANDLED      0
#define MPRIS_DBUS_HANDLER_RESULT_NOT_HANDLED  1
#define MPRIS_DBUS_NAME_FLAG_DO_NOT_QUEUE      4
#define MPRIS_DBUS_REQ_REPLY_PRIMARY_OWNER     1
#define MPRIS_DBUS_REQ_REPLY_ALREADY_OWNER     4

#define MPRIS_DBUS_TYPE_INVALID     0
#define MPRIS_DBUS_TYPE_BOOLEAN     ((i32)'b')
#define MPRIS_DBUS_TYPE_INT64       ((i32)'x')
#define MPRIS_DBUS_TYPE_DOUBLE      ((i32)'d')
#define MPRIS_DBUS_TYPE_STRING      ((i32)'s')
#define MPRIS_DBUS_TYPE_OBJECT_PATH ((i32)'o')
#define MPRIS_DBUS_TYPE_ARRAY       ((i32)'a')
#define MPRIS_DBUS_TYPE_VARIANT     ((i32)'v')
#define MPRIS_DBUS_TYPE_DICT_ENTRY  ((i32)'e')

typedef struct MprisDBusConn MprisDBusConn;
typedef struct MprisDBusMsg  MprisDBusMsg;

/* ABI-compatible mirror of libdbus 1.x DBusError. */
typedef struct {
    const char *name;
    const char *message;
    u32         dummy1 : 1;
    u32         dummy2 : 1;
    u32         dummy3 : 1;
    u32         dummy4 : 1;
    u32         dummy5 : 1;
    void       *padding1;
} MprisDBusError;

/* ABI-compatible mirror of libdbus 1.x DBusMessageIter. */
typedef struct {
    void *dummy1;
    void *dummy2;
    u32   dummy3;
    i32   dummy4;
    i32   dummy5;
    i32   dummy6;
    i32   dummy7;
    i32   dummy8;
    i32   dummy9;
    i32   dummy10;
    i32   dummy11;
    i32   pad1;
    void *pad2;
    void *pad3;
} MprisDBusMessageIter;

typedef void (*MprisUnregFn)(MprisDBusConn *conn, void *user_data);
typedef i32  (*MprisMsgFn)(MprisDBusConn *conn, MprisDBusMsg *msg, void *user_data);

/* ABI-compatible mirror of libdbus 1.x DBusObjectPathVTable. */
typedef struct {
    MprisUnregFn unregister_function;
    MprisMsgFn   message_function;
    void (*dbus_internal_pad1)(void *);
    void (*dbus_internal_pad2)(void *);
    void (*dbus_internal_pad3)(void *);
    void (*dbus_internal_pad4)(void *);
} MprisDBusObjectPathVTable;

typedef struct {
    void (*error_init)(MprisDBusError *error);
    u32  (*error_is_set)(const MprisDBusError *error);
    void (*error_free)(MprisDBusError *error);

    MprisDBusConn *(*bus_get_private)(i32 type, MprisDBusError *error);
    i32  (*bus_request_name)(MprisDBusConn *conn, const char *name, u32 flags, MprisDBusError *error);
    i32  (*bus_release_name)(MprisDBusConn *conn, const char *name, MprisDBusError *error);

    void (*conn_set_exit_on_disconnect)(MprisDBusConn *conn, u32 exit_on_disconnect);
    u32  (*conn_try_register_object_path)(MprisDBusConn *conn, const char *path,
                                          const MprisDBusObjectPathVTable *vtable,
                                          void *user_data, MprisDBusError *error);
    u32  (*conn_unregister_object_path)(MprisDBusConn *conn, const char *path);
    u32  (*conn_read_write_dispatch)(MprisDBusConn *conn, i32 timeout_ms);
    i32  (*conn_get_dispatch_status)(MprisDBusConn *conn);
    i32  (*conn_dispatch)(MprisDBusConn *conn);
    u32  (*conn_send)(MprisDBusConn *conn, MprisDBusMsg *msg, u32 *serial);
    void (*conn_flush)(MprisDBusConn *conn);
    void (*conn_close)(MprisDBusConn *conn);
    void (*conn_unref)(MprisDBusConn *conn);

    u32           (*msg_is_method_call)(MprisDBusMsg *msg, const char *iface, const char *method);
    MprisDBusMsg *(*msg_new_method_return)(MprisDBusMsg *method_call);
    MprisDBusMsg *(*msg_new_error)(MprisDBusMsg *reply_to, const char *name, const char *text);
    MprisDBusMsg *(*msg_new_signal)(const char *path, const char *iface, const char *name);
    void          (*msg_unref)(MprisDBusMsg *msg);

    u32  (*iter_init)(MprisDBusMsg *msg, MprisDBusMessageIter *iter);
    i32  (*iter_get_arg_type)(MprisDBusMessageIter *iter);
    void (*iter_get_basic)(MprisDBusMessageIter *iter, void *value);
    u32  (*iter_next)(MprisDBusMessageIter *iter);
    void (*iter_init_append)(MprisDBusMsg *msg, MprisDBusMessageIter *iter);
    u32  (*iter_append_basic)(MprisDBusMessageIter *iter, i32 type, const void *value);
    u32  (*iter_open_container)(MprisDBusMessageIter *iter, i32 type, const char *contained_sig,
                                MprisDBusMessageIter *sub);
    u32  (*iter_close_container)(MprisDBusMessageIter *iter, MprisDBusMessageIter *sub);
    void (*iter_abandon_container)(MprisDBusMessageIter *iter, MprisDBusMessageIter *sub);
} MprisDBusApi;

typedef struct {
    b32            active;
    void          *lib;
    MprisDBusApi   api;
    MprisDBusConn *conn;
    MprisCallbacks cb;
    char           bus_name[128];
    char           identity[128];

    b32 has_track;
    b32 playing;
    b32 paused;
    b32 can_nav;
    u64 track_hash;
    f64 duration_sec;
    f64 position_sec;
    char title[256];
    char artist[256];
} MprisCtx;

global MprisCtx g_mpris;

global const char g_mpris_introspect_xml[] =
    "<!DOCTYPE node PUBLIC \"-//freedesktop//DTD D-BUS Object Introspection 1.0//EN\"\n"
    " \"http://www.freedesktop.org/standards/dbus/1.0/introspect.dtd\">\n"
    "<node>\n"
    "  <interface name=\"org.freedesktop.DBus.Introspectable\">\n"
    "    <method name=\"Introspect\">\n"
    "      <arg name=\"xml_data\" type=\"s\" direction=\"out\"/>\n"
    "    </method>\n"
    "  </interface>\n"
    "  <interface name=\"org.freedesktop.DBus.Properties\">\n"
    "    <method name=\"Get\">\n"
    "      <arg name=\"interface_name\" type=\"s\" direction=\"in\"/>\n"
    "      <arg name=\"property_name\" type=\"s\" direction=\"in\"/>\n"
    "      <arg name=\"value\" type=\"v\" direction=\"out\"/>\n"
    "    </method>\n"
    "    <method name=\"GetAll\">\n"
    "      <arg name=\"interface_name\" type=\"s\" direction=\"in\"/>\n"
    "      <arg name=\"properties\" type=\"a{sv}\" direction=\"out\"/>\n"
    "    </method>\n"
    "    <method name=\"Set\">\n"
    "      <arg name=\"interface_name\" type=\"s\" direction=\"in\"/>\n"
    "      <arg name=\"property_name\" type=\"s\" direction=\"in\"/>\n"
    "      <arg name=\"value\" type=\"v\" direction=\"in\"/>\n"
    "    </method>\n"
    "  </interface>\n"
    "  <interface name=\"org.mpris.MediaPlayer2\">\n"
    "    <method name=\"Raise\"/>\n"
    "    <method name=\"Quit\"/>\n"
    "    <property name=\"CanQuit\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanRaise\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"HasTrackList\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"Identity\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"SupportedUriSchemes\" type=\"as\" access=\"read\"/>\n"
    "    <property name=\"SupportedMimeTypes\" type=\"as\" access=\"read\"/>\n"
    "  </interface>\n"
    "  <interface name=\"org.mpris.MediaPlayer2.Player\">\n"
    "    <method name=\"Next\"/>\n"
    "    <method name=\"Previous\"/>\n"
    "    <method name=\"Pause\"/>\n"
    "    <method name=\"PlayPause\"/>\n"
    "    <method name=\"Stop\"/>\n"
    "    <method name=\"Play\"/>\n"
    "    <property name=\"PlaybackStatus\" type=\"s\" access=\"read\"/>\n"
    "    <property name=\"Rate\" type=\"d\" access=\"read\"/>\n"
    "    <property name=\"Metadata\" type=\"a{sv}\" access=\"read\"/>\n"
    "    <property name=\"Volume\" type=\"d\" access=\"read\"/>\n"
    "    <property name=\"Position\" type=\"x\" access=\"read\"/>\n"
    "    <property name=\"CanGoNext\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanGoPrevious\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanPlay\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanPause\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanSeek\" type=\"b\" access=\"read\"/>\n"
    "    <property name=\"CanControl\" type=\"b\" access=\"read\"/>\n"
    "  </interface>\n"
    "</node>\n";

internal void mpris_copy_utf8_safe(char *dst, usize cap, const char *src) {
    if (!dst || cap == 0) return;
    if (!src) {
        dst[0] = '\0';
        return;
    }
    usize limit = cap - 1;
    usize i = 0;
    usize w = 0;
    while (src[i] != '\0' && w < limit) {
        u8 b0 = (u8)src[i];
        if (b0 < 0x80u) {
            dst[w++] = (char)b0;
            i += 1;
            continue;
        }
        if ((b0 & 0xE0u) == 0xC0u) {
            u8 b1 = (u8)src[i + 1];
            if (b0 >= 0xC2u && (b1 & 0xC0u) == 0x80u) {
                if (w + 2 > limit) break;
                dst[w++] = (char)b0;
                dst[w++] = (char)b1;
                i += 2;
                continue;
            }
            dst[w++] = '?';
            i += 1;
            continue;
        }
        if ((b0 & 0xF0u) == 0xE0u) {
            u8 b1 = (u8)src[i + 1];
            u8 b2 = (b1 != 0u) ? (u8)src[i + 2] : 0u;
            b32 ok_seq = ((b1 & 0xC0u) == 0x80u) && ((b2 & 0xC0u) == 0x80u);
            if (ok_seq) {
                u32 cp = ((u32)(b0 & 0x0Fu) << 12) |
                         ((u32)(b1 & 0x3Fu) << 6) |
                         (u32)(b2 & 0x3Fu);
                if (cp < 0x800u || (cp >= 0xD800u && cp <= 0xDFFFu)) ok_seq = 0;
            }
            if (ok_seq) {
                if (w + 3 > limit) break;
                dst[w++] = (char)b0;
                dst[w++] = (char)b1;
                dst[w++] = (char)b2;
                i += 3;
                continue;
            }
            dst[w++] = '?';
            i += 1;
            continue;
        }
        if ((b0 & 0xF8u) == 0xF0u) {
            u8 b1 = (u8)src[i + 1];
            u8 b2 = (b1 != 0u) ? (u8)src[i + 2] : 0u;
            u8 b3 = (b2 != 0u) ? (u8)src[i + 3] : 0u;
            b32 ok_seq = (b0 <= 0xF4u) &&
                         ((b1 & 0xC0u) == 0x80u) &&
                         ((b2 & 0xC0u) == 0x80u) &&
                         ((b3 & 0xC0u) == 0x80u);
            if (ok_seq) {
                u32 cp = ((u32)(b0 & 0x07u) << 18) |
                         ((u32)(b1 & 0x3Fu) << 12) |
                         ((u32)(b2 & 0x3Fu) << 6) |
                         (u32)(b3 & 0x3Fu);
                if (cp < 0x10000u || cp > 0x10FFFFu) ok_seq = 0;
            }
            if (ok_seq) {
                if (w + 4 > limit) break;
                dst[w++] = (char)b0;
                dst[w++] = (char)b1;
                dst[w++] = (char)b2;
                dst[w++] = (char)b3;
                i += 4;
                continue;
            }
            dst[w++] = '?';
            i += 1;
            continue;
        }
        dst[w++] = '?';
        i += 1;
    }
    dst[w] = '\0';
}

internal const char *mpris_playback_status(void) {
    if (g_mpris.has_track && g_mpris.playing && !g_mpris.paused) {
        return "Playing";
    }
    if (g_mpris.has_track && g_mpris.paused) {
        return "Paused";
    }
    return "Stopped";
}

internal i64 mpris_sec_to_us(f64 sec) {
    if (sec <= 0.0) return 0;
    return (i64)(sec * 1000000.0);
}

internal b32 mpris_load_sym(void *lib, void **out, const char *name) {
    void *sym = os_lib_sym(lib, name);
    if (!sym) return 0;
    *out = sym;
    return 1;
}

internal b32 mpris_load_dbus(void) {
    void *lib = dlopen("libdbus-1.so.3", MPRIS_RTLD_LAZY);
    if (!lib) lib = dlopen("libdbus-1.so", MPRIS_RTLD_LAZY);
    if (!lib) return 0;

    MprisDBusApi *a = &g_mpris.api;
    b32 ok = 1;
    ok = ok && mpris_load_sym(lib, (void **)&a->error_init, "dbus_error_init");
    ok = ok && mpris_load_sym(lib, (void **)&a->error_is_set, "dbus_error_is_set");
    ok = ok && mpris_load_sym(lib, (void **)&a->error_free, "dbus_error_free");
    ok = ok && mpris_load_sym(lib, (void **)&a->bus_get_private, "dbus_bus_get_private");
    ok = ok && mpris_load_sym(lib, (void **)&a->bus_request_name, "dbus_bus_request_name");
    ok = ok && mpris_load_sym(lib, (void **)&a->bus_release_name, "dbus_bus_release_name");
    ok = ok && mpris_load_sym(lib, (void **)&a->conn_set_exit_on_disconnect, "dbus_connection_set_exit_on_disconnect");
    ok = ok && mpris_load_sym(lib, (void **)&a->conn_try_register_object_path, "dbus_connection_try_register_object_path");
    ok = ok && mpris_load_sym(lib, (void **)&a->conn_unregister_object_path, "dbus_connection_unregister_object_path");
    ok = ok && mpris_load_sym(lib, (void **)&a->conn_read_write_dispatch, "dbus_connection_read_write_dispatch");
    (void)mpris_load_sym(lib, (void **)&a->conn_get_dispatch_status, "dbus_connection_get_dispatch_status");
    (void)mpris_load_sym(lib, (void **)&a->conn_dispatch, "dbus_connection_dispatch");
    ok = ok && mpris_load_sym(lib, (void **)&a->conn_send, "dbus_connection_send");
    ok = ok && mpris_load_sym(lib, (void **)&a->conn_flush, "dbus_connection_flush");
    ok = ok && mpris_load_sym(lib, (void **)&a->conn_close, "dbus_connection_close");
    ok = ok && mpris_load_sym(lib, (void **)&a->conn_unref, "dbus_connection_unref");
    ok = ok && mpris_load_sym(lib, (void **)&a->msg_is_method_call, "dbus_message_is_method_call");
    ok = ok && mpris_load_sym(lib, (void **)&a->msg_new_method_return, "dbus_message_new_method_return");
    ok = ok && mpris_load_sym(lib, (void **)&a->msg_new_error, "dbus_message_new_error");
    ok = ok && mpris_load_sym(lib, (void **)&a->msg_new_signal, "dbus_message_new_signal");
    ok = ok && mpris_load_sym(lib, (void **)&a->msg_unref, "dbus_message_unref");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_init, "dbus_message_iter_init");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_get_arg_type, "dbus_message_iter_get_arg_type");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_get_basic, "dbus_message_iter_get_basic");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_next, "dbus_message_iter_next");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_init_append, "dbus_message_iter_init_append");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_append_basic, "dbus_message_iter_append_basic");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_open_container, "dbus_message_iter_open_container");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_close_container, "dbus_message_iter_close_container");
    ok = ok && mpris_load_sym(lib, (void **)&a->iter_abandon_container, "dbus_message_iter_abandon_container");

    if (!ok) {
        MemoryZeroStruct(a);
        os_lib_close(lib);
        return 0;
    }
    g_mpris.lib = lib;
    return 1;
}

internal b32 mpris_append_variant_basic(MprisDBusMessageIter *parent, const char *sig, i32 type, const void *val) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter v;
    if (!a->iter_open_container(parent, MPRIS_DBUS_TYPE_VARIANT, sig, &v)) return 0;
    if (!a->iter_append_basic(&v, type, val)) {
        a->iter_abandon_container(parent, &v);
        return 0;
    }
    return a->iter_close_container(parent, &v) != 0;
}

internal b32 mpris_append_dict_basic(MprisDBusMessageIter *dict, const char *key,
                                     const char *sig, i32 type, const void *val) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter entry;
    if (!a->iter_open_container(dict, MPRIS_DBUS_TYPE_DICT_ENTRY, NULL, &entry)) return 0;
    if (!a->iter_append_basic(&entry, MPRIS_DBUS_TYPE_STRING, &key) ||
        !mpris_append_variant_basic(&entry, sig, type, val)) {
        a->iter_abandon_container(dict, &entry);
        return 0;
    }
    return a->iter_close_container(dict, &entry) != 0;
}

internal b32 mpris_append_dict_empty_str_array(MprisDBusMessageIter *dict, const char *key) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter entry;
    MprisDBusMessageIter v;
    MprisDBusMessageIter arr;
    if (!a->iter_open_container(dict, MPRIS_DBUS_TYPE_DICT_ENTRY, NULL, &entry)) return 0;
    if (!a->iter_append_basic(&entry, MPRIS_DBUS_TYPE_STRING, &key) ||
        !a->iter_open_container(&entry, MPRIS_DBUS_TYPE_VARIANT, "as", &v)) {
        a->iter_abandon_container(dict, &entry);
        return 0;
    }
    if (!a->iter_open_container(&v, MPRIS_DBUS_TYPE_ARRAY, "s", &arr)) {
        a->iter_abandon_container(&entry, &v);
        a->iter_abandon_container(dict, &entry);
        return 0;
    }
    if (!a->iter_close_container(&v, &arr) ||
        !a->iter_close_container(&entry, &v)) {
        return 0;
    }
    return a->iter_close_container(dict, &entry) != 0;
}

internal b32 mpris_append_dict_single_str_array(MprisDBusMessageIter *dict, const char *key, const char *item) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter entry;
    MprisDBusMessageIter v;
    MprisDBusMessageIter arr;
    if (!a->iter_open_container(dict, MPRIS_DBUS_TYPE_DICT_ENTRY, NULL, &entry)) return 0;
    if (!a->iter_append_basic(&entry, MPRIS_DBUS_TYPE_STRING, &key) ||
        !a->iter_open_container(&entry, MPRIS_DBUS_TYPE_VARIANT, "as", &v)) {
        a->iter_abandon_container(dict, &entry);
        return 0;
    }
    if (!a->iter_open_container(&v, MPRIS_DBUS_TYPE_ARRAY, "s", &arr)) {
        a->iter_abandon_container(&entry, &v);
        a->iter_abandon_container(dict, &entry);
        return 0;
    }
    if (!a->iter_append_basic(&arr, MPRIS_DBUS_TYPE_STRING, &item)) {
        a->iter_abandon_container(&v, &arr);
        a->iter_abandon_container(&entry, &v);
        a->iter_abandon_container(dict, &entry);
        return 0;
    }
    if (!a->iter_close_container(&v, &arr) ||
        !a->iter_close_container(&entry, &v)) {
        return 0;
    }
    return a->iter_close_container(dict, &entry) != 0;
}

internal b32 mpris_append_metadata_dict(MprisDBusMessageIter *parent) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter meta;
    if (!a->iter_open_container(parent, MPRIS_DBUS_TYPE_ARRAY, "{sv}", &meta)) return 0;

    if (g_mpris.has_track) {
        char track_id_buf[96];
        cstr_fmt(track_id_buf, sizeof(track_id_buf), "/org/mpris/MediaPlayer2/Track/%016llx",
                 (u64)g_mpris.track_hash);
        const char *track_id = track_id_buf;
        if (!mpris_append_dict_basic(&meta, "mpris:trackid", "o", MPRIS_DBUS_TYPE_OBJECT_PATH, &track_id)) {
            a->iter_abandon_container(parent, &meta);
            return 0;
        }
        if (g_mpris.title[0] != '\0') {
            const char *title = g_mpris.title;
            if (!mpris_append_dict_basic(&meta, "xesam:title", "s", MPRIS_DBUS_TYPE_STRING, &title)) {
                a->iter_abandon_container(parent, &meta);
                return 0;
            }
        }
        if (g_mpris.artist[0] != '\0') {
            if (!mpris_append_dict_single_str_array(&meta, "xesam:artist", g_mpris.artist)) {
                a->iter_abandon_container(parent, &meta);
                return 0;
            }
        }
        i64 len_us = mpris_sec_to_us(g_mpris.duration_sec);
        if (len_us > 0) {
            if (!mpris_append_dict_basic(&meta, "mpris:length", "x", MPRIS_DBUS_TYPE_INT64, &len_us)) {
                a->iter_abandon_container(parent, &meta);
                return 0;
            }
        }
    }

    return a->iter_close_container(parent, &meta) != 0;
}

internal b32 mpris_append_metadata_variant(MprisDBusMessageIter *parent) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter v;
    if (!a->iter_open_container(parent, MPRIS_DBUS_TYPE_VARIANT, "a{sv}", &v)) return 0;
    if (!mpris_append_metadata_dict(&v)) {
        a->iter_abandon_container(parent, &v);
        return 0;
    }
    return a->iter_close_container(parent, &v) != 0;
}

internal b32 mpris_append_dict_metadata(MprisDBusMessageIter *dict) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter entry;
    const char *key = "Metadata";
    if (!a->iter_open_container(dict, MPRIS_DBUS_TYPE_DICT_ENTRY, NULL, &entry)) return 0;
    if (!a->iter_append_basic(&entry, MPRIS_DBUS_TYPE_STRING, &key) ||
        !mpris_append_metadata_variant(&entry)) {
        a->iter_abandon_container(dict, &entry);
        return 0;
    }
    return a->iter_close_container(dict, &entry) != 0;
}

internal b32 mpris_append_player_props(MprisDBusMessageIter *dict, b32 include_all, b32 include_meta) {
    const char *status = mpris_playback_status();
    u32 can_nav = g_mpris.can_nav ? 1u : 0u;
    u32 can_play = g_mpris.has_track ? 1u : 0u;
    u32 can_pause = g_mpris.has_track ? 1u : 0u;
    u32 can_seek = 0u;
    u32 can_control = 1u;
    f64 volume = 1.0;
    f64 rate = 1.0;
    i64 pos_us = mpris_sec_to_us(g_mpris.position_sec);

    if (!mpris_append_dict_basic(dict, "PlaybackStatus", "s", MPRIS_DBUS_TYPE_STRING, &status)) return 0;
    if (!mpris_append_dict_basic(dict, "CanGoNext", "b", MPRIS_DBUS_TYPE_BOOLEAN, &can_nav)) return 0;
    if (!mpris_append_dict_basic(dict, "CanGoPrevious", "b", MPRIS_DBUS_TYPE_BOOLEAN, &can_nav)) return 0;
    if (!mpris_append_dict_basic(dict, "CanPlay", "b", MPRIS_DBUS_TYPE_BOOLEAN, &can_play)) return 0;
    if (!mpris_append_dict_basic(dict, "CanPause", "b", MPRIS_DBUS_TYPE_BOOLEAN, &can_pause)) return 0;
    if (include_meta && !mpris_append_dict_metadata(dict)) return 0;
    if (include_all) {
        if (!mpris_append_dict_basic(dict, "CanSeek", "b", MPRIS_DBUS_TYPE_BOOLEAN, &can_seek)) return 0;
        if (!mpris_append_dict_basic(dict, "CanControl", "b", MPRIS_DBUS_TYPE_BOOLEAN, &can_control)) return 0;
        if (!mpris_append_dict_basic(dict, "Position", "x", MPRIS_DBUS_TYPE_INT64, &pos_us)) return 0;
        if (!mpris_append_dict_basic(dict, "Volume", "d", MPRIS_DBUS_TYPE_DOUBLE, &volume)) return 0;
        if (!mpris_append_dict_basic(dict, "Rate", "d", MPRIS_DBUS_TYPE_DOUBLE, &rate)) return 0;
    }
    return 1;
}

internal b32 mpris_append_root_props(MprisDBusMessageIter *dict) {
    u32 can_quit = 0u;
    u32 can_raise = g_mpris.cb.on_raise ? 1u : 0u;
    u32 has_track_list = 0u;
    const char *id = g_mpris.identity;

    if (!mpris_append_dict_basic(dict, "CanQuit", "b", MPRIS_DBUS_TYPE_BOOLEAN, &can_quit)) return 0;
    if (!mpris_append_dict_basic(dict, "CanRaise", "b", MPRIS_DBUS_TYPE_BOOLEAN, &can_raise)) return 0;
    if (!mpris_append_dict_basic(dict, "HasTrackList", "b", MPRIS_DBUS_TYPE_BOOLEAN, &has_track_list)) return 0;
    if (!mpris_append_dict_basic(dict, "Identity", "s", MPRIS_DBUS_TYPE_STRING, &id)) return 0;
    if (!mpris_append_dict_empty_str_array(dict, "SupportedUriSchemes")) return 0;
    if (!mpris_append_dict_empty_str_array(dict, "SupportedMimeTypes")) return 0;
    return 1;
}

internal void mpris_send_and_unref(MprisDBusConn *conn, MprisDBusMsg *msg) {
    if (!msg) return;
    g_mpris.api.conn_send(conn, msg, NULL);
    g_mpris.api.msg_unref(msg);
}

internal void mpris_reply_empty(MprisDBusConn *conn, MprisDBusMsg *msg) {
    MprisDBusMsg *reply = g_mpris.api.msg_new_method_return(msg);
    mpris_send_and_unref(conn, reply);
}

internal void mpris_reply_error(MprisDBusConn *conn, MprisDBusMsg *msg, const char *err_name, const char *text) {
    MprisDBusMsg *reply = g_mpris.api.msg_new_error(msg, err_name, text);
    mpris_send_and_unref(conn, reply);
}

internal i32 mpris_handle_prop_get(MprisDBusConn *conn, MprisDBusMsg *msg) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter args;
    if (!a->iter_init(msg, &args) || a->iter_get_arg_type(&args) != MPRIS_DBUS_TYPE_STRING) {
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_INVALID_ARGS, "Expected interface name");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    const char *iface = NULL;
    a->iter_get_basic(&args, &iface);
    if (!a->iter_next(&args) || a->iter_get_arg_type(&args) != MPRIS_DBUS_TYPE_STRING) {
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_INVALID_ARGS, "Expected property name");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    const char *prop = NULL;
    a->iter_get_basic(&args, &prop);

    MprisDBusMsg *reply = a->msg_new_method_return(msg);
    if (!reply) return MPRIS_DBUS_HANDLER_RESULT_HANDLED;

    MprisDBusMessageIter out;
    a->iter_init_append(reply, &out);

    b32 ok = 0;
    b32 known_iface = 1;
    if (cstr_eq(iface, MPRIS_IFACE_ROOT)) {
        if (cstr_eq(prop, "Identity")) {
            const char *id = g_mpris.identity;
            ok = mpris_append_variant_basic(&out, "s", MPRIS_DBUS_TYPE_STRING, &id);
        } else if (cstr_eq(prop, "CanRaise")) {
            u32 v = g_mpris.cb.on_raise ? 1u : 0u;
            ok = mpris_append_variant_basic(&out, "b", MPRIS_DBUS_TYPE_BOOLEAN, &v);
        } else if (cstr_eq(prop, "CanQuit") || cstr_eq(prop, "HasTrackList")) {
            u32 v = 0u;
            ok = mpris_append_variant_basic(&out, "b", MPRIS_DBUS_TYPE_BOOLEAN, &v);
        } else if (cstr_eq(prop, "SupportedUriSchemes") || cstr_eq(prop, "SupportedMimeTypes")) {
            MprisDBusMessageIter v;
            MprisDBusMessageIter arr;
            if (a->iter_open_container(&out, MPRIS_DBUS_TYPE_VARIANT, "as", &v)) {
                if (a->iter_open_container(&v, MPRIS_DBUS_TYPE_ARRAY, "s", &arr)) {
                    ok = a->iter_close_container(&v, &arr) != 0 && a->iter_close_container(&out, &v) != 0;
                } else {
                    a->iter_abandon_container(&out, &v);
                }
            }
        }
    } else if (cstr_eq(iface, MPRIS_IFACE_PLYR)) {
        if (cstr_eq(prop, "PlaybackStatus")) {
            const char *status = mpris_playback_status();
            ok = mpris_append_variant_basic(&out, "s", MPRIS_DBUS_TYPE_STRING, &status);
        } else if (cstr_eq(prop, "Metadata")) {
            ok = mpris_append_metadata_variant(&out);
        } else if (cstr_eq(prop, "CanGoNext") || cstr_eq(prop, "CanGoPrevious")) {
            u32 v = g_mpris.can_nav ? 1u : 0u;
            ok = mpris_append_variant_basic(&out, "b", MPRIS_DBUS_TYPE_BOOLEAN, &v);
        } else if (cstr_eq(prop, "CanPlay") || cstr_eq(prop, "CanPause")) {
            u32 v = g_mpris.has_track ? 1u : 0u;
            ok = mpris_append_variant_basic(&out, "b", MPRIS_DBUS_TYPE_BOOLEAN, &v);
        } else if (cstr_eq(prop, "CanSeek")) {
            u32 v = 0u;
            ok = mpris_append_variant_basic(&out, "b", MPRIS_DBUS_TYPE_BOOLEAN, &v);
        } else if (cstr_eq(prop, "CanControl")) {
            u32 v = 1u;
            ok = mpris_append_variant_basic(&out, "b", MPRIS_DBUS_TYPE_BOOLEAN, &v);
        } else if (cstr_eq(prop, "Position")) {
            i64 pos_us = mpris_sec_to_us(g_mpris.position_sec);
            ok = mpris_append_variant_basic(&out, "x", MPRIS_DBUS_TYPE_INT64, &pos_us);
        } else if (cstr_eq(prop, "Volume") || cstr_eq(prop, "Rate")) {
            f64 v = 1.0;
            ok = mpris_append_variant_basic(&out, "d", MPRIS_DBUS_TYPE_DOUBLE, &v);
        }
    } else {
        known_iface = 0;
    }

    if (!ok) {
        a->msg_unref(reply);
        if (!known_iface) {
            mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_UNKNOWN_IF, "Unknown interface");
        } else {
            mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_UNKNOWN_PROP, "Unknown property");
        }
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    mpris_send_and_unref(conn, reply);
    return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
}

internal i32 mpris_handle_prop_get_all(MprisDBusConn *conn, MprisDBusMsg *msg) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMessageIter args;
    if (!a->iter_init(msg, &args) || a->iter_get_arg_type(&args) != MPRIS_DBUS_TYPE_STRING) {
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_INVALID_ARGS, "Expected interface name");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    const char *iface = NULL;
    a->iter_get_basic(&args, &iface);

    MprisDBusMsg *reply = a->msg_new_method_return(msg);
    if (!reply) {
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_FAILED, "Failed allocating reply");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    MprisDBusMessageIter out;
    MprisDBusMessageIter dict;
    a->iter_init_append(reply, &out);
    if (!a->iter_open_container(&out, MPRIS_DBUS_TYPE_ARRAY, "{sv}", &dict)) {
        a->msg_unref(reply);
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_FAILED, "Failed opening properties container");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    b32 ok = 0;
    if (cstr_eq(iface, MPRIS_IFACE_ROOT)) {
        ok = mpris_append_root_props(&dict);
    } else if (cstr_eq(iface, MPRIS_IFACE_PLYR)) {
        ok = mpris_append_player_props(&dict, 1, 1);
    } else {
        a->iter_abandon_container(&out, &dict);
        a->msg_unref(reply);
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_UNKNOWN_IF, "Unknown interface");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    if (!ok) {
        a->iter_abandon_container(&out, &dict);
        a->msg_unref(reply);
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_FAILED, "Failed building properties reply");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    if (!a->iter_close_container(&out, &dict)) {
        a->msg_unref(reply);
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_FAILED, "Failed closing properties container");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    mpris_send_and_unref(conn, reply);
    return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
}

internal i32 mpris_message_handler(MprisDBusConn *conn, MprisDBusMsg *msg, void *user_data) {
    (void)user_data;
    MprisDBusApi *a = &g_mpris.api;

    if (a->msg_is_method_call(msg, MPRIS_IFACE_INTR, "Introspect")) {
        MprisDBusMsg *reply = a->msg_new_method_return(msg);
        if (reply) {
            MprisDBusMessageIter out;
            const char *xml = g_mpris_introspect_xml;
            a->iter_init_append(reply, &out);
            a->iter_append_basic(&out, MPRIS_DBUS_TYPE_STRING, &xml);
            mpris_send_and_unref(conn, reply);
        }
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    if (a->msg_is_method_call(msg, MPRIS_IFACE_PROP, "Get")) {
        return mpris_handle_prop_get(conn, msg);
    }
    if (a->msg_is_method_call(msg, MPRIS_IFACE_PROP, "GetAll")) {
        return mpris_handle_prop_get_all(conn, msg);
    }
    if (a->msg_is_method_call(msg, MPRIS_IFACE_PROP, "Set")) {
        mpris_reply_error(conn, msg, MPRIS_DBUS_ERR_READ_ONLY, "MPRIS properties are read-only");
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    if (a->msg_is_method_call(msg, MPRIS_IFACE_ROOT, "Raise")) {
        if (g_mpris.cb.on_raise) g_mpris.cb.on_raise(g_mpris.cb.ctx);
        mpris_reply_empty(conn, msg);
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    if (a->msg_is_method_call(msg, MPRIS_IFACE_ROOT, "Quit")) {
        mpris_reply_empty(conn, msg);
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    if (a->msg_is_method_call(msg, MPRIS_IFACE_PLYR, "PlayPause")) {
        if (g_mpris.cb.on_play_pause) g_mpris.cb.on_play_pause(g_mpris.cb.ctx);
        mpris_reply_empty(conn, msg);
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    if (a->msg_is_method_call(msg, MPRIS_IFACE_PLYR, "Play")) {
        if (g_mpris.cb.on_play) g_mpris.cb.on_play(g_mpris.cb.ctx);
        mpris_reply_empty(conn, msg);
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    if (a->msg_is_method_call(msg, MPRIS_IFACE_PLYR, "Pause")) {
        if (g_mpris.cb.on_pause) g_mpris.cb.on_pause(g_mpris.cb.ctx);
        mpris_reply_empty(conn, msg);
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    if (a->msg_is_method_call(msg, MPRIS_IFACE_PLYR, "Stop")) {
        if (g_mpris.cb.on_stop) g_mpris.cb.on_stop(g_mpris.cb.ctx);
        mpris_reply_empty(conn, msg);
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    if (a->msg_is_method_call(msg, MPRIS_IFACE_PLYR, "Next")) {
        if (g_mpris.cb.on_next) g_mpris.cb.on_next(g_mpris.cb.ctx);
        mpris_reply_empty(conn, msg);
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }
    if (a->msg_is_method_call(msg, MPRIS_IFACE_PLYR, "Previous")) {
        if (g_mpris.cb.on_prev) g_mpris.cb.on_prev(g_mpris.cb.ctx);
        mpris_reply_empty(conn, msg);
        return MPRIS_DBUS_HANDLER_RESULT_HANDLED;
    }

    return MPRIS_DBUS_HANDLER_RESULT_NOT_HANDLED;
}

internal void mpris_emit_properties_changed(b32 include_meta) {
    MprisDBusApi *a = &g_mpris.api;
    MprisDBusMsg *sig = a->msg_new_signal(MPRIS_OBJ_PATH, MPRIS_IFACE_PROP, "PropertiesChanged");
    if (!sig) return;

    MprisDBusMessageIter args;
    MprisDBusMessageIter changed;
    MprisDBusMessageIter invalidated;
    const char *iface = MPRIS_IFACE_PLYR;

    a->iter_init_append(sig, &args);
    if (!a->iter_append_basic(&args, MPRIS_DBUS_TYPE_STRING, &iface) ||
        !a->iter_open_container(&args, MPRIS_DBUS_TYPE_ARRAY, "{sv}", &changed)) {
        a->msg_unref(sig);
        return;
    }
    if (!mpris_append_player_props(&changed, 0, include_meta)) {
        a->iter_abandon_container(&args, &changed);
        a->msg_unref(sig);
        return;
    }
    if (!a->iter_close_container(&args, &changed)) {
        a->msg_unref(sig);
        return;
    }
    if (!a->iter_open_container(&args, MPRIS_DBUS_TYPE_ARRAY, "s", &invalidated) ||
        !a->iter_close_container(&args, &invalidated)) {
        a->msg_unref(sig);
        return;
    }

    a->conn_send(g_mpris.conn, sig, NULL);
    a->msg_unref(sig);
    a->conn_flush(g_mpris.conn);
}

b32 mpris_init(const char *identity, const MprisCallbacks *cb) {
    if (g_mpris.active) return 1;

    /* Avoid libdbus autolaunch attempts when no session bus is configured. */
    char bus_addr[512];
    if (!os_env_get("DBUS_SESSION_BUS_ADDRESS", bus_addr, sizeof(bus_addr)) || bus_addr[0] == '\0') {
        return 0;
    }

    MemoryZeroStruct(&g_mpris);
    if (!mpris_load_dbus()) return 0;

    if (cb) g_mpris.cb = *cb;
    mpris_copy_utf8_safe(g_mpris.identity, sizeof(g_mpris.identity),
                         (identity && identity[0] != '\0') ? identity : "FastC");

    MprisDBusApi *a = &g_mpris.api;
    MprisDBusError err;
    a->error_init(&err);

    MprisDBusConn *conn = a->bus_get_private(MPRIS_DBUS_BUS_SESSION, &err);
    if (!conn || a->error_is_set(&err)) {
        a->error_free(&err);
        if (conn) {
            a->conn_close(conn);
            a->conn_unref(conn);
        }
        os_lib_close(g_mpris.lib);
        MemoryZeroStruct(&g_mpris);
        return 0;
    }
    a->conn_set_exit_on_disconnect(conn, 0);

    cstr_fmt(g_mpris.bus_name, sizeof(g_mpris.bus_name), "org.mpris.MediaPlayer2.fastc_%llu",
             (u64)os_pid());
    i32 req = a->bus_request_name(conn, g_mpris.bus_name, MPRIS_DBUS_NAME_FLAG_DO_NOT_QUEUE, &err);
    if (a->error_is_set(&err) ||
        (req != MPRIS_DBUS_REQ_REPLY_PRIMARY_OWNER && req != MPRIS_DBUS_REQ_REPLY_ALREADY_OWNER)) {
        a->error_free(&err);
        a->conn_close(conn);
        a->conn_unref(conn);
        os_lib_close(g_mpris.lib);
        MemoryZeroStruct(&g_mpris);
        return 0;
    }

    MprisDBusObjectPathVTable vtable;
    MemoryZeroStruct(&vtable);
    vtable.message_function = mpris_message_handler;
    if (!a->conn_try_register_object_path(conn, MPRIS_OBJ_PATH, &vtable, NULL, &err) ||
        a->error_is_set(&err)) {
        a->error_free(&err);
        a->conn_close(conn);
        a->conn_unref(conn);
        os_lib_close(g_mpris.lib);
        MemoryZeroStruct(&g_mpris);
        return 0;
    }

    g_mpris.conn = conn;
    g_mpris.active = 1;
    a->conn_flush(conn);
    return 1;
}

void mpris_update(const MprisState *st) {
    if (!g_mpris.active || !st) return;

    b32 has_track = st->has_track ? 1 : 0;
    b32 playing = st->playing ? 1 : 0;
    b32 paused = st->paused ? 1 : 0;
    b32 can_nav = st->can_nav ? 1 : 0;
    const char *title = st->title ? st->title : "";
    const char *artist = st->artist ? st->artist : "";

    char clean_title[sizeof(g_mpris.title)];
    char clean_artist[sizeof(g_mpris.artist)];
    mpris_copy_utf8_safe(clean_title, sizeof(clean_title), title);
    mpris_copy_utf8_safe(clean_artist, sizeof(clean_artist), artist);

    b32 meta_changed = (has_track != g_mpris.has_track) ||
                       (st->track_hash != g_mpris.track_hash) ||
                       !cstr_eq(g_mpris.title, clean_title) ||
                       !cstr_eq(g_mpris.artist, clean_artist);
    b32 state_changed = meta_changed ||
                        (playing != g_mpris.playing) ||
                        (paused != g_mpris.paused) ||
                        (can_nav != g_mpris.can_nav);

    g_mpris.has_track = has_track;
    g_mpris.playing = playing;
    g_mpris.paused = paused;
    g_mpris.can_nav = can_nav;
    g_mpris.track_hash = st->track_hash;
    g_mpris.duration_sec = st->duration_sec;
    g_mpris.position_sec = st->position_sec;
    mpris_copy_utf8_safe(g_mpris.title, sizeof(g_mpris.title), clean_title);
    mpris_copy_utf8_safe(g_mpris.artist, sizeof(g_mpris.artist), clean_artist);

    if (state_changed) {
        mpris_emit_properties_changed(meta_changed);
    }
}

void mpris_poll(void) {
    if (!g_mpris.active || !g_mpris.conn) return;
    MprisDBusApi *a = &g_mpris.api;
    if (!a->conn_read_write_dispatch(g_mpris.conn, 0)) {
        mpris_shutdown();
        return;
    }
    if (a->conn_get_dispatch_status && a->conn_dispatch) {
        for (i32 i = 0; i < 31; ++i) {
            if (!g_mpris.active || !g_mpris.conn) break;
            if (a->conn_get_dispatch_status(g_mpris.conn) != MPRIS_DBUS_DISPATCH_DATA_REMAINS) break;
            (void)a->conn_dispatch(g_mpris.conn);
        }
    }
}

void mpris_shutdown(void) {
    if (!g_mpris.active && !g_mpris.lib) return;

    MprisDBusApi *a = &g_mpris.api;
    if (g_mpris.conn) {
        a->conn_unregister_object_path(g_mpris.conn, MPRIS_OBJ_PATH);
        /* Closing the private connection releases any owned bus name without a blocking round-trip. */
        a->conn_close(g_mpris.conn);
        a->conn_unref(g_mpris.conn);
    }
    if (g_mpris.lib) {
        os_lib_close(g_mpris.lib);
    }
    MemoryZeroStruct(&g_mpris);
}

#else

typedef i32 fastc_mpris_unused_t;

#endif /* defined(__linux__) || defined(__FreeBSD__) */
