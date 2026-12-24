/* filebrowser.c - the built-in Open / Save As dialog (issue #1).
 *
 * SDL shows file dialogs through xdg-desktop-portal or zenity on Linux. A
 * desktop without either (a bare wlroots compositor such as labwc) gets no
 * dialog at all, so when pal reports that the native dialog failed, or when
 * PAINTC_FILE_DIALOG=builtin is set, filedlg.c opens this modal dialog
 * instead. It answers through the same pal_paths_fn as a native dialog:
 * exactly once, with the chosen path and filter or as cancelled.
 *
 * Navigation (issue #5): a Places column (home, the user folders that
 * exist, file manager bookmarks, the file system root and every mounted
 * drive; drive letters on Windows), a ".." row, Back and Up buttons,
 * Backspace / Alt+Up for the parent folder and a Show hidden files switch.
 *
 * Thread rules: main thread. */
#include "app_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

#define FB_PATH   2048
#define FB_PLACES 48
#define FB_BACK   32

typedef struct fb_place {
    char label[96];
    char path[FB_PATH];
    bool drive;                    /* a mounted drive or drive letter */
} fb_place;

typedef struct fb_entry {
    char *name;
    bool  dir;
} fb_entry;

typedef struct file_browser {
    app             *a;
    app_filedlg_kind kind;
    pal_filter      *f;            /* deep copy (one block with the strings) */
    const char     **labels;       /* filter names for the combo */
    int              nf, filter;
    char             title[64];
    char             dir[FB_PATH];
    char             dir_edit[FB_PATH];
    char             name[512];
    char             error[256];
    fb_entry        *e;
    int32_t          n, sel;
    int              confirm;      /* overwrite question: 0 none, 1 open, 2 yes, 3 no */
    char             confirm_path[FB_PATH];
    bool             answered;
    bool             focus_set;    /* the name field got the first focus */
    bool             show_hidden;
    bool             at_root;      /* no ".." row */
    fb_place        *places;
    int32_t          nplaces, place_sel;
    char             back[FB_BACK][FB_PATH];
    int              nback;
    pal_paths_fn     cb;
    void            *ud;
} file_browser;

static void fb_clear(file_browser *b)
{
    for (int32_t i = 0; i < b->n; i++) free(b->e[i].name);
    free(b->e);
    b->e = NULL;
    b->n = 0;
    b->sel = -1;
}

static void fb_answer(file_browser *b, const char *path)
{
    if (b->answered) return;
    b->answered = true;
    if (!b->cb) return;
    if (path) {
        const char *list[1];
        list[0] = path;
        b->cb(b->ud, list, 1, b->filter);
    } else {
        b->cb(b->ud, NULL, 0, -1);
    }
}

static void fb_free(void *p)
{
    file_browser *b = (file_browser *)p;
    if (!b) return;
    fb_answer(b, NULL);                 /* closed without an answer: cancelled */
    fb_clear(b);
    free(b->places);
    free(b->f);
    free((void *)b->labels);
    free(b);
}

static int lower(int c) { return c >= 'A' && c <= 'Z' ? c + 32 : c; }

static bool ext_eq(const char *a, const char *b, size_t bl)
{
    size_t i = 0;
    for (; i < bl && a[i]; i++)
        if (lower((unsigned char)a[i]) != lower((unsigned char)b[i])) return false;
    return i == bl && a[i] == '\0';
}

/* name matches "png;apng" or "*" */
static bool fb_match(const char *pattern, const char *name)
{
    const char *ext = pal_path_ext(name), *p = pattern;
    if (!p || !*p || strcmp(p, "*") == 0) return true;
    if (!*ext) return false;
    while (*p) {
        const char *s = strchr(p, ';');
        size_t l = s ? (size_t)(s - p) : strlen(p);
        if ((l == 1 && *p == '*') || ext_eq(ext, p, l)) return true;
        p += l;
        if (*p == ';') p++;
    }
    return false;
}

static int cmp_entry(const void *x, const void *y)
{
    const fb_entry *a = (const fb_entry *)x, *b = (const fb_entry *)y;
    const char *s, *t;
    if (a->dir != b->dir) return a->dir ? -1 : 1;
    for (s = a->name, t = b->name; *s && *t; s++, t++) {
        int d = lower((unsigned char)*s) - lower((unsigned char)*t);
        if (d) return d;
    }
    return (unsigned char)*s - (unsigned char)*t;
}

/* Strip trailing separators, keeping a root ("/", "C:\"). */
static void fb_trim(char *d)
{
    size_t l = strlen(d);
    while (l > 1u && (d[l - 1u] == '/' || d[l - 1u] == '\\') && !(l == 3u && d[1] == ':')) d[--l] = '\0';
}

static void fb_expand_home(char *out, size_t cap, const char *in)
{
    const char *home = getenv("HOME");
    if (in[0] == '~' && (in[1] == '\0' || in[1] == '/') && home && *home)
        snprintf(out, cap, "%s%s", home, in + 1);
    else
        app_copy_str(out, cap, in);
}

static void fb_select_place(file_browser *b);

static bool fb_is_root(const char *d)
{
    return (d[0] == '/' && d[1] == '\0') ||
           (d[0] && d[1] == ':' && (d[2] == '\0' || ((d[2] == '\\' || d[2] == '/') && d[3] == '\0')));
}

static bool fb_load(file_browser *b, const char *dir)
{
    char **names = NULL, full[FB_PATH], d[FB_PATH];
    int n, k;
    fb_expand_home(d, sizeof d, dir);
    fb_trim(d);
    if (!*d || !pal_is_dir(d)) {
        snprintf(b->error, sizeof b->error, "Folder not found: %.200s", d);
        app_copy_str(b->dir_edit, sizeof b->dir_edit, b->dir);
        return false;
    }
    fb_clear(b);
    b->error[0] = '\0';
    app_copy_str(b->dir, sizeof b->dir, d);
    app_copy_str(b->dir_edit, sizeof b->dir_edit, d);
    b->at_root = fb_is_root(d);
    n = pal_list_dir(d, NULL, &names);
    b->e = (fb_entry *)calloc((size_t)(n > 0 ? n : 0) + 1u, sizeof *b->e);
    if (b->e && !b->at_root) {                       /* the parent folder */
        b->e[0].name = app_strdup("..");
        b->e[0].dir = true;
        if (b->e[0].name) b->n = 1;
    }
    k = b->n;
    for (int i = 0; i < n && b->e; i++) {
        bool isdir;
        if (names[i][0] == '.' && (!b->show_hidden || strcmp(names[i], ".") == 0 ||
                                   strcmp(names[i], "..") == 0))
            continue;
        pal_path_join(full, sizeof full, d, names[i]);
        isdir = pal_is_dir(full);
        if (!isdir && b->filter >= 0 && b->filter < b->nf && !fb_match(b->f[b->filter].pattern, names[i]))
            continue;
        b->e[b->n].name = names[i];
        b->e[b->n].dir = isdir;
        names[i] = NULL;
        b->n++;
    }
    pal_free_names(names, n);
    if (b->n - k > 1) qsort(b->e + k, (size_t)(b->n - k), sizeof *b->e, cmp_entry);
    fb_select_place(b);
    ui_request_frame(b->a->ui);
    return true;
}

/* Navigate, remembering where we came from for Back. */
static void fb_go(file_browser *b, const char *dir)
{
    char prev[FB_PATH];
    app_copy_str(prev, sizeof prev, b->dir);
    if (!fb_load(b, dir) || strcmp(prev, b->dir) == 0 || !prev[0]) return;
    if (b->nback == FB_BACK) {
        memmove(b->back[0], b->back[1], (size_t)(FB_BACK - 1) * sizeof b->back[0]);
        b->nback--;
    }
    app_copy_str(b->back[b->nback++], sizeof b->back[0], prev);
}

static void fb_back(file_browser *b)
{
    while (b->nback > 0) {
        char d[FB_PATH];
        app_copy_str(d, sizeof d, b->back[--b->nback]);
        if (fb_load(b, d)) return;
    }
}

/* ---- places --------------------------------------------------------------------------- */
static void place_add(file_browser *b, const char *label, const char *path, bool drive)
{
    char p[FB_PATH];
    if (!path || !*path || b->nplaces >= FB_PLACES) return;
    app_copy_str(p, sizeof p, path);
    fb_trim(p);
    if (!pal_is_dir(p)) return;
    for (int32_t i = 0; i < b->nplaces; i++)
        if (strcmp(b->places[i].path, p) == 0) return;
    app_copy_str(b->places[b->nplaces].label, sizeof b->places[0].label,
                 label && *label ? label : pal_path_basename(p));
    app_copy_str(b->places[b->nplaces].path, sizeof b->places[0].path, p);
    b->places[b->nplaces].drive = drive;
    b->nplaces++;
}

#ifndef _WIN32
/* "$HOME/Pictures" style values of ~/.config/user-dirs.dirs */
static bool xdg_user_dir(const char *key, char *out, size_t cap)
{
    const char *home = getenv("HOME"), *cfg = getenv("XDG_CONFIG_HOME");
    char path[FB_PATH], line[FB_PATH];
    FILE *f;
    bool ok = false;
    if (!home) return false;
    if (cfg && *cfg) snprintf(path, sizeof path, "%s/user-dirs.dirs", cfg);
    else snprintf(path, sizeof path, "%s/.config/user-dirs.dirs", home);
    f = fopen(path, "r");
    if (!f) return false;
    while (!ok && fgets(line, sizeof line, f)) {
        size_t kl = strlen(key);
        char *v, *e;
        if (strncmp(line, key, kl) != 0 || line[kl] != '=') continue;
        v = line + kl + 1;
        if (*v == '"') v++;
        e = strchr(v, '"');
        if (e) *e = '\0';
        else v[strcspn(v, "\r\n")] = '\0';
        if (strncmp(v, "$HOME", 5) == 0) snprintf(out, cap, "%s%s", home, v + 5);
        else app_copy_str(out, cap, v);
        ok = strcmp(out, home) != 0 && *out;   /* a folder set to $HOME means "none" */
    }
    fclose(f);
    return ok;
}

/* "a\040b" (mount table escapes) to "a b" */
static void unescape_mount(char *s)
{
    char *o = s;
    for (char *p = s; *p; p++) {
        if (p[0] == '\\' && p[1] >= '0' && p[1] <= '7' && p[2] >= '0' && p[2] <= '7' &&
            p[3] >= '0' && p[3] <= '7') {
            *o++ = (char)((p[1] - '0') * 64 + (p[2] - '0') * 8 + (p[3] - '0'));
            p += 3;
        } else {
            *o++ = *p;
        }
    }
    *o = '\0';
}

static int hexval(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
         : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* file manager bookmarks: ~/.config/gtk-3.0/bookmarks, "file:///path Label" */
static void add_bookmarks(file_browser *b)
{
    const char *home = getenv("HOME"), *cfg = getenv("XDG_CONFIG_HOME");
    char path[FB_PATH], line[FB_PATH];
    FILE *f;
    if (!home) return;
    if (cfg && *cfg) snprintf(path, sizeof path, "%s/gtk-3.0/bookmarks", cfg);
    else snprintf(path, sizeof path, "%s/.config/gtk-3.0/bookmarks", home);
    f = fopen(path, "r");
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char dir[FB_PATH], *label;
        size_t k = 0;
        const char *u = line;
        line[strcspn(line, "\r\n")] = '\0';
        if (strncmp(u, "file://", 7) != 0) continue;
        u += 7;
        label = strchr(line + 7, ' ');
        if (label) *label++ = '\0';
        while (*u && k + 1u < sizeof dir) {
            if (*u == '%' && hexval(u[1]) >= 0 && hexval(u[2]) >= 0) {
                dir[k++] = (char)(hexval(u[1]) * 16 + hexval(u[2]));
                u += 3;
            } else {
                dir[k++] = *u++;
            }
        }
        dir[k] = '\0';
        place_add(b, label, dir, false);
    }
    fclose(f);
}

/* mounted drives: removable media, /mnt, and other disk partitions */
static void add_mounts(file_browser *b)
{
    const char *home = getenv("HOME");
    const char *tab = getenv("PAINTC_TEST_MOUNTS");   /* tests: another mount table */
    FILE *f = fopen(tab && *tab ? tab : "/proc/self/mounts", "r");
    char line[FB_PATH];
    if (!f) return;
    while (fgets(line, sizeof line, f)) {
        char dev[512], mnt[FB_PATH], type[64];
        bool user_media;
        if (sscanf(line, "%511s %2047s %63s", dev, mnt, type) != 3) continue;
        unescape_mount(mnt);
        user_media = strncmp(mnt, "/media/", 7) == 0 || strncmp(mnt, "/run/media/", 11) == 0 ||
                     strncmp(mnt, "/mnt/", 5) == 0 || strcmp(mnt, "/mnt") == 0;
        if (!user_media) {
            /* other real disk partitions, not the system's own mounts */
            if (strncmp(dev, "/dev/", 5) != 0 || strncmp(dev, "/dev/loop", 9) == 0) continue;
            if (strcmp(mnt, "/") == 0 || strncmp(mnt, "/boot", 5) == 0 ||
                strcmp(mnt, "/efi") == 0 || strncmp(mnt, "/snap/", 6) == 0 ||
                strncmp(mnt, "/var/", 5) == 0 || strcmp(mnt, "/var") == 0 ||
                strncmp(mnt, "/usr", 4) == 0 || strncmp(mnt, "/opt", 4) == 0 ||
                strcmp(type, "squashfs") == 0 ||
                strcmp(type, "swap") == 0)
                continue;
            if (home && strncmp(home, mnt, strlen(mnt)) == 0) continue;   /* holds home */
        }
        place_add(b, pal_path_basename(mnt), mnt, true);
    }
    fclose(f);
}
#endif

static void fb_places(file_browser *b)
{
    b->places = (fb_place *)calloc(FB_PLACES, sizeof *b->places);
    if (!b->places) return;
#ifdef _WIN32
    {
        const char *home = getenv("USERPROFILE");
        static const char *const sub[] = { "Desktop", "Documents", "Downloads", "Pictures" };
        DWORD drives = GetLogicalDrives();
        place_add(b, "Home", home, false);
        for (int i = 0; home && i < 4; i++) {
            char p[FB_PATH];
            snprintf(p, sizeof p, "%s\\%s", home, sub[i]);
            place_add(b, sub[i], p, false);
        }
        for (int i = 0; i < 26; i++)
            if (drives & (1u << i)) {
                char root[4] = { (char)('A' + i), ':', '\\', '\0' }, label[16];
                snprintf(label, sizeof label, "Drive %c:", 'A' + i);
                place_add(b, label, root, true);
            }
    }
#else
    {
        static const char *const keys[] = { "XDG_DESKTOP_DIR", "XDG_DOCUMENTS_DIR",
                                            "XDG_DOWNLOAD_DIR", "XDG_PICTURES_DIR" };
        static const char *const names[] = { "Desktop", "Documents", "Downloads", "Pictures" };
        const char *home = getenv("HOME");
        place_add(b, "Home", home, false);
        for (int i = 0; i < 4; i++) {
            char p[FB_PATH];
            if (xdg_user_dir(keys[i], p, sizeof p)) place_add(b, NULL, p, false);
            else if (home) {
                snprintf(p, sizeof p, "%s/%s", home, names[i]);
                place_add(b, names[i], p, false);
            }
        }
        add_bookmarks(b);
        place_add(b, "File System", "/", true);
        add_mounts(b);
    }
#endif
}

/* highlight the place that is the current folder (clicking a highlighted
 * place does nothing, so only an exact match is highlighted) */
static void fb_select_place(file_browser *b)
{
    b->place_sel = -1;
    for (int32_t i = 0; i < b->nplaces; i++)
        if (strcmp(b->dir, b->places[i].path) == 0) {
            b->place_sel = i;
            break;
        }
}

static void fb_up(file_browser *b)
{
    char parent[FB_PATH];
    if (b->at_root) return;
    pal_path_dirname(parent, sizeof parent, b->dir);
    if (!*parent) app_copy_str(parent, sizeof parent, "/");
    if (strcmp(parent, b->dir) != 0) fb_go(b, parent);
}

/* Swap the name's extension to the filter's first one (Save As). */
static void fb_apply_filter_ext(file_browser *b)
{
    const char *pat;
    char *dot;
    size_t pl;
    if (b->kind != APP_FILEDLG_SAVE || b->filter < 0 || b->filter >= b->nf || !b->name[0]) return;
    pat = b->f[b->filter].pattern;
    if (!pat || !*pat || *pat == '*') return;
    dot = strrchr(b->name, '.');
    if (dot && dot != b->name) *dot = '\0';
    pl = strcspn(pat, ";");
    if (strlen(b->name) + pl + 2u < sizeof b->name) {
        strcat(b->name, ".");
        strncat(b->name, pat, pl);
    }
}

static void fb_confirm_done(app *a, int choice, void *ud);

/* Try to finish with the name field. Returns true when the dialog answered. */
static bool fb_accept(file_browser *b)
{
    char path[FB_PATH], nm[FB_PATH];
    if (!b->name[0]) return false;
    fb_expand_home(nm, sizeof nm, b->name);
    pal_path_join(path, sizeof path, b->dir, nm);
    if (pal_is_dir(path)) {
        b->name[0] = '\0';
        (void)fb_load(b, path);
        return false;
    }
    if (b->kind != APP_FILEDLG_SAVE) {
        if (!pal_file_exists(path)) {
            snprintf(b->error, sizeof b->error, "File not found: %.200s", nm);
            return false;
        }
        fb_answer(b, path);
        return true;
    }
    if (pal_file_exists(path)) {
        char text[FB_PATH + 64];
        app_copy_str(b->confirm_path, sizeof b->confirm_path, path);
        snprintf(text, sizeof text, "%s already exists.\nDo you want to replace it?",
                 pal_path_basename(path));
        b->confirm = 1;
        app_choice(b->a, b->title, text, UI_ICON_WARNING, "Replace", "Cancel", NULL, 1, 1, 0u,
                   fb_confirm_done, b);
        return false;
    }
    fb_answer(b, path);
    return true;
}

static void fb_confirm_done(app *a, int choice, void *ud)
{
    file_browser *b = (file_browser *)ud;
    (void)a;
    if (b->confirm == 1) b->confirm = choice == 0 ? 2 : 3;
}

static void fb_row(ui_ctx *ui, void *ud, int32_t i, ui_rect row, uint32_t state)
{
    file_browser *b = (file_browser *)ud;
    const ui_palette *p = ui_pal(ui);
    int32_t ic = ui_px(ui, 16.0f), pad = ui_px(ui, 6.0f);
    const fb_entry *e = &b->e[i];
    (void)state;
    ui_draw_icon(ui, e->dir ? UI_ICON_OPEN : UI_ICON_NEW,
                 ui_rect_make(row.x + pad, row.y + (row.h - ic) / 2, ic, ic), ic, p->text,
                 p->accent);
    ui_draw_text_box(ui, ui_font_regular(ui), ui_font_px(ui),
                     ui_rect_make(row.x + pad * 2 + ic, row.y, row.w - pad * 3 - ic, row.h),
                     UI_ALIGN_LEFT, UI_TEXT_ELLIPSIS, p->text, e->name, strlen(e->name));
}

static void fb_place_row(ui_ctx *ui, void *ud, int32_t i, ui_rect row, uint32_t state)
{
    file_browser *b = (file_browser *)ud;
    const ui_palette *p = ui_pal(ui);
    int32_t ic = ui_px(ui, 16.0f), pad = ui_px(ui, 6.0f);
    const fb_place *pl = &b->places[i];
    (void)state;
    ui_draw_icon(ui, pl->drive ? UI_ICON_SAVE : UI_ICON_OPEN,
                 ui_rect_make(row.x + pad, row.y + (row.h - ic) / 2, ic, ic), ic, p->text,
                 p->accent);
    ui_draw_text_box(ui, ui_font_regular(ui), ui_font_px(ui),
                     ui_rect_make(row.x + pad * 2 + ic, row.y, row.w - pad * 3 - ic, row.h),
                     UI_ALIGN_LEFT, UI_TEXT_ELLIPSIS, p->text, pl->label, strlen(pl->label));
}

static bool fb_frame(app *a, void *st)
{
    file_browser *b = (file_browser *)st;
    ui_ctx *ui = a->ui;
    ui_size cells[6];
    ui_list_result lr;
    ui_rect lrect, prect;
    uint32_t r;
    bool ok = false, cancel = false;

    if (b->confirm >= 2) {
        bool yes = b->confirm == 2;
        b->confirm = 0;
        if (yes) {
            fb_answer(b, b->confirm_path);
            return false;
        }
    }

    ui_dialog_begin(ui, b->title, 820.0f, 0.0f);

    /* Backspace (outside text fields) and Alt+Up: the parent folder */
    if (a->dlg_top && !ui_text_input_active(ui) &&
        (ui_key_take(ui, SDLK_BACKSPACE, 0) || ui_key_take(ui, SDLK_UP, UI_MOD_ALT)))
        fb_up(b);
    if (a->dlg_top && ui_key_take(ui, SDLK_LEFT, UI_MOD_ALT)) fb_back(b);

    /* toolbar: Back, Up, folder path */
    cells[0] = ui_size_auto();
    cells[1] = ui_size_auto();
    cells[2] = ui_size_fr(1.0f);
    ui_layout_row(ui, 0.0f, 3, cells);
    if (ui_button_ex(ui, "Back##fb_back", UI_ICON_UNDO, b->nback > 0 ? 0u : UI_DISABLED))
        fb_back(b);
    if (ui_button_ex(ui, "Up##fb_up", UI_ICON_LAYER_UP, b->at_root ? UI_DISABLED : 0u)) fb_up(b);
    if (ui_text_field(ui, "##fb_dir", b->dir_edit, sizeof b->dir_edit, 0u) & UI_EDIT_SUBMIT)
        fb_go(b, b->dir_edit);
    ui_layout_column(ui);

    /* body: places on the left, the folder's contents on the right */
    cells[0] = ui_size_px(190.0f);
    cells[1] = ui_size_fr(1.0f);
    ui_layout_row(ui, 360.0f, 2, cells);
    prect = ui_layout_next(ui, 0, ui_px(ui, 360.0f));
    lrect = ui_layout_next(ui, 0, ui_px(ui, 360.0f));
    ui_layout_column(ui);
    {
        int32_t psel = b->place_sel;
        ui_list_result pr = ui_list(ui, "##fb_places", prect, b->nplaces, 26.0f, &psel, 0u,
                                    fb_place_row, b);
        if ((pr.changed || pr.activated) && psel >= 0 && psel < b->nplaces) {
            char d[FB_PATH];
            app_copy_str(d, sizeof d, b->places[psel].path);
            fb_go(b, d);
        }
    }
    lr = ui_list(ui, "##fb_list", lrect, b->n, 24.0f, &b->sel, 0u, fb_row, b);
    if (lr.changed && b->sel >= 0 && b->sel < b->n && !b->e[b->sel].dir)
        app_copy_str(b->name, sizeof b->name, b->e[b->sel].name);
    if (lr.activated && b->sel >= 0 && b->sel < b->n) {
        char path[FB_PATH];
        if (strcmp(b->e[b->sel].name, "..") == 0) {
            fb_up(b);
        } else if (b->e[b->sel].dir) {
            pal_path_join(path, sizeof path, b->dir, b->e[b->sel].name);
            fb_go(b, path);
        } else {
            app_copy_str(b->name, sizeof b->name, b->e[b->sel].name);
            ok = true;
        }
    }

    cells[0] = ui_size_px(190.0f);
    cells[1] = ui_size_fr(1.0f);
    ui_layout_row(ui, 0.0f, 2, cells);
    if (ui_checkbox(ui, "Show hidden files##fb_hidden", &b->show_hidden)) (void)fb_load(b, b->dir);
    if (b->error[0]) ui_label_ex(ui, b->error, UI_LABEL_DIM);
    else (void)ui_layout_next(ui, 0, 0);
    ui_layout_column(ui);


    /* name row */
    cells[0] = ui_size_px(112.0f);
    cells[1] = ui_size_fr(1.0f);
    ui_layout_row(ui, 0.0f, 2, cells);
    ui_label(ui, "File name:");
    if (!b->focus_set) {                 /* start typing the name, not the folder */
        b->focus_set = true;
        ui_set_focus(ui, ui_get_id(ui, "##fb_name"));
    }
    if (ui_text_field(ui, "##fb_name", b->name, sizeof b->name, 0u) & UI_EDIT_SUBMIT) ok = true;
    ui_layout_column(ui);

    /* type, buttons */
    cells[0] = ui_size_px(112.0f);
    cells[1] = ui_size_fr(1.0f);
    cells[2] = ui_size_auto();
    cells[3] = ui_size_auto();
    ui_layout_row(ui, 0.0f, 4, cells);
    ui_label(ui, b->kind == APP_FILEDLG_SAVE ? "Save as type:" : "Files of type:");
    if (b->nf > 0) {
        int v = b->filter;
        if (ui_combo(ui, "##fb_type", &v, b->labels, b->nf) && v != b->filter) {
            b->filter = v;
            fb_apply_filter_ext(b);
            (void)fb_load(b, b->dir);
        }
    } else {
        (void)ui_layout_next(ui, 0, 0);
    }
    if (ui_button_ex(ui, b->kind == APP_FILEDLG_SAVE ? "Save##fb_ok" : "Open##fb_ok",
                     UI_ICON_NONE, UI_BUTTON_PRIMARY))
        ok = true;
    if (ui_button(ui, "Cancel##fb_cancel")) cancel = true;
    ui_layout_column(ui);

    if (!ok && app_dialog_take_enter(a)) {
        if (b->sel >= 0 && b->sel < b->n && b->e[b->sel].dir && !b->name[0]) {
            char path[FB_PATH];
            if (strcmp(b->e[b->sel].name, "..") == 0) {
                fb_up(b);
            } else {
                pal_path_join(path, sizeof path, b->dir, b->e[b->sel].name);
                fb_go(b, path);
            }
        } else {
            ok = true;
        }
    }

    r = ui_dialog_end(ui);
    if (cancel || r) {
        fb_answer(b, NULL);
        return false;
    }
    if (ok && b->confirm == 0 && fb_accept(b)) return false;
    return true;
}

void app_filebrowser(app *a, app_filedlg_kind kind, const pal_filter *f, int nf, const char *def,
                     pal_paths_fn cb, void *ud)
{
    file_browser *b = (file_browser *)calloc(1u, sizeof *b);
    size_t strings = 0;
    char *sp;
    char start[FB_PATH];
    if (!b) {
        if (cb) cb(ud, NULL, 0, -1);
        return;
    }
    b->a = a;
    b->kind = kind;
    b->cb = cb;
    b->ud = ud;
    b->sel = -1;
    b->filter = nf > 0 ? 0 : -1;
    app_copy_str(b->title, sizeof b->title,
                 kind == APP_FILEDLG_SAVE ? "Save As##fb_dialog" : "Open##fb_dialog");
    if (f && nf > 0) {
        for (int i = 0; i < nf; i++) {
            strings += strlen(f[i].name ? f[i].name : "") + 1u;
            strings += strlen(f[i].pattern ? f[i].pattern : "*") + 1u;
        }
        b->f = (pal_filter *)malloc((size_t)nf * sizeof *b->f + strings);
        b->labels = (const char **)calloc((size_t)nf, sizeof *b->labels);
        if (b->f && b->labels) {
            sp = (char *)(b->f + nf);
            for (int i = 0; i < nf; i++) {
                const char *nm = f[i].name ? f[i].name : "";
                const char *pt = f[i].pattern ? f[i].pattern : "*";
                size_t ln = strlen(nm) + 1u, lp = strlen(pt) + 1u;
                memcpy(sp, nm, ln);
                b->f[i].name = sp;
                b->labels[i] = sp;
                sp += ln;
                memcpy(sp, pt, lp);
                b->f[i].pattern = sp;
                sp += lp;
            }
            b->nf = nf;
        } else {
            b->filter = -1;
        }
    }
    fb_places(b);
    /* def: the folder (Open) or the proposed path (Save As) */
    start[0] = '\0';
    if (def && *def) {
        if (kind == APP_FILEDLG_SAVE && !pal_is_dir(def)) {
            pal_path_dirname(start, sizeof start, def);
            app_copy_str(b->name, sizeof b->name, pal_path_basename(def));
        } else {
            app_copy_str(start, sizeof start, def);
        }
    }
    if (!start[0] || !fb_load(b, start)) {
        const char *pics = pal_dir(PAL_DIR_PICTURES);
        const char *home = getenv("HOME");
        if (!(pics && fb_load(b, pics)) && !(home && fb_load(b, home))) (void)fb_load(b, "/");
        b->error[0] = '\0';
    }
    (void)app_dialog_push(a, fb_frame, b, fb_free);   /* on failure fb_free cancels */
}

