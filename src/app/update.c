/* update.c - update check at startup.
 *
 * At every interactive start a background thread asks GitHub for the latest
 * release (api.github.com/repos/vancevoj/paint.c/releases/latest). When it is
 * newer than APP_VERSION, a question offers the update, and the answer acts
 * by how this copy was installed:
 *   AppImage ($APPIMAGE)       downloads the new AppImage next to the old
 *                              one, checks its size and SHA-256 (the
 *                              release's asset digest), swaps it in and
 *                              offers a restart;
 *   Windows installer          downloads the new setup.exe and starts it
 *   (uninstall.exe next to     once paint.c has closed;
 *   paintc.exe)
 *   Flatpak ($FLATPAK_ID)      updates itself through the Flatpak portal
 *                              (update_flatpak.c) and restarts into the
 *                              new version with flatpak-spawn;
 *   anything else              opens the release page.
 * PAINTC_NO_UPDATE_CHECK=1 turns the check off.
 *
 * Downloads use curl (wget as a fallback) on Linux and macOS and
 * URLDownloadToFileW on Windows.
 *
 * Thread rules: the worker thread only touches g_up fields marked (worker)
 * and the atomics; everything else is main thread. The state is a process
 * global that is never freed, so a worker that is still running at exit
 * (detached) never touches freed memory. */
#include "app_internal.h"
#include "update_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <shellapi.h>
#include <urlmon.h>
#include <wininet.h>
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

#define UP_API   "https://api.github.com/repos/vancevoj/paint.c/releases/latest"
#define UP_PAGE  "https://github.com/vancevoj/paint.c/releases/tag/"
#define UP_LATEST "https://github.com/vancevoj/paint.c/releases/latest"

typedef enum up_kind { UP_PAGE_ONLY = 0, UP_APPIMAGE, UP_WIN_SETUP, UP_FLATPAK } up_kind;

enum {
    UP_IDLE = 0,
    UP_CHECKING,      /* worker fetches the release */
    UP_CHECKED,       /* worker done: newer / ok fields valid */
    UP_DOWNLOADING,   /* worker downloads the asset */
    UP_DOWNLOADED     /* worker done: dl_ok valid */
};

typedef struct up_state {
    pc_atomic_u32 phase;
    pc_atomic_u32 cancel;
    SDL_Thread   *th;
    up_kind       kind;
    char          cache[1024];        /* folder for the release JSON */
    /* (worker) results of the check */
    bool          ok;
    char          tag[64], version[64];
    char          url[1024];          /* asset of this install kind, "" = none */
    long long     size;
    char          sha256[65];         /* hex, "" = unknown */
    /* download */
    char          part[2100], target[2048];
    bool          dl_ok;
    int           fp_result;          /* UP_FP_*, Flatpak updates */
    pc_atomic_u32 fp_progress;        /* 0 to 100 */
    char          dl_error[256];
    /* main thread */
    bool          prompted;
    bool          progress_open;
} up_state;

static up_state g_up;
static bool     g_quit_pending;       /* quit once the question has closed */
static char     g_after_exit[2048];   /* AppImage to restart, or installer to run */
static bool     g_after_is_installer;
static bool     g_after_flatpak;      /* restart the updated Flatpak */

/* ---- SHA-256 (FIPS 180-4) ------------------------------------------------------- */
typedef struct sha256_ctx {
    uint32_t h[8];
    uint64_t len;
    uint8_t  buf[64];
    size_t   n;
} sha256_ctx;

static const uint32_t k_sha[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u,
    0xab1c5ed5u, 0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu,
    0x9bdc06a7u, 0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu,
    0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u,
    0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u, 0xa2bfe8a1u, 0xa81a664bu,
    0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u,
    0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u,
    0xc67178f2u
};

static uint32_t ror(uint32_t x, int s) { return (x >> s) | (x << (32 - s)); }

static void sha_block(sha256_ctx *c, const uint8_t *p)
{
    uint32_t w[64], s[8];
    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[i * 4] << 24 | (uint32_t)p[i * 4 + 1] << 16 |
               (uint32_t)p[i * 4 + 2] << 8 | (uint32_t)p[i * 4 + 3];
    for (int i = 16; i < 64; i++) {
        uint32_t s0 = ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    memcpy(s, c->h, sizeof s);
    for (int i = 0; i < 64; i++) {
        uint32_t S1 = ror(s[4], 6) ^ ror(s[4], 11) ^ ror(s[4], 25);
        uint32_t ch = (s[4] & s[5]) ^ (~s[4] & s[6]);
        uint32_t t1 = s[7] + S1 + ch + k_sha[i] + w[i];
        uint32_t S0 = ror(s[0], 2) ^ ror(s[0], 13) ^ ror(s[0], 22);
        uint32_t mj = (s[0] & s[1]) ^ (s[0] & s[2]) ^ (s[1] & s[2]);
        uint32_t t2 = S0 + mj;
        s[7] = s[6];
        s[6] = s[5];
        s[5] = s[4];
        s[4] = s[3] + t1;
        s[3] = s[2];
        s[2] = s[1];
        s[1] = s[0];
        s[0] = t1 + t2;
    }
    for (int i = 0; i < 8; i++) c->h[i] += s[i];
}

static void sha_init(sha256_ctx *c)
{
    static const uint32_t h0[8] = { 0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                                    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u };
    memcpy(c->h, h0, sizeof h0);
    c->len = 0;
    c->n = 0;
}

static void sha_update(sha256_ctx *c, const uint8_t *p, size_t n)
{
    c->len += n;
    while (n > 0) {
        size_t k = 64u - c->n < n ? 64u - c->n : n;
        memcpy(c->buf + c->n, p, k);
        c->n += k;
        p += k;
        n -= k;
        if (c->n == 64u) {
            sha_block(c, c->buf);
            c->n = 0;
        }
    }
}

static void sha_final_hex(sha256_ctx *c, char out[65])
{
    static const char hx[] = "0123456789abcdef";
    uint64_t bits = c->len * 8u;
    uint8_t pad = 0x80u, zero = 0, lenb[8];
    sha_update(c, &pad, 1);
    while (c->n != 56u) sha_update(c, &zero, 1);
    for (int i = 0; i < 8; i++) lenb[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha_update(c, lenb, 8);
    for (int i = 0; i < 8; i++)
        for (int b = 0; b < 4; b++) {
            uint8_t v = (uint8_t)(c->h[i] >> (24 - 8 * b));
            out[i * 8 + b * 2] = hx[v >> 4];
            out[i * 8 + b * 2 + 1] = hx[v & 15u];
        }
    out[64] = '\0';
}

/* SHA-256 and size of a file; false when it cannot be read. */
static bool file_sha256(const char *path, char out[65], long long *size)
{
    SDL_IOStream *io = SDL_IOFromFile(path, "rb");
    sha256_ctx c;
    uint8_t buf[65536];
    size_t n;
    long long total = 0;
    if (!io) return false;
    sha_init(&c);
    while ((n = SDL_ReadIO(io, buf, sizeof buf)) > 0) {
        sha_update(&c, buf, n);
        total += (long long)n;
    }
    SDL_CloseIO(io);
    sha_final_hex(&c, out);
    *size = total;
    return true;
}

/* ---- versions --------------------------------------------------------------------- */
/* "v0.1.10" > "0.1.9": numeric parts, missing parts count as 0 */
static int version_cmp(const char *a, const char *b)
{
    if (*a == 'v' || *a == 'V') a++;
    if (*b == 'v' || *b == 'V') b++;
    for (int i = 0; i < 4; i++) {
        long x = strtol(a, (char **)&a, 10), y = strtol(b, (char **)&b, 10);
        if (x != y) return x < y ? -1 : 1;
        if (*a == '.') a++;
        if (*b == '.') b++;
        if (!*a && !*b) break;
    }
    return 0;
}

/* PAINTC_UPDATE_AS_VERSION (testing): pretend to be another version */
static const char *current_version(void)
{
    const char *v = getenv("PAINTC_UPDATE_AS_VERSION");
    return v && *v ? v : APP_VERSION;
}

/* ---- fetching ---------------------------------------------------------------------- */
#ifdef _WIN32
static bool fetch(const char *url, const char *out)
{
    wchar_t wu[2048], wo[2048];
    if (!MultiByteToWideChar(CP_UTF8, 0, url, -1, wu, 2048) ||
        !MultiByteToWideChar(CP_UTF8, 0, out, -1, wo, 2048))
        return false;
    DeleteUrlCacheEntryW(wu);
    return SUCCEEDED(URLDownloadToFileW(NULL, wu, wo, 0, NULL)) &&
           !pc_atomic_load(&g_up.cancel);
}
#else
static int run_tool(const char *const *args)
{
    SDL_PropertiesID p = SDL_CreateProperties();
    SDL_Process *pr;
    int code = -1;
    if (!p) return -1;
    SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)args);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
    SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
    pr = SDL_CreateProcessWithProperties(p);
    SDL_DestroyProperties(p);
    if (!pr) return -1;
    for (;;) {
        if (SDL_WaitProcess(pr, false, &code)) break;
        if (pc_atomic_load(&g_up.cancel)) {
            (void)SDL_KillProcess(pr, true);
            (void)SDL_WaitProcess(pr, true, &code);
            code = -1;
            break;
        }
        SDL_Delay(50);
    }
    SDL_DestroyProcess(pr);
    return code;
}

static bool fetch(const char *url, const char *out)
{
    char ua[64];
    snprintf(ua, sizeof ua, "paintc/%s", APP_VERSION);
    {
        const char *curl[] = { "curl", "-fsSL", "--connect-timeout", "15", "--retry", "2",
                               "-A", ua, "-o", out, url, NULL };
        int r = run_tool(curl);
        if (r == 0) return true;
        if (pc_atomic_load(&g_up.cancel)) return false;
    }
    {
        const char *wget[] = { "wget", "-q", "-T", "30", "-U", ua, "-O", out, url, NULL };
        return run_tool(wget) == 0;
    }
}
#endif

static char *read_all(const char *path)
{
    size_t n = 0;
    char *s = (char *)SDL_LoadFile(path, &n);
    return s;   /* SDL_LoadFile NUL-terminates; SDL_free */
}

/* The string value after "key": at or after from. */
static const char *json_str(const char *from, const char *key, char *out, size_t cap)
{
    char pat[64];
    const char *p;
    size_t k = 0;
    snprintf(pat, sizeof pat, "\"%s\"", key);
    p = from ? strstr(from, pat) : NULL;
    if (!p) return NULL;
    p += strlen(pat);
    while (*p == ' ' || *p == ':' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (*p != '"') return NULL;
    p++;
    while (*p && *p != '"' && k + 1u < cap) {
        if (*p == '\\' && p[1]) p++;
        out[k++] = *p++;
    }
    out[k] = '\0';
    return p;
}

static const char *asset_suffix(up_kind k)
{
    switch (k) {
    case UP_APPIMAGE:  return "-linux-x86_64.AppImage";
    case UP_WIN_SETUP: return "-windows-x64-setup.exe";
    default:           return NULL;
    }
}

/* Find the asset whose name ends with suffix: its url, size and digest. */
static void find_asset(const char *json, const char *suffix)
{
    const char *p = strstr(json, "\"assets\"");
    char name[256];
    while (p && (p = json_str(p, "name", name, sizeof name)) != NULL) {
        size_t nl = strlen(name), sl = strlen(suffix);
        const char *next = strstr(p, "\"browser_download_url\"");
        if (!next) return;
        if (nl >= sl && strcmp(name + nl - sl, suffix) == 0) {
            const char *sz = strstr(p, "\"size\"");
            char dg[128];
            const char *d;
            if (sz && sz < next) {
                sz += 6;
                while (*sz == ' ' || *sz == ':') sz++;
                g_up.size = strtoll(sz, NULL, 10);
            }
            d = strstr(p, "\"digest\"");
            if (d && d < next && json_str(d, "digest", dg, sizeof dg) &&
                strncmp(dg, "sha256:", 7) == 0 && strlen(dg + 7) == 64u)
                app_copy_str(g_up.sha256, sizeof g_up.sha256, dg + 7);
            (void)json_str(next, "browser_download_url", g_up.url, sizeof g_up.url);
            return;
        }
        p = next + 1;
    }
}

static int SDLCALL check_thread(void *ud)
{
    char path[1200];
    char *json;
    (void)ud;
    snprintf(path, sizeof path, "%spaintc-latest-release.json", g_up.cache);
    if (fetch(UP_API, path) && (json = read_all(path)) != NULL) {
        if (json_str(json, "tag_name", g_up.tag, sizeof g_up.tag) && g_up.tag[0]) {
            const char *v = g_up.tag[0] == 'v' || g_up.tag[0] == 'V' ? g_up.tag + 1 : g_up.tag;
            const char *suf = asset_suffix(g_up.kind);
            app_copy_str(g_up.version, sizeof g_up.version, v);
            if (suf) find_asset(json, suf);
            g_up.ok = true;
        }
        SDL_free(json);
    }
    (void)SDL_RemovePath(path);
    pc_atomic_store(&g_up.phase, UP_CHECKED);
    return 0;
}

static int SDLCALL download_thread(void *ud)
{
    (void)ud;
    g_up.dl_ok = false;
    (void)SDL_RemovePath(g_up.part);
    if (!fetch(g_up.url, g_up.part)) {
        app_copy_str(g_up.dl_error, sizeof g_up.dl_error, "The download failed.");
    } else {
        char sum[65];
        long long sz = 0;
        if (!file_sha256(g_up.part, sum, &sz) || (g_up.size > 0 && sz != g_up.size)) {
            app_copy_str(g_up.dl_error, sizeof g_up.dl_error, "The download is incomplete.");
        } else if (g_up.sha256[0] && strcmp(sum, g_up.sha256) != 0) {
            app_copy_str(g_up.dl_error, sizeof g_up.dl_error,
                         "The download does not match the release's checksum.");
        } else {
            g_up.dl_ok = true;
        }
    }
    if (!g_up.dl_ok) (void)SDL_RemovePath(g_up.part);
    pc_atomic_store(&g_up.phase, UP_DOWNLOADED);
    return 0;
}

static int SDLCALL flatpak_thread(void *ud)
{
    (void)ud;
    g_up.fp_result = up_flatpak_update(&g_up.fp_progress, &g_up.cancel, g_up.dl_error,
                                       sizeof g_up.dl_error);
    g_up.dl_ok = g_up.fp_result == UP_FP_UPDATED;
    pc_atomic_store(&g_up.phase, UP_DOWNLOADED);
    return 0;
}

/* ---- main thread ------------------------------------------------------------------- */
static void open_release_page(app *a)
{
    char url[256];
    if (g_up.tag[0]) snprintf(url, sizeof url, "%s%s", UP_PAGE, g_up.tag);
    else app_copy_str(url, sizeof url, UP_LATEST);
    if (!pal_open_url(url)) {
        char text[512];
        snprintf(text, sizeof text, "Download the new version from:\n%s", url);
        app_message(a, "Update", text, UI_ICON_INFO, UI_DLG_OK, UI_DLG_OK, NULL, NULL);
    }
}

static void start_download(app *a)
{
    const char *base;
    char dir[2048];
    g_up.dl_error[0] = '\0';
    if (g_up.kind == UP_APPIMAGE) {
        const char *ai = getenv("APPIMAGE");
        app_copy_str(g_up.target, sizeof g_up.target, ai ? ai : "");
        snprintf(g_up.part, sizeof g_up.part, "%s.update", g_up.target);
    } else {
        base = strrchr(g_up.url, '/');
        base = base ? base + 1 : "paintc-setup.exe";
#ifdef _WIN32
        {
            wchar_t wt[MAX_PATH];
            DWORD n = GetTempPathW(MAX_PATH, wt);
            if (n == 0 || n >= MAX_PATH ||
                !WideCharToMultiByte(CP_UTF8, 0, wt, -1, dir, (int)sizeof dir, NULL, NULL))
                app_copy_str(dir, sizeof dir, g_up.cache);
        }
#else
        app_copy_str(dir, sizeof dir, g_up.cache);
#endif
        pal_path_join(g_up.target, sizeof g_up.target, dir, base);
        app_copy_str(g_up.part, sizeof g_up.part, g_up.target);
    }
    pc_atomic_store(&g_up.cancel, 0u);
    pc_atomic_store(&g_up.phase, UP_DOWNLOADING);
    g_up.th = SDL_CreateThread(download_thread, "paintc-update", NULL);
    if (!g_up.th) {
        pc_atomic_store(&g_up.phase, UP_IDLE);
        open_release_page(a);
        return;
    }
    g_up.progress_open = true;
    app_request_frame(a);
}

static void flatpak_manual(app *a, const char *why)
{
    char text[700];
    snprintf(text, sizeof text,
             "%.400s%sUpdate paint.c from your software center, or in a terminal:\n"
             "flatpak update io.github.vancevoj.paintc",
             why && *why ? why : "", why && *why ? "\n\n" : "");
    app_message(a, "Update", text, UI_ICON_INFO, UI_DLG_OK, UI_DLG_OK, NULL, NULL);
}

static void start_flatpak_update(app *a)
{
    g_up.dl_error[0] = '\0';
    g_up.dl_ok = false;
    pc_atomic_store(&g_up.fp_progress, 0u);
    pc_atomic_store(&g_up.cancel, 0u);
    pc_atomic_store(&g_up.phase, UP_DOWNLOADING);
    g_up.th = SDL_CreateThread(flatpak_thread, "paintc-update", NULL);
    if (!g_up.th) {
        pc_atomic_store(&g_up.phase, UP_IDLE);
        flatpak_manual(a, NULL);
        return;
    }
    g_up.progress_open = true;
    app_request_frame(a);
}

static long long file_size(const char *path)
{
    SDL_PathInfo info;
    return SDL_GetPathInfo(path, &info) ? (long long)info.size : 0;
}

static bool progress_frame(app *a, void *st)
{
    ui_ctx *ui = a->ui;
    char text[160];
    float f = 0.0f;
    uint32_t r;
    (void)st;
    if (!g_up.progress_open) return false;
    if (g_up.kind == UP_FLATPAK) {
        f = (float)pc_atomic_load(&g_up.fp_progress) / 100.0f;
    } else if (g_up.size > 0) {
        f = (float)((double)file_size(g_up.part) / (double)g_up.size);
        if (f > 1.0f) f = 1.0f;
    }
    ui_dialog_begin(ui, "Updating paint.c##update_progress", 420.0f, 0.0f);
    snprintf(text, sizeof text, g_up.kind == UP_FLATPAK ? "Installing paint.c %s..."
                                                        : "Downloading paint.c %s...",
             g_up.version);
    ui_label(ui, text);
    ui_layout_space(ui, 6.0f);
    ui_progress(ui, f);
    ui_dialog_buttons(ui, UI_DLG_CANCEL, 0u);
    r = ui_dialog_end(ui);
    if (r) {
        pc_atomic_store(&g_up.cancel, 1u);
        g_up.progress_open = false;
        return false;
    }
    return true;
}

static void restart_done(app *a, int choice, void *ud)
{
    (void)ud;
    if (choice != 0) return;
    if (g_up.kind == UP_FLATPAK) {
        g_after_flatpak = true;
        app_copy_str(g_after_exit, sizeof g_after_exit, "flatpak");
    } else {
        app_copy_str(g_after_exit, sizeof g_after_exit, g_up.target);
    }
    g_after_is_installer = false;
    g_quit_pending = true;            /* the question is still open: quit next frame */
    app_request_frame(a);
}

static void installer_done(app *a, int choice, void *ud)
{
    (void)ud;
    if (choice == 0) {
        g_quit_pending = true;
        app_request_frame(a);
    }
}

static void finish_download(app *a)
{
    char text[600];
    if (pc_atomic_load(&g_up.cancel)) {
        if (g_up.kind != UP_FLATPAK) (void)SDL_RemovePath(g_up.part);
        return;
    }
    if (g_up.kind == UP_FLATPAK) {
        switch (g_up.fp_result) {
        case UP_FP_UPDATED:
            snprintf(text, sizeof text,
                     "paint.c %s is installed. It starts the next time you open paint.c.\n\n"
                     "Restart now?", g_up.version);
            app_choice(a, "Update installed", text, UI_ICON_INFO, "Restart now", "Later", NULL,
                       0, 1, 0u, restart_done, NULL);
            break;
        case UP_FP_NOTHING:
            app_message(a, "Update",
                        "The update is not in the paint.c Flatpak repository yet. Try again "
                        "in a few minutes.",
                        UI_ICON_INFO, UI_DLG_OK, UI_DLG_OK, NULL, NULL);
            break;
        default:
            snprintf(text, sizeof text, "The update could not be installed (%s).",
                     g_up.dl_error[0] ? g_up.dl_error : "unknown error");
            flatpak_manual(a, text);
            break;
        }
        return;
    }
    if (!g_up.dl_ok) {
        snprintf(text, sizeof text, "%s\n\nThe release page opens so you can download it yourself.",
                 g_up.dl_error);
        app_message(a, "Update", text, UI_ICON_WARNING, UI_DLG_OK, UI_DLG_OK, NULL, NULL);
        open_release_page(a);
        return;
    }
    if (g_up.kind == UP_APPIMAGE) {
#ifndef _WIN32
        (void)chmod(g_up.part, 0755);
        if (rename(g_up.part, g_up.target) != 0) {
            (void)SDL_RemovePath(g_up.part);
            app_message(a, "Update",
                        "The new version could not replace the old AppImage (no write access "
                        "to its folder). The release page opens instead.",
                        UI_ICON_WARNING, UI_DLG_OK, UI_DLG_OK, NULL, NULL);
            open_release_page(a);
            return;
        }
#endif
        snprintf(text, sizeof text,
                 "paint.c %s is installed. It starts the next time you open paint.c.\n\n"
                 "Restart now?", g_up.version);
        app_choice(a, "Update installed", text, UI_ICON_INFO, "Restart now", "Later", NULL, 0, 1,
                   0u, restart_done, NULL);
    } else {
        /* the installer runs once paint.c has closed (now or later) */
        app_copy_str(g_after_exit, sizeof g_after_exit, g_up.target);
        g_after_is_installer = true;
        snprintf(text, sizeof text,
                 "The paint.c %s installer is ready. It starts when paint.c closes.\n\n"
                 "Close paint.c and install now?", g_up.version);
        app_choice(a, "Update ready", text, UI_ICON_INFO, "Install now", "Later", NULL, 0, 1, 0u,
                   installer_done, NULL);
    }
}

static void prompt_done(app *a, int choice, void *ud)
{
    (void)ud;
    if (choice != 0) return;
    switch (g_up.kind) {
    case UP_FLATPAK:
        start_flatpak_update(a);
        break;
    case UP_APPIMAGE:
    case UP_WIN_SETUP:
        if (g_up.url[0]) {
            start_download(a);
            break;
        }
        open_release_page(a);
        break;
    default:
        open_release_page(a);
        break;
    }
}

static void update_frame(app *a, app_doc *d, void *ud)
{
    uint32_t ph = pc_atomic_load(&g_up.phase);
    (void)d;
    (void)ud;
    if (g_quit_pending) {
        if (app_dialog_active(a)) {
            app_request_frame_at(a, a->now + 50u);
        } else {
            g_quit_pending = false;
            app_quit(a);
        }
    }
    if (ph == UP_CHECKING || ph == UP_DOWNLOADING) {
        app_request_frame_at(a, a->now + 200u);
        return;
    }
    if (ph == UP_CHECKED) {
        if (g_up.th) { SDL_WaitThread(g_up.th, NULL); g_up.th = NULL; }
        if (!g_up.ok || version_cmp(g_up.version, current_version()) <= 0) {
            pc_atomic_store(&g_up.phase, UP_IDLE);
            return;
        }
        /* wait for the start to settle (recovery questions, open dialogs) */
        if (app_dialog_active(a) || app_quitting(a)) {
            app_request_frame_at(a, a->now + 500u);
            return;
        }
        if (!g_up.prompted) {
            char text[400];
            const char *act = g_up.kind == UP_FLATPAK   ? "Install it now?"
                              : (g_up.kind == UP_PAGE_ONLY || !g_up.url[0])
                                  ? "Open the download page?"
                                  : "Download and install it now?";
            g_up.prompted = true;
            pc_atomic_store(&g_up.phase, UP_IDLE);
            snprintf(text, sizeof text, "paint.c %s is available. You have %s.\n\n%s",
                     g_up.version, current_version(), act);
            app_choice(a, "Update available", text, UI_ICON_INFO, "Update", "Not now", NULL, 0, 1,
                       0u, prompt_done, NULL);
        }
        return;
    }
    if (ph == UP_DOWNLOADED) {
        if (g_up.th) { SDL_WaitThread(g_up.th, NULL); g_up.th = NULL; }
        pc_atomic_store(&g_up.phase, UP_IDLE);
        g_up.progress_open = false;
        finish_download(a);
        return;
    }
}

static void update_quit(app *a, app_doc *d, void *ud)
{
    (void)a;
    (void)d;
    (void)ud;
    pc_atomic_store(&g_up.cancel, 1u);
    if (g_up.th) {
        SDL_DetachThread(g_up.th);   /* the process ends; the worker only touches g_up */
        g_up.th = NULL;
    }
}

static up_kind detect_kind(void)
{
    if (getenv("FLATPAK_ID")) return UP_FLATPAK;
#ifdef _WIN32
    {
        char un[2048];
        const char *exe = pal_dir(PAL_DIR_EXE);
        if (exe) {
            pal_path_join(un, sizeof un, exe, "uninstall.exe");
            if (pal_file_exists(un)) return UP_WIN_SETUP;
        }
    }
#else
    {
        const char *ai = getenv("APPIMAGE");
        if (ai && *ai && pal_file_exists(ai)) return UP_APPIMAGE;
    }
#endif
    return UP_PAGE_ONLY;
}

static bool g_hooked;

static void progress_free(void *st) { (void)st; }

/* The progress dialog is pushed lazily from the frame hook (a dialog push
 * from inside a choice callback is fine too, but keeping it here keeps one
 * place that owns it). */
static void update_progress_hook(app *a, app_doc *d, void *ud)
{
    static bool pushed;
    (void)d;
    (void)ud;
    if (g_up.progress_open && !pushed) {
        pushed = app_dialog_push(a, progress_frame, NULL, progress_free);
    }
    if (!g_up.progress_open) pushed = false;
}

void app_update_start(app *a)
{
    const char *off = getenv("PAINTC_NO_UPDATE_CHECK");
    const char *cache = pal_dir(PAL_DIR_CACHE);
    if (!a || (off && *off && strcmp(off, "0") != 0)) return;
    if (pc_atomic_load(&g_up.phase) != UP_IDLE || g_up.th) return;
    g_up.kind = detect_kind();
    app_copy_str(g_up.cache, sizeof g_up.cache, cache ? cache : "");
    if (!g_hooked) {
        (void)app_hook_add(a, APP_HOOK_FRAME, update_frame, NULL);
        (void)app_hook_add(a, APP_HOOK_FRAME, update_progress_hook, NULL);
        (void)app_hook_add(a, APP_HOOK_QUIT, update_quit, NULL);
        g_hooked = true;
    }
    pc_atomic_store(&g_up.cancel, 0u);
    pc_atomic_store(&g_up.phase, UP_CHECKING);
    g_up.th = SDL_CreateThread(check_thread, "paintc-update-check", NULL);
    if (!g_up.th) pc_atomic_store(&g_up.phase, UP_IDLE);
    app_request_frame(a);
}

void app_update_after_exit(char **argv)
{
    if (!g_after_exit[0]) return;
#ifdef _WIN32
    (void)argv;
    if (g_after_is_installer) {
        wchar_t w[2048];
        if (MultiByteToWideChar(CP_UTF8, 0, g_after_exit, -1, w, 2048))
            (void)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL);
    }
#else
    if (g_after_flatpak) {
        /* a new sandbox of the updated version, through the Flatpak portal */
        char *args[4];
        args[0] = (char *)"flatpak-spawn";
        args[1] = (char *)"--latest-version";
        args[2] = (char *)"paintc";
        args[3] = NULL;
        (void)argv;
        execvp(args[0], args);
        return;
    }
    if (!g_after_is_installer) {
        char *args[2];
        args[0] = g_after_exit;
        args[1] = NULL;
        (void)argv;
        execv(g_after_exit, args);   /* returns only on failure */
    }
#endif
}
