/* update_flatpak.c - update the installed Flatpak through the Flatpak portal
 * (org.freedesktop.portal.Flatpak, UpdateMonitor.Update; issue #6).
 *
 * A sandboxed app may update itself through this portal without extra
 * permissions, so the update works the same on every desktop, with or
 * without a software center (Linux Mint's Software Manager cannot open
 * appstream:// links). libdbus is loaded at run time: the build needs no
 * D-Bus headers and a missing library only means "no portal".
 *
 * Thread rules: up_flatpak_update runs on the update worker thread and uses
 * its own private D-Bus connection. */
#include "app_internal.h"
#include "update_internal.h"

#include <stdio.h>
#include <string.h>

#if defined(__linux__)
#include <dlfcn.h>

/* The few libdbus types used here, declared to match dbus/dbus.h (the
 * iterator is opaque storage larger than libdbus's own). */
typedef struct DBusConnection DBusConnection;
typedef struct DBusMessage    DBusMessage;
typedef struct { const char *name, *message; unsigned int d1; void *p1; } DBusError;
typedef union { void *align; unsigned char b[256]; } DBusMessageIter;
typedef unsigned int dbus_bool_t;

#define DBUS_BUS_SESSION        0
#define DBUS_TYPE_STRING        ((int)'s')
#define DBUS_TYPE_UINT32        ((int)'u')
#define DBUS_TYPE_OBJECT_PATH   ((int)'o')
#define DBUS_TYPE_ARRAY         ((int)'a')
#define DBUS_TYPE_VARIANT       ((int)'v')
#define DBUS_TYPE_DICT_ENTRY    ((int)'e')
#define DBUS_TIMEOUT_DEFAULT    (-1)

#define PORTAL_NAME  "org.freedesktop.portal.Flatpak"
#define PORTAL_PATH  "/org/freedesktop/portal/Flatpak"
#define PORTAL_IFACE "org.freedesktop.portal.Flatpak"
#define MON_IFACE    "org.freedesktop.portal.Flatpak.UpdateMonitor"

static struct {
    void (*error_init)(DBusError *);
    void (*error_free)(DBusError *);
    dbus_bool_t (*error_is_set)(const DBusError *);
    DBusConnection *(*bus_get_private)(int, DBusError *);
    void (*connection_close)(DBusConnection *);
    void (*connection_unref)(DBusConnection *);
    void (*connection_flush)(DBusConnection *);
    dbus_bool_t (*connection_read_write)(DBusConnection *, int);
    DBusMessage *(*connection_pop_message)(DBusConnection *);
    DBusMessage *(*send_with_reply_and_block)(DBusConnection *, DBusMessage *, int, DBusError *);
    void (*bus_add_match)(DBusConnection *, const char *, DBusError *);
    DBusMessage *(*message_new_method_call)(const char *, const char *, const char *,
                                            const char *);
    void (*message_unref)(DBusMessage *);
    dbus_bool_t (*message_is_signal)(DBusMessage *, const char *, const char *);
    const char *(*message_get_path)(DBusMessage *);
    void (*iter_init_append)(DBusMessage *, DBusMessageIter *);
    dbus_bool_t (*iter_append_basic)(DBusMessageIter *, int, const void *);
    dbus_bool_t (*iter_open_container)(DBusMessageIter *, int, const char *, DBusMessageIter *);
    dbus_bool_t (*iter_close_container)(DBusMessageIter *, DBusMessageIter *);
    dbus_bool_t (*iter_init)(DBusMessage *, DBusMessageIter *);
    int (*iter_get_arg_type)(DBusMessageIter *);
    void (*iter_get_basic)(DBusMessageIter *, void *);
    void (*iter_recurse)(DBusMessageIter *, DBusMessageIter *);
    dbus_bool_t (*iter_next)(DBusMessageIter *);
} d;

static bool load_dbus(void)
{
    static int state;                   /* 0 untried, 1 loaded, -1 missing */
    void *h;
    if (state) return state > 0;
    state = -1;
    h = dlopen("libdbus-1.so.3", RTLD_NOW | RTLD_LOCAL);
    if (!h) return false;
#define SYM(field, name)                                                  \
    do {                                                                  \
        *(void **)(&d.field) = dlsym(h, name);                            \
        if (!d.field) return false;                                       \
    } while (0)
    SYM(error_init, "dbus_error_init");
    SYM(error_free, "dbus_error_free");
    SYM(error_is_set, "dbus_error_is_set");
    SYM(bus_get_private, "dbus_bus_get_private");
    SYM(connection_close, "dbus_connection_close");
    SYM(connection_unref, "dbus_connection_unref");
    SYM(connection_flush, "dbus_connection_flush");
    SYM(connection_read_write, "dbus_connection_read_write");
    SYM(connection_pop_message, "dbus_connection_pop_message");
    SYM(send_with_reply_and_block, "dbus_connection_send_with_reply_and_block");
    SYM(bus_add_match, "dbus_bus_add_match");
    SYM(message_new_method_call, "dbus_message_new_method_call");
    SYM(message_unref, "dbus_message_unref");
    SYM(message_is_signal, "dbus_message_is_signal");
    SYM(message_get_path, "dbus_message_get_path");
    SYM(iter_init_append, "dbus_message_iter_init_append");
    SYM(iter_append_basic, "dbus_message_iter_append_basic");
    SYM(iter_open_container, "dbus_message_iter_open_container");
    SYM(iter_close_container, "dbus_message_iter_close_container");
    SYM(iter_init, "dbus_message_iter_init");
    SYM(iter_get_arg_type, "dbus_message_iter_get_arg_type");
    SYM(iter_get_basic, "dbus_message_iter_get_basic");
    SYM(iter_recurse, "dbus_message_iter_recurse");
    SYM(iter_next, "dbus_message_iter_next");
#undef SYM
    state = 1;
    return true;
}

/* append an empty a{sv} */
static bool append_empty_dict(DBusMessageIter *it)
{
    DBusMessageIter sub;
    return d.iter_open_container(it, DBUS_TYPE_ARRAY, "{sv}", &sub) &&
           d.iter_close_container(it, &sub);
}

static void set_err(char *err, size_t cap, const char *what, const DBusError *e)
{
    snprintf(err, cap, "%s%s%s", what, e && e->message ? ": " : "",
             e && e->message ? e->message : "");
}

/* Read the Progress signal's a{sv}: status, progress, error_message. */
static void read_progress(DBusMessage *m, uint32_t *status, uint32_t *progress, char *err,
                          size_t cap)
{
    DBusMessageIter it, arr, ent, var;
    if (!d.iter_init(m, &it) || d.iter_get_arg_type(&it) != DBUS_TYPE_ARRAY) return;
    d.iter_recurse(&it, &arr);
    while (d.iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY) {
        const char *key = NULL;
        d.iter_recurse(&arr, &ent);
        if (d.iter_get_arg_type(&ent) == DBUS_TYPE_STRING) {
            d.iter_get_basic(&ent, &key);
            if (key && d.iter_next(&ent) && d.iter_get_arg_type(&ent) == DBUS_TYPE_VARIANT) {
                d.iter_recurse(&ent, &var);
                if (d.iter_get_arg_type(&var) == DBUS_TYPE_UINT32) {
                    uint32_t v = 0;
                    d.iter_get_basic(&var, &v);
                    if (strcmp(key, "status") == 0) *status = v;
                    else if (strcmp(key, "progress") == 0) *progress = v;
                } else if (d.iter_get_arg_type(&var) == DBUS_TYPE_STRING &&
                           strcmp(key, "error_message") == 0) {
                    const char *s = NULL;
                    d.iter_get_basic(&var, &s);
                    if (s && *s) snprintf(err, cap, "%s", s);
                }
            }
        }
        if (!d.iter_next(&arr)) break;
    }
}

int up_flatpak_update(pc_atomic_u32 *progress, pc_atomic_u32 *cancel, char *err, size_t cap)
{
    DBusError e;
    DBusConnection *c;
    DBusMessage *m, *r;
    DBusMessageIter it;
    char mon[512], match[700];
    const char *path = NULL, *parent = "";
    uint32_t status = 0, prog = 0;
    int result = UP_FP_FAILED;
    err[0] = '\0';
    if (!load_dbus()) {
        snprintf(err, cap, "libdbus is not available");
        return UP_FP_NO_PORTAL;
    }
    d.error_init(&e);
    c = d.bus_get_private(DBUS_BUS_SESSION, &e);
    if (!c) {
        set_err(err, cap, "no session bus", &e);
        d.error_free(&e);
        return UP_FP_NO_PORTAL;
    }
    /* CreateUpdateMonitor(a{sv}) -> o */
    m = d.message_new_method_call(PORTAL_NAME, PORTAL_PATH, PORTAL_IFACE, "CreateUpdateMonitor");
    if (!m) goto done;
    d.iter_init_append(m, &it);
    if (!append_empty_dict(&it)) { d.message_unref(m); goto done; }
    r = d.send_with_reply_and_block(c, m, DBUS_TIMEOUT_DEFAULT, &e);
    d.message_unref(m);
    if (!r) {
        set_err(err, cap, "the Flatpak portal is not available", &e);
        result = UP_FP_NO_PORTAL;
        goto done;
    }
    if (d.iter_init(r, &it) && d.iter_get_arg_type(&it) == DBUS_TYPE_OBJECT_PATH)
        d.iter_get_basic(&it, &path);
    snprintf(mon, sizeof mon, "%s", path ? path : "");
    d.message_unref(r);
    if (!mon[0]) { snprintf(err, cap, "the Flatpak portal gave no update monitor"); goto done; }
    /* listen before Update starts, so no Progress signal is missed */
    snprintf(match, sizeof match,
             "type='signal',interface='" MON_IFACE "',member='Progress',path='%s'", mon);
    d.bus_add_match(c, match, &e);
    if (d.error_is_set(&e)) { set_err(err, cap, "D-Bus match", &e); goto close_mon; }
    /* Update(s parent_window, a{sv} options) */
    m = d.message_new_method_call(PORTAL_NAME, mon, MON_IFACE, "Update");
    if (!m) goto close_mon;
    d.iter_init_append(m, &it);
    if (!d.iter_append_basic(&it, DBUS_TYPE_STRING, &parent) || !append_empty_dict(&it)) {
        d.message_unref(m);
        goto close_mon;
    }
    r = d.send_with_reply_and_block(c, m, DBUS_TIMEOUT_DEFAULT, &e);
    d.message_unref(m);
    if (!r) { set_err(err, cap, "the update did not start", &e); goto close_mon; }
    d.message_unref(r);
    /* status: 0 running, 1 nothing to do, 2 done, 3 failed */
    while (status == 0) {
        if (pc_atomic_load(cancel)) { result = UP_FP_CANCELLED; goto close_mon; }
        if (!d.connection_read_write(c, 200)) break;          /* disconnected */
        while ((m = d.connection_pop_message(c)) != NULL) {
            const char *mp = d.message_get_path(m);
            if (d.message_is_signal(m, MON_IFACE, "Progress") && mp && strcmp(mp, mon) == 0) {
                read_progress(m, &status, &prog, err, cap);
                pc_atomic_store(progress, prog > 100u ? 100u : prog);
            }
            d.message_unref(m);
        }
    }
    result = status == 2 ? UP_FP_UPDATED : status == 1 ? UP_FP_NOTHING : UP_FP_FAILED;
    if (result == UP_FP_FAILED && !err[0]) snprintf(err, cap, "the update failed");
close_mon:
    m = d.message_new_method_call(PORTAL_NAME, mon, MON_IFACE, "Close");
    if (m) {
        r = d.send_with_reply_and_block(c, m, 2000, NULL);
        if (r) d.message_unref(r);
        d.message_unref(m);
    }
done:
    if (d.error_is_set(&e)) d.error_free(&e);
    d.connection_flush(c);
    d.connection_close(c);
    d.connection_unref(c);
    return result;
}

#else  /* not Linux: Flatpak does not exist there */
int up_flatpak_update(pc_atomic_u32 *progress, pc_atomic_u32 *cancel, char *err, size_t cap)
{
    (void)progress;
    (void)cancel;
    snprintf(err, cap, "Flatpak is only available on Linux");
    return UP_FP_NO_PORTAL;
}
#endif
