// gbinstall.c: Win32 installer window: pick the disc and a folder, then run installer\install.py with a pinned Python
// SPDX-License-Identifier: GPL-3.0-or-later
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <urlmon.h>
#include <uxtheme.h>
#include <wchar.h>
#include "lskin.h"
#include "wiicrypt.h"

#define NEED_FREE 4000000000ull   // extracted disc 2.9 GB, build files, downloads
enum { WM_APP_LOG = WM_APP + 1, WM_APP_STEP, WM_APP_PROGRESS, WM_APP_DONE };
enum { ID_DISC = 100, ID_DISC_B, ID_DEST, ID_DEST_B, ID_KEY, ID_KEY_B, ID_SHORTCUT, ID_INSTALL, ID_CANCEL, ID_PLAY, ID_LOG };

static HWND g_wnd, g_disc, g_dest, g_key, g_disc_b, g_dest_b, g_key_b, g_short, g_install, g_cancel, g_play, g_log;
static wchar_t g_kit[MAX_PATH];
static wchar_t g_err[512];
static HANDLE g_job, g_thread;
static volatile LONG g_cancelled;

typedef struct { wchar_t disc[MAX_PATH], dest[MAX_PATH], key[MAX_PATH]; int shortcut; } job_args;
static job_args g_args;

static void post_text(UINT msg, const wchar_t *s)
{
    wchar_t *copy = _wcsdup(s);
    if (copy && !PostMessageW(g_wnd, msg, 0, (LPARAM)copy))
        free(copy);
}

static void logw(const wchar_t *fmt, ...)
{
    wchar_t s[1024];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf(s, 1023, fmt, ap);
    va_end(ap);
    s[1023] = 0;
    post_text(WM_APP_LOG, s);
}

static void path_join(wchar_t *out, const wchar_t *a, const wchar_t *b)
{
    _snwprintf(out, MAX_PATH, L"%ls\\%ls", a, b);
    out[MAX_PATH - 1] = 0;
}

static int file_exists(const wchar_t *p) { return GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }

// ---------- pinned Python ----------

typedef struct { char version[32], url[512], sha[65]; } lock_row;

static int read_lock(const char *name, lock_row *r)
{
    wchar_t p[MAX_PATH];
    path_join(p, g_kit, L"installer\\tools.lock");
    FILE *f = _wfopen(p, L"r");
    if (!f)
        return -1;
    char line[1024], n[64], size[32];
    int ok = -1;
    while (fgets(line, sizeof line, f))
        if (line[0] != '#' && sscanf(line, "%63s %31s %511s %64s %31s", n, r->version, r->url, r->sha, size) == 5 &&
            !strcmp(n, name)) {
            ok = 0;
            break;
        }
    fclose(f);
    return ok;
}

static int file_sha256(const wchar_t *p, char hex[65])
{
    FILE *f = _wfopen(p, L"rb");
    if (!f)
        return -1;
    static unsigned char b[1 << 16];
    sha256_ctx c;
    sha256_init(&c);
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0)
        sha256_update(&c, b, n);
    fclose(f);
    unsigned char d[32];
    sha256_final(&c, d);
    for (int i = 0; i < 32; i++)
        sprintf(hex + 2 * i, "%02x", d[i]);
    return 0;
}

// Runs cmd hidden and waits. Returns the exit code, or -1 if it cannot start.
static long run_wait(wchar_t *cmd)
{
    STARTUPINFOW si = { 0 };
    si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, FALSE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi))
        return -1;
    AssignProcessToJobObject(g_job, pi.hProcess);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return (long)code;
}

static int ensure_python(const wchar_t *dest, wchar_t *python)
{
    lock_row r;
    if (read_lock("python", &r)) {
        _snwprintf(g_err, 511, L"installer\\tools.lock has no python row. Is the installer folder complete?");
        return -1;
    }
    wchar_t cache[MAX_PATH], dir[MAX_PATH], zip[MAX_PATH], part[MAX_PATH], wurl[512], name[MAX_PATH];
    path_join(cache, dest, L"downloads");
    CreateDirectoryW(dest, NULL);
    CreateDirectoryW(cache, NULL);
    _snwprintf(name, MAX_PATH, L"python-%hs", r.version);
    path_join(dir, cache, name);
    path_join(python, dir, L"python.exe");
    if (file_exists(python))
        return 0;
    MultiByteToWideChar(CP_UTF8, 0, r.url, -1, wurl, 512);
    const wchar_t *base = wcsrchr(wurl, L'/') + 1;
    char got[65] = "";
    // The release zip carries the pinned files in packages\, so an install needs no internet.
    wchar_t pkg[MAX_PATH];
    path_join(pkg, g_kit, L"packages");
    path_join(zip, pkg, base);
    if (file_sha256(zip, got) || strcmp(got, r.sha))
        path_join(zip, cache, base);
    if (file_sha256(zip, got) || strcmp(got, r.sha)) {
        post_text(WM_APP_STEP, L"Downloading Python");
        logw(L"downloading %ls", wurl);
        _snwprintf(part, MAX_PATH, L"%ls.part", zip);
        if (URLDownloadToFileW(NULL, wurl, part, 0, NULL) != S_OK) {
            _snwprintf(g_err, 511, L"The Python download failed. Check the internet connection, then click Retry.");
            return -1;
        }
        if (file_sha256(part, got) || strcmp(got, r.sha)) {
            _snwprintf(g_err, 511, L"The Python download does not match the pinned SHA-256. Click Retry.");
            return -1;
        }
        MoveFileExW(part, zip, MOVEFILE_REPLACE_EXISTING);
    }
    // Windows 10 1803 and later have tar.exe, which reads zip files.
    wchar_t cmd[3 * MAX_PATH + 64], sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    CreateDirectoryW(dir, NULL);
    _snwprintf(cmd, sizeof cmd / sizeof *cmd, L"\"%ls\\tar.exe\" -xf \"%ls\" -C \"%ls\"", sys, zip, dir);
    if (run_wait(cmd) != 0) {
        _snwprintf(cmd, sizeof cmd / sizeof *cmd,
                   L"powershell -NoProfile -Command \"Expand-Archive -Force -LiteralPath '%ls' -DestinationPath '%ls'\"",
                   zip, dir);
        run_wait(cmd);
    }
    if (!file_exists(python)) {
        _snwprintf(g_err, 511, L"Python cannot be unpacked into %ls.", dir);
        return -1;
    }
    return 0;
}

// ---------- the pipeline ----------

static void handle_line(char *line)
{
    wchar_t w[1024];
    MultiByteToWideChar(CP_UTF8, 0, line, -1, w, 1024);
    w[1023] = 0;
    if (!wcsncmp(w, L"@step ", 6))
        post_text(WM_APP_STEP, w + 6);
    else if (!wcsncmp(w, L"@progress ", 10)) {
        unsigned long long a = 0, b = 0;
        if (swscanf(w + 10, L"%llu %llu", &a, &b) == 2 && b)
            PostMessageW(g_wnd, WM_APP_PROGRESS, 0, (LPARAM)(a * 1000 / b));
    } else if (!wcsncmp(w, L"@error ", 7)) {
        wcsncpy(g_err, w + 7, 511);
        post_text(WM_APP_LOG, w + 1);
    } else if (!wcsncmp(w, L"@done", 5))
        post_text(WM_APP_LOG, L"Install finished.");
    else
        post_text(WM_APP_LOG, w);
}

static long run_pipeline(const wchar_t *python)
{
    wchar_t script[MAX_PATH], cmd[6 * MAX_PATH], key[MAX_PATH + 32] = L"";
    path_join(script, g_kit, L"installer\\install.py");
    if (g_args.key[0])
        _snwprintf(key, MAX_PATH + 32, L" --key-file \"%ls\"", g_args.key);
    _snwprintf(cmd, sizeof cmd / sizeof *cmd, L"\"%ls\" -B -u -X utf8 \"%ls\" install --disc \"%ls\" --dest \"%ls\"%ls",
               python, script, g_args.disc, g_args.dest, key);
    cmd[sizeof cmd / sizeof *cmd - 1] = 0;

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0))
        return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOW si = { 0 };
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    SetEnvironmentVariableW(L"PYTHONIOENCODING", L"utf-8");
    SetEnvironmentVariableW(L"CYGWIN", L"nodosfilewarning");
    BOOL ok = CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW | CREATE_SUSPENDED, NULL, g_kit, &si, &pi);
    CloseHandle(wr);
    if (!ok) {
        CloseHandle(rd);
        _snwprintf(g_err, 511, L"Python cannot start (%ls).", python);
        return -1;
    }
    // The job holds every child (gcc, wit), so Cancel stops them all.
    AssignProcessToJobObject(g_job, pi.hProcess);
    ResumeThread(pi.hThread);
    CloseHandle(pi.hThread);

    char buf[4096], line[2048];
    size_t ln = 0;
    DWORD got;
    while (ReadFile(rd, buf, sizeof buf, &got, NULL) && got)
        for (DWORD i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\n' || c == '\r') {
                line[ln] = 0;
                if (ln)
                    handle_line(line);
                ln = 0;
            } else if (ln < sizeof line - 1)
                line[ln++] = c;
        }
    CloseHandle(rd);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    return (long)code;
}

static void make_shortcut(const wchar_t *target)
{
    wchar_t desk[MAX_PATH], lnk[MAX_PATH], dir[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, desk) != S_OK)
        return;
    path_join(lnk, desk, L"GBWii.lnk");
    wcsncpy(dir, target, MAX_PATH);
    wchar_t *s = wcsrchr(dir, L'\\');
    if (s)
        *s = 0;
    IShellLinkW *sl;
    if (FAILED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW, (void **)&sl)))
        return;
    IShellLinkW_SetPath(sl, target);
    IShellLinkW_SetWorkingDirectory(sl, dir);
    IShellLinkW_SetDescription(sl, L"GBWii launcher");
    IPersistFile *pf;
    if (SUCCEEDED(IShellLinkW_QueryInterface(sl, &IID_IPersistFile, (void **)&pf))) {
        if (SUCCEEDED(IPersistFile_Save(pf, lnk, TRUE)))
            logw(L"shortcut: %ls", lnk);
        IPersistFile_Release(pf);
    }
    IShellLinkW_Release(sl);
}

static DWORD WINAPI worker(void *arg)
{
    (void)arg;
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    g_err[0] = 0;
    wchar_t python[MAX_PATH];
    long code = ensure_python(g_args.dest, python);
    if (!code && !g_cancelled)
        code = run_pipeline(python);
    if (!code && !g_cancelled && g_args.shortcut) {
        wchar_t t[MAX_PATH];
        path_join(t, g_args.dest, L"gbwii\\gblaunch.exe");
        make_shortcut(t);
    }
    CoUninitialize();
    PostMessageW(g_wnd, WM_APP_DONE, 0, g_cancelled ? -2 : code);
    return 0;
}

// ---------- window ----------

// Layout in 96 dpi pixels, in the style of gblaunch.
#define CLIENT_W 640
#define MARGIN   28
#define CONT_W   (CLIENT_W - 2 * MARGIN)
#define HEAD_H   84
#define BROWSE_W 96
#define FLD_W    (CONT_W - BROWSE_W - 8)
#define FLD_H    32
#define ROW(i)   (HEAD_H + 16 + (i) * 64)   // the label line, with the field 22 below it
#define SHORT_Y  ROW(3)
#define STAT_Y   (SHORT_Y + 46)
#define BAR_Y    (STAT_Y + 28)
#define LOG_Y    (BAR_Y + 22)
#define LOG_H    170
#define FOOT_Y   (LOG_Y + LOG_H + 26)
#define FOOT_H   40
#define CLIENT_H (FOOT_Y + FOOT_H + 20)
#define INST_W   140
#define CANC_W   104
#define PLAY_W   170

enum { ST_READY, ST_BUSY, ST_GOOD, ST_FAIL };

typedef struct {
    HWND *wnd;
    int id;
    const wchar_t *cls, *text;
    DWORD style;
    int x, y, w, h;
} ctl_def;

#define OD (BS_OWNERDRAW | WS_TABSTOP)
#define ED (ES_AUTOHSCROLL | WS_TABSTOP)
// Creation order is the tab order.
static const ctl_def g_defs[] = {
    { &g_disc, ID_DISC, L"EDIT", L"", ED, MARGIN, ROW(0) + 22, FLD_W, FLD_H },
    { &g_disc_b, ID_DISC_B, L"BUTTON", L"Browse", OD, MARGIN + FLD_W + 8, ROW(0) + 22, BROWSE_W, FLD_H },
    { &g_dest, ID_DEST, L"EDIT", L"", ED, MARGIN, ROW(1) + 22, FLD_W, FLD_H },
    { &g_dest_b, ID_DEST_B, L"BUTTON", L"Browse", OD, MARGIN + FLD_W + 8, ROW(1) + 22, BROWSE_W, FLD_H },
    { &g_key, ID_KEY, L"EDIT", L"", ED, MARGIN, ROW(2) + 22, FLD_W, FLD_H },
    { &g_key_b, ID_KEY_B, L"BUTTON", L"Browse", OD, MARGIN + FLD_W + 8, ROW(2) + 22, BROWSE_W, FLD_H },
    { &g_short, ID_SHORTCUT, L"BUTTON", L"Make a desktop shortcut", OD, MARGIN, SHORT_Y, 300, 30 },
    { &g_install, ID_INSTALL, L"BUTTON", L"Install", OD, CLIENT_W - MARGIN - INST_W, FOOT_Y, INST_W, FOOT_H },
    { &g_cancel, ID_CANCEL, L"BUTTON", L"Cancel", OD, CLIENT_W - MARGIN - INST_W - 10 - CANC_W, FOOT_Y, CANC_W, FOOT_H },
    { &g_play, ID_PLAY, L"BUTTON", L"Start GBWii", OD, MARGIN, FOOT_Y, PLAY_W, FOOT_H },
    { &g_log, ID_LOG, L"EDIT", L"", ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL | WS_VSCROLL, MARGIN, LOG_Y, CONT_W,
      LOG_H },
};
#define NDEFS (int)(sizeof g_defs / sizeof *g_defs)

static const struct { const wchar_t *label, *hint; } g_rows[] = {
    { L"Disc image", L"ISO or WBFS of the USA disc, RGQE70" },
    { L"Install folder", L"About 4 GB of free space" },
    { L"Wii key file", L"Optional. Without it, the installer uses wit." },
};

static HBRUSH g_br_input;
static HFONT g_mono;
static HICON g_logo;
static int g_dpi_fixed;   // preview: a set DPI that ignores the monitor
static int g_shortcut = 1, g_state = ST_READY, g_pos;
static wchar_t g_step[256] = L"Ready";

#define S(v) sk_px(v)

static RECT lrect(int x, int y, int w, int h)
{
    RECT r = { S(x), S(y), S(x + w), S(y + h) };
    return r;
}

static int dpi_of(HWND w)
{
    typedef UINT (WINAPI *fn)(HWND);
    fn f = (fn)(void (*)(void))GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (g_dpi_fixed)
        return g_dpi_fixed;
    if (f && w && f(w))
        return (int)f(w);
    HDC dc = GetDC(NULL);
    int d = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(NULL, dc);
    return d;
}

static void window_rect(RECT *r, DWORD style, int dpi)
{
    typedef BOOL (WINAPI *fn)(RECT *, DWORD, BOOL, DWORD, UINT);
    fn f = (fn)(void (*)(void))GetProcAddress(GetModuleHandleW(L"user32.dll"), "AdjustWindowRectExForDpi");
    SetRect(r, 0, 0, S(CLIENT_W), S(CLIENT_H));
    if (!f || !f(r, style, FALSE, 0, (UINT)dpi))
        AdjustWindowRect(r, style, FALSE);
}

static void get_text(HWND h, wchar_t *out)
{
    GetWindowTextW(h, out, MAX_PATH);
    size_t n = wcslen(out);
    // A trailing backslash would escape the closing quote on the command line.
    while (n > 3 && out[n - 1] == L'\\')
        out[--n] = 0;
}

static void browse_file(HWND edit, const wchar_t *filter, const wchar_t *title)
{
    wchar_t p[MAX_PATH] = L"";
    OPENFILENAMEW o = { 0 };
    o.lStructSize = sizeof o;
    o.hwndOwner = g_wnd;
    o.lpstrFilter = filter;
    o.lpstrFile = p;
    o.nMaxFile = MAX_PATH;
    o.lpstrTitle = title;
    o.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;
    if (GetOpenFileNameW(&o))
        SetWindowTextW(edit, p);
}

static void browse_folder(void)
{
    BROWSEINFOW b = { 0 };
    b.hwndOwner = g_wnd;
    b.lpszTitle = L"Install folder. The installer makes gbwii\\, build\\ and downloads\\ in it.";
    b.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE id = SHBrowseForFolderW(&b);
    wchar_t p[MAX_PATH];
    if (id && SHGetPathFromIDListW(id, p))
        SetWindowTextW(g_dest, p);
    if (id)
        CoTaskMemFree(id);
}

static void status_dirty(void)
{
    RECT r = lrect(MARGIN, STAT_Y, CONT_W, BAR_Y + 10 - STAT_Y);
    InvalidateRect(g_wnd, &r, FALSE);
}

static void set_status(int state, const wchar_t *text)
{
    g_state = state;
    wcsncpy(g_step, text, 255);
    g_step[255] = 0;
    status_dirty();
}

static void set_busy(int busy)
{
    HWND on[] = { g_install, g_disc, g_dest, g_key, g_disc_b, g_dest_b, g_key_b, g_short };
    for (size_t i = 0; i < sizeof on / sizeof *on; i++)
        EnableWindow(on[i], !busy);
    EnableWindow(g_cancel, busy);
    InvalidateRect(g_wnd, NULL, FALSE);
}

static void start(void)
{
    get_text(g_disc, g_args.disc);
    get_text(g_dest, g_args.dest);
    get_text(g_key, g_args.key);
    g_args.shortcut = g_shortcut;
    if (!file_exists(g_args.disc)) {
        MessageBoxW(g_wnd, L"Choose the disc image (ISO or WBFS) of Ghostbusters: The Video Game for Wii, USA.", L"GBWii",
                    MB_ICONWARNING);
        return;
    }
    if (!g_args.dest[0]) {
        MessageBoxW(g_wnd, L"Choose an install folder.", L"GBWii", MB_ICONWARNING);
        return;
    }
    if (g_args.key[0] && !file_exists(g_args.key)) {
        MessageBoxW(g_wnd, L"The key file does not exist. Clear the field to read the disc with wit.", L"GBWii",
                    MB_ICONWARNING);
        return;
    }
    SHCreateDirectoryExW(NULL, g_args.dest, NULL);
    ULARGE_INTEGER freeb;
    if (GetDiskFreeSpaceExW(g_args.dest, &freeb, NULL, NULL) && freeb.QuadPart < NEED_FREE &&
        MessageBoxW(g_wnd, L"The install needs about 4 GB of free space and the drive has less. Continue?", L"GBWii",
                    MB_YESNO | MB_ICONWARNING) != IDYES)
        return;
    if (g_job)
        CloseHandle(g_job);
    g_job = CreateJobObjectW(NULL, NULL);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION li = { 0 };
    li.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(g_job, JobObjectExtendedLimitInformation, &li, sizeof li);
    g_cancelled = 0;
    g_pos = 0;
    set_status(ST_BUSY, L"Starting");
    ShowWindow(g_play, SW_HIDE);
    set_busy(1);
    g_thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
}

static void append_log(const wchar_t *s)
{
    int n = GetWindowTextLengthW(g_log);
    SendMessageW(g_log, EM_SETSEL, n, n);
    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)s);
    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)L"\r\n");
}

static void layout(void)
{
    HDC dc = GetDC(g_wnd);
    TEXTMETRICW tm;
    HGDIOBJ old = SelectObject(dc, sk_font(SKF_BODY));
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(g_wnd, dc);
    if (g_mono)
        DeleteObject(g_mono);
    g_mono = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                         CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    for (int i = 0; i < NDEFS; i++) {
        const ctl_def *d = &g_defs[i];
        RECT r = lrect(d->x, d->y, d->w, d->h);
        HWND h = *d->wnd;
        SendMessageW(h, WM_SETFONT, (WPARAM)(h == g_log ? g_mono : sk_font(SKF_BODY)), FALSE);
        if (h == g_log)
            // Inside the frame that paint() draws, with the scroll bar on the right edge.
            MoveWindow(h, r.left + S(10), r.top + S(8), r.right - r.left - S(12), r.bottom - r.top - S(16), FALSE);
        else if (!wcscmp(d->cls, L"EDIT"))
            MoveWindow(h, r.left + S(10), r.top + (r.bottom - r.top - tm.tmHeight) / 2, r.right - r.left - S(20),
                       tm.tmHeight, FALSE);
        else
            MoveWindow(h, r.left, r.top, r.right - r.left, r.bottom - r.top, FALSE);
    }
    if (g_logo)
        DestroyIcon(g_logo);
    g_logo = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, S(44), S(44), 0);
    InvalidateRect(g_wnd, NULL, TRUE);
}

static void paint(HDC dc)
{
    RECT rc, r;
    GetClientRect(g_wnd, &rc);
    sk_fill(dc, &rc, SK_BG);
    r = rc;
    r.bottom = S(HEAD_H);
    sk_grad(dc, &r, SK_HEAD_TOP, 255, SK_BG, 255, 1);
    if (g_logo)
        DrawIconEx(dc, S(MARGIN), S((HEAD_H - 44) / 2), g_logo, S(44), S(44), 0, NULL, DI_NORMAL);
    r = lrect(MARGIN + 58, 16, CONT_W - 58, 34);
    sk_text(dc, SKF_TITLE, L"Ghostbusters", &r, SK_TEXT, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    r = lrect(MARGIN + 59, 50, CONT_W - 59, 18);
    sk_text(dc, SKF_SMALL, L"The Video Game  \x00B7  Wii  \x00B7  Installer", &r, SK_MUTED,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    HWND focus = GetFocus(), edits[] = { g_disc, g_dest, g_key };
    for (int i = 0; i < 3; i++) {
        r = lrect(MARGIN, ROW(i), CONT_W, 18);
        sk_text(dc, SKF_SEMI, g_rows[i].label, &r, SK_TEXT, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        sk_text(dc, SKF_SMALL, g_rows[i].hint, &r, SK_MUTED, DT_RIGHT | DT_SINGLELINE | DT_VCENTER);
        r = lrect(MARGIN, ROW(i) + 22, FLD_W, FLD_H);
        sk_round(dc, &r, S(6), IsWindowEnabled(edits[i]) ? SK_INPUT : SK_BTN_LO,
                 edits[i] == focus ? SK_ACCENT : SK_BTN_LINE, 1);
    }

    static const COLORREF dot_col[] = { SK_MUTED, SK_BUSY, SK_GOOD, SK_RED };
    float dot = (float)S(8);
    sk_ellipse(dc, (float)S(MARGIN + 1), S(STAT_Y) + (S(20) - dot) / 2, dot, dot, dot_col[g_state]);
    r = lrect(MARGIN + 18, STAT_Y, CONT_W - 18, 20);
    sk_text(dc, SKF_SEMI, g_step, &r, SK_TEXT, DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
    r = lrect(MARGIN, BAR_Y, CONT_W, 8);
    sk_round(dc, &r, S(4), SK_BTN_LO, SK_BTN_LINE, 1);
    if (g_pos > 0) {
        int save = SaveDC(dc);
        IntersectClipRect(dc, r.left, r.top, r.left + MulDiv(r.right - r.left, g_pos, 1000), r.bottom);
        sk_round(dc, &r, S(4), g_state == ST_FAIL ? SK_RED : SK_ACCENT, CLR_INVALID, 0);
        RestoreDC(dc, save);
    }
    r = lrect(MARGIN, LOG_Y, CONT_W, LOG_H);
    sk_round(dc, &r, S(8), SK_INPUT, SK_BTN_LINE, 1);
    r = lrect(MARGIN, FOOT_Y - 13, CONT_W, 1);
    sk_fill(dc, &r, SK_LINE);
}

static int is_primary(int id) { return id == ID_PLAY || (id == ID_INSTALL && !IsWindowVisible(g_play)); }

static void draw_toggle(HDC dc, RECT r, int hot, int off, const wchar_t *text)
{
    int h = S(22), w = S(40), top = r.top + (r.bottom - r.top - h) / 2;
    RECT t = { r.left, top, r.left + w, top + h }, txt = { r.left + w + S(10), r.top, r.right, r.bottom };
    COLORREF track = g_shortcut ? (hot ? SK_ACCENT_HI : SK_ACCENT) : (hot ? SK_BTN_HI : SK_BTN);
    if (off)
        track = SK_BTN_LO;
    sk_round(dc, &t, h / 2.f, track, g_shortcut ? CLR_INVALID : SK_BTN_LINE, 1);
    float k = h - S(8);
    sk_ellipse(dc, g_shortcut ? t.right - S(4) - k : t.left + S(4), top + S(4), k, k,
               g_shortcut ? SK_ON_ACCENT : SK_MUTED);
    sk_text(dc, SKF_BODY, text, &txt, off ? SK_DIM : SK_TEXT, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
}

static void draw_button(const DRAWITEMSTRUCT *d)
{
    RECT r = { 0, 0, d->rcItem.right - d->rcItem.left, d->rcItem.bottom - d->rcItem.top };
    int hot = GetWindowLongPtrW(d->hwndItem, GWLP_USERDATA) != 0, down = d->itemState & ODS_SELECTED;
    int off = d->itemState & ODS_DISABLED;
    int focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);
    int id = (int)d->CtlID, primary = is_primary(id);
    float rad = S(primary ? 9 : 7);
    wchar_t text[64];
    GetWindowTextW(d->hwndItem, text, 64);
    HDC dc = CreateCompatibleDC(d->hDC);
    HBITMAP bm = CreateCompatibleBitmap(d->hDC, r.right, r.bottom);
    HGDIOBJ oldbm = SelectObject(dc, bm);
    sk_fill(dc, &r, SK_BG);
    if (id == ID_SHORTCUT)
        draw_toggle(dc, r, hot, off, text);
    else {
        COLORREF fg;
        if (primary) {
            sk_round(dc, &r, rad, off ? SK_BTN_LO : down ? SK_ACCENT_LO : hot ? SK_ACCENT_HI : SK_ACCENT, CLR_INVALID, 1);
            fg = off ? SK_DIM : SK_ON_ACCENT;
            if (!off) {
                RECT shine = { r.left + S(1), r.top + S(1), r.right - S(1), r.top + (r.bottom - r.top) / 2 };
                sk_grad(dc, &shine, RGB(255, 255, 255), down ? 0 : 34, RGB(255, 255, 255), 0, 1);
            }
        } else {
            sk_round(dc, &r, rad, off || down ? SK_BTN_LO : hot ? SK_BTN_HI : SK_BTN, off ? SK_BTN_LO : SK_BTN_LINE, 1);
            fg = off ? SK_DIM : SK_TEXT;
        }
        sk_text(dc, primary ? SKF_HEAD : SKF_SEMI, text, &r, fg, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    if (focus) {
        RECT f = r;
        InflateRect(&f, -S(2), -S(2));
        sk_outline(dc, id == ID_SHORTCUT ? &r : &f, S(5), primary ? SK_ON_ACCENT : SK_ACCENT, S(15) / 10.f);
    }
    BitBlt(d->hDC, d->rcItem.left, d->rcItem.top, r.right, r.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldbm);
    DeleteObject(bm);
    DeleteDC(dc);
}

// Hover state for the owner-drawn buttons, kept in GWLP_USERDATA.
static LRESULT CALLBACK button_proc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)ref;
    (void)id;
    switch (m) {
    case WM_MOUSEMOVE:
        if (!GetWindowLongPtrW(h, GWLP_USERDATA)) {
            TRACKMOUSEEVENT t = { sizeof t, TME_LEAVE, h, 0 };
            SetWindowLongPtrW(h, GWLP_USERDATA, 1);
            TrackMouseEvent(&t);
            InvalidateRect(h, NULL, FALSE);
        }
        break;
    case WM_MOUSELEAVE:
        SetWindowLongPtrW(h, GWLP_USERDATA, 0);
        InvalidateRect(h, NULL, FALSE);
        break;
    case WM_SETCURSOR:
        if (IsWindowEnabled(h)) {
            SetCursor(LoadCursor(NULL, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    }
    return DefSubclassProc(h, m, wp, lp);
}

static void create_controls(HWND w)
{
    for (int i = 0; i < NDEFS; i++) {
        const ctl_def *d = &g_defs[i];
        HWND h = CreateWindowW(d->cls, d->text, WS_CHILD | WS_VISIBLE | d->style, 0, 0, 0, 0, w, (HMENU)(INT_PTR)d->id,
                               NULL, NULL);
        *d->wnd = h;
        if (d->style & BS_OWNERDRAW)
            SetWindowSubclass(h, button_proc, 1, 0);
    }
    SetWindowTheme(g_log, L"DarkMode_Explorer", NULL);
    SendMessageW(g_log, EM_SETLIMITTEXT, 0, 0);
    ShowWindow(g_play, SW_HIDE);
    EnableWindow(g_cancel, FALSE);
    wchar_t def[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, def) == S_OK) {
        wcsncat(def, L"\\Programs\\GBWii", MAX_PATH - wcslen(def) - 1);
        SetWindowTextW(g_dest, def);
    }
}

static void dark_frame(HWND w)
{
    BOOL on = TRUE;
    COLORREF cap = SK_HEAD_TOP, border = SK_LINE;
    DWORD round = 2;   // DWMWCP_ROUND
    // 20 is DWMWA_USE_IMMERSIVE_DARK_MODE, 19 on Windows 10 before 20H1.
    if (DwmSetWindowAttribute(w, 20, &on, sizeof on))
        DwmSetWindowAttribute(w, 19, &on, sizeof on);
    DwmSetWindowAttribute(w, 33, &round, sizeof round);
    DwmSetWindowAttribute(w, 34, &border, sizeof border);
    DwmSetWindowAttribute(w, 35, &cap, sizeof cap);
}

static void apply_dpi(int dpi)
{
    sk_set_dpi(dpi);
    layout();
}

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE: {
        RECT r;
        g_wnd = w;
        g_br_input = CreateSolidBrush(SK_INPUT);
        create_controls(w);
        int dpi = dpi_of(w);
        apply_dpi(dpi);
        window_rect(&r, GetWindowLongW(w, GWL_STYLE), dpi);
        SetWindowPos(w, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        dark_frame(w);
        return 0;
    }
    case WM_DPICHANGED:
        if (!g_dpi_fixed) {
            const RECT *s = (const RECT *)lp;
            apply_dpi(HIWORD(wp));
            SetWindowPos(w, NULL, s->left, s->top, s->right - s->left, s->bottom - s->top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        RECT rc;
        HDC dc = BeginPaint(w, &ps);
        GetClientRect(w, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, rc.right, rc.bottom);
        HGDIOBJ old = SelectObject(mem, bm);
        paint(mem);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bm);
        DeleteDC(mem);
        EndPaint(w, &ps);
        return 0;
    }
    case WM_PRINTCLIENT:
        paint((HDC)wp);
        return 0;
    case WM_DRAWITEM:
        draw_button((const DRAWITEMSTRUCT *)lp);
        return TRUE;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT: {
        // The read-only log and the disabled fields come here as STATIC.
        HDC dc = (HDC)wp;
        HWND c = (HWND)lp;
        SetTextColor(dc, c == g_log ? SK_MUTED : IsWindowEnabled(c) ? SK_TEXT : SK_DIM);
        SetBkColor(dc, c == g_log || IsWindowEnabled(c) ? SK_INPUT : SK_BTN_LO);
        if (c != g_log && !IsWindowEnabled(c)) {
            static HBRUSH lo;
            if (!lo)
                lo = CreateSolidBrush(SK_BTN_LO);
            return (LRESULT)lo;
        }
        return (LRESULT)g_br_input;
    }
    case DM_GETDEFID:
        return MAKELRESULT(IsWindowVisible(g_play) ? ID_PLAY : ID_INSTALL, DC_HASDEFID);
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_DISC_B:
            browse_file(g_disc, L"Wii disc image (*.iso, *.wbfs)\0*.iso;*.wbfs\0All files\0*.*\0", L"Disc image");
            break;
        case ID_DEST_B:
            browse_folder();
            break;
        case ID_KEY_B:
            browse_file(g_key, L"Key file (keys.bin, *.txt, *.bin)\0*.bin;*.txt\0All files\0*.*\0", L"Wii key file");
            break;
        case ID_DISC:
        case ID_DEST:
        case ID_KEY:
            if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS)
                InvalidateRect(w, NULL, FALSE);
            break;
        case ID_SHORTCUT:
            g_shortcut = !g_shortcut;
            InvalidateRect(g_short, NULL, FALSE);
            break;
        case ID_INSTALL:
            // Enter reaches here through DM_GETDEFID even while the button is disabled.
            if (IsWindowEnabled(g_install) && !g_thread)
                start();
            break;
        case ID_CANCEL:
            if (g_job && g_thread) {
                InterlockedExchange(&g_cancelled, 1);
                TerminateJobObject(g_job, 1);
                append_log(L"Cancelled. Click Retry to continue where it stopped.");
            }
            break;
        case ID_PLAY: {
            wchar_t t[MAX_PATH], d[MAX_PATH];
            if (!IsWindowVisible(g_play))
                break;
            path_join(d, g_args.dest, L"gbwii");
            path_join(t, d, L"gblaunch.exe");
            ShellExecuteW(w, L"open", t, NULL, d, SW_SHOWNORMAL);
            break;
        }
        }
        return 0;
    case WM_APP_LOG:
    case WM_APP_STEP: {
        wchar_t *s = (wchar_t *)lp;
        if (m == WM_APP_STEP) {
            g_pos = 0;
            set_status(ST_BUSY, s);
        }
        append_log(s);
        free(s);
        return 0;
    }
    case WM_APP_PROGRESS:
        g_pos = (int)lp;
        status_dirty();
        return 0;
    case WM_APP_DONE:
        WaitForSingleObject(g_thread, INFINITE);
        CloseHandle(g_thread);
        g_thread = NULL;
        if (lp == 0) {
            g_pos = 1000;
            set_status(ST_GOOD, L"Installed");
            SetWindowTextW(g_install, L"Install again");
            ShowWindow(g_play, SW_SHOW);
        } else {
            set_status(ST_FAIL, lp == -2 ? L"Cancelled" : L"The install stopped. See the log, then click Retry.");
            SetWindowTextW(g_install, L"Retry");
        }
        set_busy(0);
        if (lp == 0)
            SetFocus(g_play);
        else if (lp != -2 && g_err[0])
            MessageBoxW(w, g_err, L"GBWii installer", MB_ICONERROR);
        return 0;
    case WM_CLOSE:
        if (g_thread && MessageBoxW(w, L"Stop the install?", L"GBWii", MB_YESNO | MB_ICONQUESTION) != IDYES)
            return 0;
        if (g_job)
            TerminateJobObject(g_job, 1);
        DestroyWindow(w);
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(w, m, wp, lp);
}

// PrintWindow gives a black image for a window that was never shown, so each control prints itself.
static void print_tree(HWND parent, HDC dc, int ox, int oy)
{
    for (HWND c = GetWindow(parent, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        RECT r;
        POINT o;
        if (!(GetWindowLongW(c, GWL_STYLE) & WS_VISIBLE))
            continue;
        GetWindowRect(c, &r);
        MapWindowPoints(NULL, parent, (POINT *)&r, 2);
        SetViewportOrgEx(dc, ox + r.left, oy + r.top, &o);
        SendMessageW(c, WM_PRINT, (WPARAM)dc, PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND);
        SetViewportOrgEx(dc, o.x, o.y, NULL);
    }
}

// --render-preview FILE: paints the hidden window into a 24-bit BMP. Nothing is installed.
static int render_preview(HWND w, const wchar_t *out)
{
    RECT rc;
    GetClientRect(w, &rc);
    BITMAPINFOHEADER bi = { sizeof bi, rc.right, -rc.bottom, 1, 32, BI_RGB, 0, 0, 0, 0, 0 };
    void *bits = NULL;
    HDC scr = GetDC(NULL), dc = CreateCompatibleDC(scr);
    HBITMAP bm = CreateDIBSection(scr, (BITMAPINFO *)&bi, DIB_RGB_COLORS, &bits, NULL, 0);
    ReleaseDC(NULL, scr);
    if (!bm)
        return 1;
    HGDIOBJ old = SelectObject(dc, bm);
    paint(dc);
    print_tree(w, dc, 0, 0);
    GdiFlush();
    int ok = 0, stride = (rc.right * 3 + 3) & ~3;
    DWORD size = (DWORD)(stride * rc.bottom), put;
    BITMAPFILEHEADER fh = { 0x4D42, sizeof fh + sizeof bi + size, 0, 0, sizeof fh + sizeof bi };
    BITMAPINFOHEADER oh = { sizeof oh, rc.right, rc.bottom, 1, 24, BI_RGB, size, 2835, 2835, 0, 0 };
    unsigned char *pix = calloc(size, 1);
    HANDLE f = CreateFileW(out, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (pix && f != INVALID_HANDLE_VALUE) {
        for (int y = 0; y < rc.bottom; y++)
            for (int x = 0; x < rc.right; x++)
                memcpy(pix + (rc.bottom - 1 - y) * stride + x * 3, (unsigned char *)bits + (y * rc.right + x) * 4, 3);
        ok = WriteFile(f, &fh, sizeof fh, &put, NULL) && WriteFile(f, &oh, sizeof oh, &put, NULL) &&
             WriteFile(f, pix, size, &put, NULL);
    }
    if (f != INVALID_HANDLE_VALUE)
        CloseHandle(f);
    free(pix);
    SelectObject(dc, old);
    DeleteObject(bm);
    DeleteDC(dc);
    return !ok;
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show)
{
    (void)prev;
    (void)cmdline;
    int argc = 0;
    wchar_t **argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    const wchar_t *preview = NULL;
    for (int i = 1; argv && i + 1 < argc; i++) {
        if (!wcscmp(argv[i], L"--render-preview"))
            preview = argv[++i];
        else if (!wcscmp(argv[i], L"--scale"))
            g_dpi_fixed = (int)(_wtof(argv[++i]) * 96 + 0.5);
    }
    if (preview && g_dpi_fixed < 48)
        g_dpi_fixed = 96;
    if (!preview)
        g_dpi_fixed = 0;   // --scale is for previews only

    GetModuleFileNameW(NULL, g_kit, MAX_PATH);
    wchar_t *slash = wcsrchr(g_kit, L'\\');
    if (slash)
        *slash = 0;
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&ic);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    sk_start();

    WNDCLASSEXW wc = { 0 };
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON), GetSystemMetrics(SM_CYICON),
                          0);
    wc.hIconSm = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                            GetSystemMetrics(SM_CYSMICON), 0);
    wc.lpszClassName = L"GBWiiInstaller";
    RegisterClassExW(&wc);
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    HWND w = CreateWindowW(wc.lpszClassName, L"GBWii installer", style, CW_USEDEFAULT, CW_USEDEFAULT, 400, 400, NULL,
                           NULL, inst, NULL);
    if (!w)
        return 1;
    if (preview) {
        int rc = render_preview(w, preview);
        DestroyWindow(w);
        LocalFree(argv);
        return rc;
    }
    LocalFree(argv);

    // Centre on the work area of the monitor the window opened on.
    MONITORINFO mi = { .cbSize = sizeof mi };
    RECT wr;
    GetWindowRect(w, &wr);
    if (GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi)) {
        int ww = wr.right - wr.left, wh = wr.bottom - wr.top;
        SetWindowPos(w, NULL, mi.rcWork.left + (mi.rcWork.right - mi.rcWork.left - ww) / 2,
                     mi.rcWork.top + (mi.rcWork.bottom - mi.rcWork.top - wh) / 2, 0, 0,
                     SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    ShowWindow(w, show);
    SetFocus(g_disc);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
        if (!IsDialogMessageW(w, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    CoUninitialize();
    return 0;
}
