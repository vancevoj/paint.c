/* filebrowser.c - the built-in Open / Save As dialog (issue #1).
 *
 * SDL shows file dialogs through xdg-desktop-portal or zenity on Linux. A
 * desktop without either (a bare wlroots compositor such as labwc) gets no
 * dialog at all, so when pal reports that the native dialog failed, or when
 * PAINTC_FILE_DIALOG=builtin is set, filedlg.c opens this modal dialog
 * instead. It answers through the same pal_paths_fn as a native dialog:
 * exactly once, with the chosen path and filter or as cancelled.
 *
 * Thread rules: main thread. */
#include "app_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FB_PATH 2048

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

static bool fb_load(file_browser *b, const char *dir)
{
    char **names = NULL, full[FB_PATH], d[FB_PATH];
    int n;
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
    n = pal_list_dir(d, NULL, &names);
    if (n > 0) b->e = (fb_entry *)calloc((size_t)n, sizeof *b->e);
    for (int i = 0; i < n && b->e; i++) {
        bool isdir;
        if (names[i][0] == '.') continue;            /* hidden */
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
    if (b->n > 1) qsort(b->e, (size_t)b->n, sizeof *b->e, cmp_entry);
    ui_request_frame(b->a->ui);
    return true;
}

static void fb_up(file_browser *b)
{
    char parent[FB_PATH];
    pal_path_dirname(parent, sizeof parent, b->dir);
    if (*parent && strcmp(parent, b->dir) != 0) (void)fb_load(b, parent);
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

static bool fb_frame(app *a, void *st)
{
    file_browser *b = (file_browser *)st;
    ui_ctx *ui = a->ui;
    ui_size cells[6];
    ui_list_result lr;
    ui_rect lrect;
    uint32_t r;
    bool ok = false, cancel = false;
    const char *places[3];
    const char *place_names[3] = { "Home", "Pictures", "Documents" };

    if (b->confirm >= 2) {
        bool yes = b->confirm == 2;
        b->confirm = 0;
        if (yes) {
            fb_answer(b, b->confirm_path);
            return false;
        }
    }

    ui_dialog_begin(ui, b->title, 640.0f, 0.0f);

    /* folder row: up, path */
    cells[0] = ui_size_auto();
    cells[1] = ui_size_fr(1.0f);
    ui_layout_row(ui, 0.0f, 2, cells);
    if (ui_icon_button(ui, "##fb_up", UI_ICON_LAYER_UP, "Up one folder")) fb_up(b);
    if (ui_text_field(ui, "##fb_dir", b->dir_edit, sizeof b->dir_edit, 0u) & UI_EDIT_SUBMIT)
        (void)fb_load(b, b->dir_edit);
    ui_layout_column(ui);

    /* places */
    places[0] = getenv("HOME");
    places[1] = pal_dir(PAL_DIR_PICTURES);
    places[2] = pal_dir(PAL_DIR_DOCUMENTS);
    cells[0] = ui_size_auto();
    cells[1] = ui_size_auto();
    cells[2] = ui_size_auto();
    cells[3] = ui_size_fr(1.0f);
    ui_layout_row(ui, 0.0f, 4, cells);
    for (int i = 0; i < 3; i++) {
        char lbl[48];
        snprintf(lbl, sizeof lbl, "%s##fb_place%d", place_names[i], i);
        if (ui_button_ex(ui, lbl, UI_ICON_NONE, UI_BUTTON_FLAT) && places[i] && *places[i])
            (void)fb_load(b, places[i]);
    }
    (void)ui_layout_next(ui, 0, 0);
    ui_layout_column(ui);

    /* listing */
    lrect = ui_layout_next(ui, 0, ui_px(ui, 320.0f));
    lr = ui_list(ui, "##fb_list", lrect, b->n, 24.0f, &b->sel, 0u, fb_row, b);
    if (lr.changed && b->sel >= 0 && b->sel < b->n && !b->e[b->sel].dir)
        app_copy_str(b->name, sizeof b->name, b->e[b->sel].name);
    if (lr.activated && b->sel >= 0 && b->sel < b->n) {
        char path[FB_PATH];
        if (b->e[b->sel].dir) {
            pal_path_join(path, sizeof path, b->dir, b->e[b->sel].name);
            (void)fb_load(b, path);
        } else {
            app_copy_str(b->name, sizeof b->name, b->e[b->sel].name);
            ok = true;
        }
    }

    if (b->error[0]) ui_label_ex(ui, b->error, UI_LABEL_DIM);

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
            pal_path_join(path, sizeof path, b->dir, b->e[b->sel].name);
            (void)fb_load(b, path);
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

