#include "settings/fcitx_dbus.h"

#include <dbus/dbus.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FCITX_BUS_NAME "org.fcitx.Fcitx5"
#define FCITX_OBJ_PATH "/controller"
#define FCITX_IFACE "org.fcitx.Fcitx.Controller1"
#define FCITX_TIMEOUT_MS 500

static DBusConnection*
fcitx_conn(void) {
    DBusError err;
    dbus_error_init(&err);
    DBusConnection* conn = dbus_bus_get(DBUS_BUS_SESSION, &err);
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        return NULL;
    }
    return conn;
}

static DBusMessage*
fcitx_call(DBusConnection* conn, const char* method, const char* arg_str) {
    DBusMessage* msg = dbus_message_new_method_call(FCITX_BUS_NAME, FCITX_OBJ_PATH,
                                                    FCITX_IFACE, method);
    if (!msg)
        return NULL;
    if (arg_str) {
        if (!dbus_message_append_args(msg, DBUS_TYPE_STRING, &arg_str, DBUS_TYPE_INVALID)) {
            dbus_message_unref(msg);
            return NULL;
        }
    }
    DBusError err;
    dbus_error_init(&err);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(
        conn, msg, FCITX_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        if (reply)
            dbus_message_unref(reply);
        return NULL;
    }
    return reply;
}

static void
fcitx_reload_config(DBusConnection* conn) {
    DBusMessage* r = fcitx_call(conn, "ReloadConfig", NULL);
    if (r)
        dbus_message_unref(r);
}

static int
read_first_hotkey(DBusMessageIter* val_iter, char* out, size_t cap) {
    if (dbus_message_iter_get_arg_type(val_iter) == DBUS_TYPE_STRING) {
        const char* s = NULL;
        dbus_message_iter_get_basic(val_iter, &s);
        if (s)
            snprintf(out, cap, "%s", s);
        return 0;
    }
    if (dbus_message_iter_get_arg_type(val_iter) != DBUS_TYPE_ARRAY)
        return -1;
    DBusMessageIter arr;
    dbus_message_iter_recurse(val_iter, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter ent, kv;
        dbus_message_iter_recurse(&arr, &ent);
        const char* k = NULL;
        if (dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&ent, &k);
        if (k && strcmp(k, "0") == 0 && dbus_message_iter_next(&ent) &&
            dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_VARIANT) {
            dbus_message_iter_recurse(&ent, &kv);
            if (dbus_message_iter_get_arg_type(&kv) == DBUS_TYPE_STRING) {
                const char* s = NULL;
                dbus_message_iter_get_basic(&kv, &s);
                if (s)
                    snprintf(out, cap, "%s", s);
                return 0;
            }
        }
        dbus_message_iter_next(&arr);
    }
    return -1;
}

static void
parse_global_config(DBusMessage* reply, FcitxState* st) {
    DBusMessageIter top, var, arr;
    if (!dbus_message_iter_init(reply, &top) ||
        dbus_message_iter_get_arg_type(&top) != DBUS_TYPE_VARIANT)
        return;
    dbus_message_iter_recurse(&top, &var);
    if (dbus_message_iter_get_arg_type(&var) != DBUS_TYPE_ARRAY)
        return;
    dbus_message_iter_recurse(&var, &arr);
    while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_DICT_ENTRY) {
        DBusMessageIter ent, sec_v, sec_a;
        dbus_message_iter_recurse(&arr, &ent);
        const char* sec = NULL;
        if (dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_STRING)
            dbus_message_iter_get_basic(&ent, &sec);
        if (sec && dbus_message_iter_next(&ent) &&
            dbus_message_iter_get_arg_type(&ent) == DBUS_TYPE_VARIANT) {
            dbus_message_iter_recurse(&ent, &sec_v);
            if (dbus_message_iter_get_arg_type(&sec_v) == DBUS_TYPE_ARRAY) {
                dbus_message_iter_recurse(&sec_v, &sec_a);
                while (dbus_message_iter_get_arg_type(&sec_a) == DBUS_TYPE_DICT_ENTRY) {
                    DBusMessageIter sub, vv;
                    dbus_message_iter_recurse(&sec_a, &sub);
                    const char* key = NULL;
                    if (dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_STRING)
                        dbus_message_iter_get_basic(&sub, &key);
                    if (key && dbus_message_iter_next(&sub) &&
                        dbus_message_iter_get_arg_type(&sub) == DBUS_TYPE_VARIANT) {
                        dbus_message_iter_recurse(&sub, &vv);
                        if (strcmp(sec, "Behavior") == 0 &&
                            strcmp(key, "DefaultPageSize") == 0 &&
                            dbus_message_iter_get_arg_type(&vv) == DBUS_TYPE_STRING) {
                            const char* ps = NULL;
                            dbus_message_iter_get_basic(&vv, &ps);
                            if (ps) {
                                int n = atoi(ps);
                                if (n >= 1 && n <= 10)
                                    st->page_size = n;
                            }
                        } else if (strcmp(sec, "Hotkey") == 0 &&
                                   strcmp(key, "PrevPage") == 0) {
                            read_first_hotkey(&vv, st->prev_page, sizeof(st->prev_page));
                        } else if (strcmp(sec, "Hotkey") == 0 &&
                                   strcmp(key, "NextPage") == 0) {
                            read_first_hotkey(&vv, st->next_page, sizeof(st->next_page));
                        }
                    }
                    dbus_message_iter_next(&sec_a);
                }
            }
        }
        dbus_message_iter_next(&arr);
    }
}

/* Recursively copy a D-Bus value into out, patching target global config keys. */
static int
copy_value_patched(DBusMessageIter* src, DBusMessageIter* dst,
                   const char* path, const char* page_size_str,
                   const char* prev_page, const char* next_page) {
    int type = dbus_message_iter_get_arg_type(src);
    if (type == DBUS_TYPE_INVALID)
        return 1;

    if (type == DBUS_TYPE_STRING) {
        const char* s = NULL;
        dbus_message_iter_get_basic(src, &s);
        if (!s) s = "";
        if (page_size_str && strcmp(path, "Behavior/DefaultPageSize") == 0)
            s = page_size_str;
        else if (prev_page && prev_page[0] && strcmp(path, "Hotkey/PrevPage/0") == 0)
            s = prev_page;
        else if (next_page && next_page[0] && strcmp(path, "Hotkey/NextPage/0") == 0)
            s = next_page;
        return dbus_message_iter_append_basic(dst, DBUS_TYPE_STRING, &s);
    }
    if (dbus_type_is_basic(type)) {
        DBusBasicValue v;
        dbus_message_iter_get_basic(src, &v);
        return dbus_message_iter_append_basic(dst, type, &v);
    }
    if (type == DBUS_TYPE_VARIANT) {
        DBusMessageIter ssub, dsub;
        dbus_message_iter_recurse(src, &ssub);
        if (dbus_message_iter_get_arg_type(&ssub) == DBUS_TYPE_INVALID)
            return 0;
        char* sig = dbus_message_iter_get_signature(&ssub);
        if (!sig || !sig[0]) {
            if (sig)
                dbus_free(sig);
            return 0;
        }
        int ok = dbus_message_iter_open_container(dst, DBUS_TYPE_VARIANT, sig, &dsub);
        dbus_free(sig);
        if (!ok)
            return 0;
        ok = copy_value_patched(&ssub, &dsub, path, page_size_str, prev_page, next_page);
        if (!ok) {
            dbus_message_iter_abandon_container(dst, &dsub);
            return 0;
        }
        return dbus_message_iter_close_container(dst, &dsub);
    }
    if (type == DBUS_TYPE_STRUCT) {
        DBusMessageIter ssub, dsub;
        dbus_message_iter_recurse(src, &ssub);
        int ok = dbus_message_iter_open_container(dst, DBUS_TYPE_STRUCT, NULL, &dsub);
        if (!ok)
            return 0;
        while (ok && dbus_message_iter_get_arg_type(&ssub) != DBUS_TYPE_INVALID) {
            ok = copy_value_patched(&ssub, &dsub, path, page_size_str, prev_page, next_page);
            dbus_message_iter_next(&ssub);
        }
        if (!ok) {
            dbus_message_iter_abandon_container(dst, &dsub);
            return 0;
        }
        return dbus_message_iter_close_container(dst, &dsub);
    }
    if (type == DBUS_TYPE_ARRAY) {
        DBusMessageIter ssub, dsub;
        dbus_message_iter_recurse(src, &ssub);
        char* full_sig = dbus_message_iter_get_signature(src);
        if (!full_sig || full_sig[0] != 'a' || !full_sig[1]) {
            if (full_sig)
                dbus_free(full_sig);
            return 0;
        }
        int ok = dbus_message_iter_open_container(dst, DBUS_TYPE_ARRAY, full_sig + 1, &dsub);
        dbus_free(full_sig);
        if (!ok)
            return 0;
        int is_dict = (dbus_message_iter_get_arg_type(&ssub) == DBUS_TYPE_DICT_ENTRY);
        int wrote_zero = 0;
        while (ok && dbus_message_iter_get_arg_type(&ssub) != DBUS_TYPE_INVALID) {
            if (is_dict && dbus_message_iter_get_arg_type(&ssub) == DBUS_TYPE_DICT_ENTRY) {
                DBusMessageIter se, de;
                dbus_message_iter_recurse(&ssub, &se);
                const char* key = NULL;
                if (dbus_message_iter_get_arg_type(&se) == DBUS_TYPE_STRING)
                    dbus_message_iter_get_basic(&se, &key);
                if (key && strcmp(key, "0") == 0)
                    wrote_zero = 1;
                char next_path[192];
                if (path[0] && key)
                    snprintf(next_path, sizeof(next_path), "%s/%s", path, key);
                else if (key)
                    snprintf(next_path, sizeof(next_path), "%s", key);
                else
                    snprintf(next_path, sizeof(next_path), "%s", path);

                ok = dbus_message_iter_open_container(&dsub, DBUS_TYPE_DICT_ENTRY, NULL, &de);
                if (ok) {
                    ok = copy_value_patched(&se, &de, next_path, page_size_str, prev_page, next_page);
                    if (ok && dbus_message_iter_next(&se))
                        ok = copy_value_patched(&se, &de, next_path, page_size_str, prev_page, next_page);
                    if (!ok)
                        dbus_message_iter_abandon_container(&dsub, &de);
                    else if (!dbus_message_iter_close_container(&dsub, &de))
                        ok = 0;
                }
            } else {
                ok = copy_value_patched(&ssub, &dsub, path, page_size_str, prev_page, next_page);
            }
            dbus_message_iter_next(&ssub);
        }
        /* Ensure Hotkey/PrevPage and NextPage have entry "0" even if previously empty */
        if (ok && !wrote_zero &&
            ((prev_page && prev_page[0] && strcmp(path, "Hotkey/PrevPage") == 0) ||
             (next_page && next_page[0] && strcmp(path, "Hotkey/NextPage") == 0))) {
            const char* k = "0";
            const char* v = (strcmp(path, "Hotkey/PrevPage") == 0) ? prev_page : next_page;
            DBusMessageIter de, dv;
            ok = dbus_message_iter_open_container(&dsub, DBUS_TYPE_DICT_ENTRY, NULL, &de);
            if (ok) {
                ok = dbus_message_iter_append_basic(&de, DBUS_TYPE_STRING, &k);
                if (ok) {
                    ok = dbus_message_iter_open_container(&de, DBUS_TYPE_VARIANT, "s", &dv);
                    if (ok) {
                        ok = dbus_message_iter_append_basic(&dv, DBUS_TYPE_STRING, &v);
                        if (!ok)
                            dbus_message_iter_abandon_container(&de, &dv);
                        else if (!dbus_message_iter_close_container(&de, &dv))
                            ok = 0;
                    }
                }
                if (!ok)
                    dbus_message_iter_abandon_container(&dsub, &de);
                else if (!dbus_message_iter_close_container(&dsub, &de))
                    ok = 0;
            }
        }
        if (!ok) {
            dbus_message_iter_abandon_container(dst, &dsub);
            return 0;
        }
        return dbus_message_iter_close_container(dst, &dsub);
    }
    return 0;
}

int fcitx_dbus_load(FcitxState* st) {
    memset(st, 0, sizeof(*st));
    st->page_size = 5;

    DBusConnection* conn = fcitx_conn();
    if (!conn)
        return -1;

    /* 1. InputMethodGroups */
    DBusMessage* reply = fcitx_call(conn, "InputMethodGroups", NULL);
    if (!reply) {
        dbus_connection_unref(conn);
        return -1;
    }
    DBusMessageIter iter, arr;
    if (dbus_message_iter_init(reply, &iter) &&
        dbus_message_iter_get_arg_type(&iter) == DBUS_TYPE_ARRAY) {
        dbus_message_iter_recurse(&iter, &arr);
        while (dbus_message_iter_get_arg_type(&arr) == DBUS_TYPE_STRING) {
            const char* g = NULL;
            dbus_message_iter_get_basic(&arr, &g);
            if (g && (!st->group[0] || strcmp(g, "Default") == 0))
                snprintf(st->group, sizeof(st->group), "%s", g);
            dbus_message_iter_next(&arr);
        }
    }
    dbus_message_unref(reply);
    if (!st->group[0]) {
        dbus_connection_unref(conn);
        return -1;
    }

    /* 2. InputMethodGroupInfo(group) */
    reply = fcitx_call(conn, "InputMethodGroupInfo", st->group);
    if (reply) {
        DBusMessageIter it, list;
        if (dbus_message_iter_init(reply, &it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_STRING) {
            const char* lay = NULL;
            dbus_message_iter_get_basic(&it, &lay);
            if (lay)
                snprintf(st->default_layout, sizeof(st->default_layout), "%s", lay);
            if (dbus_message_iter_next(&it) &&
                dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
                dbus_message_iter_recurse(&it, &list);
                while (dbus_message_iter_get_arg_type(&list) == DBUS_TYPE_STRUCT &&
                       st->nenabled < FCITX_MAX_ENABLED) {
                    DBusMessageIter s_it;
                    dbus_message_iter_recurse(&list, &s_it);
                    const char *name = NULL, *im_lay = NULL;
                    if (dbus_message_iter_get_arg_type(&s_it) == DBUS_TYPE_STRING)
                        dbus_message_iter_get_basic(&s_it, &name);
                    if (dbus_message_iter_next(&s_it) &&
                        dbus_message_iter_get_arg_type(&s_it) == DBUS_TYPE_STRING)
                        dbus_message_iter_get_basic(&s_it, &im_lay);
                    if (name && name[0]) {
                        snprintf(st->enabled[st->nenabled].name,
                                 sizeof(st->enabled[0].name), "%s", name);
                        snprintf(st->enabled[st->nenabled].layout,
                                 sizeof(st->enabled[0].layout), "%s", im_lay ? im_lay : "");
                        st->nenabled++;
                    }
                    dbus_message_iter_next(&list);
                }
            }
        }
        dbus_message_unref(reply);
    }

    /* 3. AvailableInputMethods: a(ssssssb) -> (uniqueName, name, nativeName, icon, label, lang, isConfigurable) */
    reply = fcitx_call(conn, "AvailableInputMethods", NULL);
    if (reply) {
        DBusMessageIter it, list;
        if (dbus_message_iter_init(reply, &it) &&
            dbus_message_iter_get_arg_type(&it) == DBUS_TYPE_ARRAY) {
            dbus_message_iter_recurse(&it, &list);
            while (dbus_message_iter_get_arg_type(&list) == DBUS_TYPE_STRUCT &&
                   st->navail < FCITX_MAX_AVAIL) {
                DBusMessageIter s_it;
                dbus_message_iter_recurse(&list, &s_it);
                const char *uname = NULL, *name = NULL, *native = NULL;
                if (dbus_message_iter_get_arg_type(&s_it) == DBUS_TYPE_STRING)
                    dbus_message_iter_get_basic(&s_it, &uname);
                if (dbus_message_iter_next(&s_it) &&
                    dbus_message_iter_get_arg_type(&s_it) == DBUS_TYPE_STRING)
                    dbus_message_iter_get_basic(&s_it, &name);
                if (dbus_message_iter_next(&s_it) &&
                    dbus_message_iter_get_arg_type(&s_it) == DBUS_TYPE_STRING)
                    dbus_message_iter_get_basic(&s_it, &native);
                if (uname && uname[0]) {
                    const char* lbl = (native && native[0]) ? native : ((name && name[0]) ? name : uname);
                    snprintf(st->avail[st->navail].name, sizeof(st->avail[0].name), "%s", uname);
                    snprintf(st->avail[st->navail].label, sizeof(st->avail[0].label), "%s", lbl);
                    st->navail++;
                }
                dbus_message_iter_next(&list);
            }
        }
        dbus_message_unref(reply);
    }

    /* 4. Global config (DefaultPageSize, PrevPage, NextPage) */
    reply = fcitx_call(conn, "GetConfig", "fcitx://config/global");
    if (reply) {
        parse_global_config(reply, st);
        dbus_message_unref(reply);
    }

    st->connected = 1;
    dbus_connection_unref(conn);
    return 0;
}

int fcitx_dbus_set_group_ims(const FcitxState* st) {
    if (!st || !st->connected || !st->group[0])
        return -1;
    DBusConnection* conn = fcitx_conn();
    if (!conn)
        return -1;

    DBusMessage* msg = dbus_message_new_method_call(FCITX_BUS_NAME, FCITX_OBJ_PATH,
                                                    FCITX_IFACE, "SetInputMethodGroupInfo");
    if (!msg) {
        dbus_connection_unref(conn);
        return -1;
    }

    DBusMessageIter it, arr;
    dbus_message_iter_init_append(msg, &it);
    const char* grp = st->group;
    const char* dlay = st->default_layout[0] ? st->default_layout : "us";
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &grp);
    dbus_message_iter_append_basic(&it, DBUS_TYPE_STRING, &dlay);
    if (!dbus_message_iter_open_container(&it, DBUS_TYPE_ARRAY, "(ss)", &arr)) {
        dbus_message_unref(msg);
        dbus_connection_unref(conn);
        return -1;
    }
    for (int i = 0; i < st->nenabled; i++) {
        DBusMessageIter s_it;
        const char* nm = st->enabled[i].name;
        const char* ly = st->enabled[i].layout;
        if (dbus_message_iter_open_container(&arr, DBUS_TYPE_STRUCT, NULL, &s_it)) {
            dbus_message_iter_append_basic(&s_it, DBUS_TYPE_STRING, &nm);
            dbus_message_iter_append_basic(&s_it, DBUS_TYPE_STRING, &ly);
            dbus_message_iter_close_container(&arr, &s_it);
        }
    }
    dbus_message_iter_close_container(&it, &arr);

    DBusError err;
    dbus_error_init(&err);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(
        conn, msg, FCITX_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        if (reply)
            dbus_message_unref(reply);
        dbus_connection_unref(conn);
        return -1;
    }
    if (reply)
        dbus_message_unref(reply);
    fcitx_reload_config(conn);
    dbus_connection_unref(conn);
    return 0;
}

int fcitx_dbus_set_global(int page_size, const char* prev_page, const char* next_page) {
    DBusConnection* conn = fcitx_conn();
    if (!conn)
        return -1;

    DBusMessage* cur = fcitx_call(conn, "GetConfig", "fcitx://config/global");
    if (!cur) {
        dbus_connection_unref(conn);
        return -1;
    }

    char ps_buf[16];
    const char* ps_str = NULL;
    if (page_size >= 1 && page_size <= 10) {
        snprintf(ps_buf, sizeof(ps_buf), "%d", page_size);
        ps_str = ps_buf;
    }

    DBusMessage* msg = dbus_message_new_method_call(FCITX_BUS_NAME, FCITX_OBJ_PATH,
                                                    FCITX_IFACE, "SetConfig");
    if (!msg) {
        dbus_message_unref(cur);
        dbus_connection_unref(conn);
        return -1;
    }

    DBusMessageIter src, dst;
    int ok = 0;
    const char* uri = "fcitx://config/global";
    if (dbus_message_iter_init(cur, &src) &&
        dbus_message_iter_get_arg_type(&src) == DBUS_TYPE_VARIANT) {
        dbus_message_iter_init_append(msg, &dst);
        ok = dbus_message_iter_append_basic(&dst, DBUS_TYPE_STRING, &uri) &&
             copy_value_patched(&src, &dst, "", ps_str, prev_page, next_page);
    }
    dbus_message_unref(cur);
    if (!ok) {
        dbus_message_unref(msg);
        dbus_connection_unref(conn);
        return -1;
    }

    DBusError err;
    dbus_error_init(&err);
    DBusMessage* reply = dbus_connection_send_with_reply_and_block(
        conn, msg, FCITX_TIMEOUT_MS, &err);
    dbus_message_unref(msg);
    if (dbus_error_is_set(&err)) {
        dbus_error_free(&err);
        if (reply)
            dbus_message_unref(reply);
        dbus_connection_unref(conn);
        return -1;
    }
    if (reply)
        dbus_message_unref(reply);
    fcitx_reload_config(conn);
    dbus_connection_unref(conn);
    return 0;
}
