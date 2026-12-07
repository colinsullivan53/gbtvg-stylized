// gblaunch.c: Win32 launcher for gbwii.exe: disc check, settings shortcuts, play, co-op, logs (dark theme)
// SPDX-License-Identifier: GPL-3.0-or-later
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <dwmapi.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <wchar.h>
#include "discid.h"
#include "lcore.h"
#include "lskin.h"

#define GAME_ID   "RGQE70"
#define GAME_REV  1
#define NEED_FREE 3200000000ull   // the extracted disc is 2.92 GB

enum { ID_PLAY = 100, ID_SELECT, ID_SAVES, ID_BINDINGS, ID_QUIT, ID_STATUS, ID_HOST, ID_JOIN, ID_ADDR, ID_PORT,
       ID_LOCAL, ID_LOGS, ID_FULL, ID_SCALE, ID_AA, ID_MSAA, ID_BEAM, ID_NAME };
enum { WM_APP_STATUS = WM_APP + 1, WM_APP_DONE };   // lParam of STATUS is a malloc'd string

static HWND g_wnd, g_status, g_play, g_select, g_host, g_join, g_addr, g_port, g_local, g_name;
static HWND g_full, g_scale, g_aa, g_msaa, g_beam;
static wchar_t g_dir[MAX_PATH];       // folder of the launcher, no trailing slash
static wchar_t g_image[MAX_PATH];     // disc image to extract
static int g_have_extract, g_busy, g_fullscreen;
enum { CHIP_OK, CHIP_IMAGE, CHIP_NONE, CHIP_BAD, CHIP_WORK, CHIP_RUN };
static int g_chip = CHIP_NONE;
static int g_pct = -1;               // extract progress for the bar, -1 hides it

static void path_join(wchar_t *out, const wchar_t *rel)
{
    _snwprintf(out, MAX_PATH, L"%ls\\%ls", g_dir, rel);
    out[MAX_PATH - 1] = 0;
}

static int file_exists(const wchar_t *p)
{
    DWORD a = GetFileAttributesW(p);
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

static void set_status(const wchar_t *s) { SetWindowTextW(g_status, s); }

static char *to_utf8(const wchar_t *w)
{
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *o = calloc(n > 0 ? n : 1, 1);
    if (o && n > 0)
        WideCharToMultiByte(CP_UTF8, 0, w, -1, o, n, NULL, NULL);
    return o;
}

static void from_utf8(const char *s, wchar_t *out, int n)
{
    if (!MultiByteToWideChar(CP_UTF8, 0, s, -1, out, n))
        out[0] = 0;
    out[n - 1] = 0;
}

// Whole file as a malloc'd NUL-terminated string, empty when the file is missing.
static char *read_text(const wchar_t *rel)
{
    wchar_t p[MAX_PATH];
    path_join(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    DWORD sz = h == INVALID_HANDLE_VALUE ? 0 : GetFileSize(h, NULL), got = 0;
    if (sz == INVALID_FILE_SIZE || sz > (1u << 20))
        sz = 0;
    char *b = calloc(sz + 1, 1);
    if (b && sz && !ReadFile(h, b, sz, &got, NULL))
        got = 0;
    if (b)
        b[got] = 0;
    if (h != INVALID_HANDLE_VALUE)
        CloseHandle(h);
    return b;
}

static int write_text(const wchar_t *rel, const char *t)
{
    wchar_t p[MAX_PATH];
    path_join(p, rel);
    HANDLE h = CreateFileW(p, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE)
        return 0;
    DWORD put = 0, n = (DWORD)strlen(t);
    int ok = WriteFile(h, t, n, &put, NULL) && put == n;
    CloseHandle(h);
    return ok;
}

// Sets one key of an ini file in the launcher folder. Other lines stay as they are.
static void ini_put(const wchar_t *file, const char *sec, const char *key, const char *val)
{
    char *old = read_text(file);
    if (!old)
        return;
    size_t n = strlen(old) + 512;
    char *neu = malloc(n);
    if (neu && lc_ini_set(old, sec, key, val, neu, n) > 0 && !write_text(file, neu))
        set_status(L"Cannot save settings. Is the folder read-only?");
    free(neu);
    free(old);
}

static int ini_text(const wchar_t *file, const char *sec, const char *key, char *out, size_t n)
{
    char *t = read_text(file);
    int r = t && lc_ini_get(t, sec, key, out, n);
    free(t);
    return r;
}

// The game and the files it keeps next to its exe live in game\, out of the players' way.
#define GAME_DIR  L"game\\"
#define GAME_INI  GAME_DIR L"gbwii.ini"
#define OWN_INI   L"gblaunch.ini"

// Game ID of the extracted disc, from sys\boot.bin. Empty when it cannot be read.
static void extracted_id(char id[7])
{
    wchar_t p[MAX_PATH];
    path_join(p, L"extracted\\sys\\boot.bin");
    HANDLE h = CreateFileW(p, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    DWORD got = 0;
    id[0] = 0;
    if (h == INVALID_HANDLE_VALUE)
        return;
    if (!ReadFile(h, id, 6, &got, NULL) || got != 6)
        got = 0;
    id[got] = 0;
    CloseHandle(h);
}

// pct + 1 goes in wParam, so 0 keeps the bar as it is.
static void post_status(const wchar_t *s, int pct)
{
    wchar_t *copy = _wcsdup(s);
    if (copy && !PostMessageW(g_wnd, WM_APP_STATUS, (WPARAM)(pct + 1), (LPARAM)copy))
        free(copy);
}

static int rd_handle(void *ctx, uint64_t off, void *buf, size_t len)
{
    OVERLAPPED ov = {0};
    DWORD got = 0;
    ov.Offset = (DWORD)off;
    ov.OffsetHigh = (DWORD)(off >> 32);
    return !ReadFile((HANDLE)ctx, buf, (DWORD)len, &got, &ov) || got != len;
}

// Returns NULL when the image is the right game, else a message for the user.
static const wchar_t *check_image(const wchar_t *path, wchar_t *msg, size_t n)
{
    HANDLE h = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        _snwprintf(msg, n, L"Cannot open the file:\n%ls", path);
        return msg;
    }
    char id[7] = "";
    int rev = -1;
    const char *err = disc_probe(rd_handle, h, id, &rev);
    CloseHandle(h);
    if (err)
        _snwprintf(msg, n, L"%hs\n\n%ls", err, path);
    else if (strcmp(id, GAME_ID))
        _snwprintf(msg, n, L"This disc is %hs. This program needs Ghostbusters: The Video Game "
                   L"for Wii, USA (" GAME_ID L").", id);
    else if (rev != GAME_REV)
        _snwprintf(msg, n, L"This disc is " GAME_ID L" revision %d. This program needs revision %d "
                   L"(\"Rev 1\").", rev, GAME_REV);
    else
        return NULL;
    msg[n - 1] = 0;
    return msg;
}

static void find_disc_in_folder(void)
{
    static const wchar_t *pat[] = { L"disc\\*.wbfs", L"disc\\*.iso" };
    for (int i = 0; i < 2; i++) {
        wchar_t p[MAX_PATH];
        WIN32_FIND_DATAW fd;
        path_join(p, pat[i]);
        HANDLE f = FindFirstFileW(p, &fd);
        if (f == INVALID_HANDLE_VALUE)
            continue;
        FindClose(f);
        _snwprintf(g_image, MAX_PATH, L"%ls\\disc\\%ls", g_dir, fd.cFileName);
        g_image[MAX_PATH - 1] = 0;
        return;
    }
}

static void refresh(void)
{
    wchar_t dol[MAX_PATH];
    path_join(dol, L"extracted\\sys\\main.dol");
    g_have_extract = file_exists(dol);
    if (!g_have_extract && !g_image[0])
        find_disc_in_folder();
    // Play always does the next step: choose a disc, extract it, or start the game.
    EnableWindow(g_play, !g_busy);
    EnableWindow(g_select, !g_busy && !g_have_extract);
    ShowWindow(g_select, g_have_extract ? SW_HIDE : SW_SHOWNA);
    EnableWindow(g_host, !g_busy && g_have_extract);
    EnableWindow(g_join, !g_busy && g_have_extract);
    EnableWindow(g_local, !g_busy && g_have_extract);
    for (HWND c = GetWindow(g_wnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT)) {
        int id = GetDlgCtrlID(c);
        if ((id >= ID_FULL && id <= ID_NAME) || id == ID_ADDR || id == ID_PORT)
            EnableWindow(c, !g_busy);
    }
    const wchar_t *next = g_have_extract ? L"Play" : g_busy ? L"Extracting\x2026" : g_image[0] ? L"Extract disc" : L"Choose disc";
    SetWindowTextW(g_play, next);
    g_chip = g_busy ? (g_have_extract ? CHIP_RUN : CHIP_WORK) : g_have_extract ? CHIP_OK : g_image[0] ? CHIP_IMAGE : CHIP_NONE;
    InvalidateRect(g_wnd, NULL, FALSE);
    InvalidateRect(g_play, NULL, FALSE);
    if (g_busy)
        return;
    if (g_have_extract) {
        char id[7];
        wchar_t s[160];
        extracted_id(id);
        g_chip = strcmp(id, GAME_ID) ? CHIP_BAD : CHIP_OK;
        if (strcmp(id, GAME_ID))
            _snwprintf(s, 160, L"The \"extracted\" folder holds %hs, not " GAME_ID L". Delete it and "
                       L"extract again.", id[0] ? id : "an unknown disc");
        else
            _snwprintf(s, 160, L"Disc ready");
        s[159] = 0;
        set_status(s);
    }
    else if (g_image[0]) {
        wchar_t s[MAX_PATH + 96];
        const wchar_t *base = wcsrchr(g_image, L'\\');
        base = base ? base + 1 : g_image;
        // A long file name is cut, so the line stays one line.
        if (wcslen(base) > 36)
            _snwprintf(s, MAX_PATH + 96, L"Found %.33ls\x2026 Extract it once to play.", base);
        else
            _snwprintf(s, MAX_PATH + 96, L"Found %ls. Extract it once to play.", base);
        s[MAX_PATH + 95] = 0;
        set_status(s);
    } else
        set_status(L"No disc yet. Choose your disc image to start.");
}

// Runs cmd in g_dir with stdout and stderr on one pipe or file; returns the process handle.
static HANDLE spawn(wchar_t *cmd, HANDLE out)
{
    STARTUPINFOW si = {0};
    si.cb = sizeof si;
    PROCESS_INFORMATION pi;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = out;
    si.hStdError = out;
    if (!CreateProcessW(NULL, cmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, g_dir, &si, &pi))
        return NULL;
    CloseHandle(pi.hThread);
    return pi.hProcess;
}

// Exit code for "wit.exe could not be started", so the box does not blame the disc.
#define WIT_MISSING 0xFFFF0001u

// Last non-empty wit output line, shown when the extract fails.
static char g_wit_last[256];

// Percent of a wit progress line ("  42% copied in 0:38 ..."), or -1.
static int wit_percent(const char *line)
{
    const char *p = strchr(line, '%');
    int v = 0, mul = 1;
    if (!p)
        return -1;
    while (p > line && p[-1] >= '0' && p[-1] <= '9' && mul <= 100) {
        v += (*--p - '0') * mul;
        mul *= 10;
    }
    return mul == 1 ? -1 : v > 100 ? 100 : v;
}

static DWORD WINAPI extract_thread(void *arg)
{
    (void)arg;
    wchar_t cmd[3 * MAX_PATH + 128], part[MAX_PATH], done[MAX_PATH];
    path_join(part, L"extracted_part");
    path_join(done, L"extracted");
    // wit writes into extracted_part, which becomes extracted only after a clean exit.
    _snwprintf(cmd, sizeof cmd / sizeof *cmd,
               L"\"%ls\\tools\\wit\\wit.exe\" extract --psel data -o -P \"%ls\" \"%ls\"",
               g_dir, g_image, part);
    cmd[sizeof cmd / sizeof *cmd - 1] = 0;

    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE rd, wr;
    if (!CreatePipe(&rd, &wr, &sa, 0)) {
        PostMessageW(g_wnd, WM_APP_DONE, 0, 1);
        return 0;
    }
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    SetEnvironmentVariableW(L"CYGWIN", L"nodosfilewarning");
    wchar_t logp[MAX_PATH];
    path_join(logp, L"wit_extract.log");
    HANDLE log = CreateFileW(logp, GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_ALWAYS, 0, NULL);
    if (log != INVALID_HANDLE_VALUE) {
        char head[3 * MAX_PATH * 3 + 160];
        DWORD n;
        int k = snprintf(head, sizeof head, "%ls\r\n", cmd);
        if (k > 0) WriteFile(log, head, (DWORD)(k < (int)sizeof head ? k : (int)sizeof head - 1), &n, NULL);
    }
    g_wit_last[0] = 0;
    HANDLE proc = spawn(cmd, wr);
    CloseHandle(wr);
    if (!proc) {
        if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
        CloseHandle(rd);
        PostMessageW(g_wnd, WM_APP_DONE, 0, WIT_MISSING);
        return 0;
    }

    // wit ends its progress lines with CR, so show the last CR or LF piece.
    char buf[512], line[256];
    size_t ln = 0;
    DWORD got;
    while (ReadFile(rd, buf, sizeof buf, &got, NULL) && got) {
        DWORD put;
        if (log != INVALID_HANDLE_VALUE) WriteFile(log, buf, got, &put, NULL);
        for (DWORD i = 0; i < got; i++) {
            char c = buf[i];
            if (c == '\r' || c == '\n') {
                if (ln) {
                    wchar_t w[64];
                    line[ln] = 0;
                    memcpy(g_wit_last, line, ln + 1);
                    int pct = wit_percent(line);
                    if (pct >= 0) {
                        _snwprintf(w, 64, L"Extracting\x2026 %d%%", pct);
                        w[63] = 0;
                        post_status(w, pct);
                    }
                }
                ln = 0;
            } else if (ln < sizeof line - 1)
                line[ln++] = c;
        }
    }
    CloseHandle(rd);
    if (log != INVALID_HANDLE_VALUE) CloseHandle(log);
    DWORD code = 1;
    WaitForSingleObject(proc, INFINITE);
    GetExitCodeProcess(proc, &code);
    CloseHandle(proc);

    if (code == 0 && !MoveFileW(part, done)) {
        post_status(L"Cannot rename extracted_part to extracted.", -1);
        code = 2;
    }
    PostMessageW(g_wnd, WM_APP_DONE, 0, code);
    return 0;
}

static void start_extract(void)
{
    wchar_t msg[MAX_PATH + 256];
    if (check_image(g_image, msg, sizeof msg / sizeof *msg)) {
        MessageBoxW(g_wnd, msg, L"Wrong disc image", MB_ICONERROR);
        g_image[0] = 0;
        refresh();
        return;
    }
    wchar_t dest[MAX_PATH];
    path_join(dest, L"extracted");
    if (GetFileAttributesW(dest) != INVALID_FILE_ATTRIBUTES) {
        MessageBoxW(g_wnd, L"A folder \"extracted\" exists, but it has no sys\\main.dol. "
                    L"Remove or rename it, then try again.", L"GBWii", MB_ICONERROR);
        return;
    }
    ULARGE_INTEGER avail;
    if (GetDiskFreeSpaceExW(g_dir, &avail, NULL, NULL) && avail.QuadPart < NEED_FREE) {
        _snwprintf(msg, sizeof msg / sizeof *msg, L"The extract needs about 3.2 GB of free disk "
                   L"space. This drive has %.1f GB free.", avail.QuadPart / 1e9);
        MessageBoxW(g_wnd, msg, L"Not enough disk space", MB_ICONERROR);
        return;
    }
    g_busy = 1;
    g_pct = 0;
    refresh();
    set_status(L"Extracting\x2026");
    HANDLE t = CreateThread(NULL, 0, extract_thread, NULL, 0, NULL);
    if (t)
        CloseHandle(t);
    else {
        g_busy = 0;
        refresh();
    }
}

static DWORD WINAPI play_thread(void *arg)
{
    HANDLE proc = arg;
    DWORD code = 0;
    WaitForSingleObject(proc, INFINITE);
    GetExitCodeProcess(proc, &code);
    CloseHandle(proc);
    PostMessageW(g_wnd, WM_APP_DONE, 1, code);
    return 0;
}

static void save_own(void)
{
    wchar_t w[128];
    char *u;
    GetWindowTextW(g_name, w, 128);
    u = to_utf8(w);
    if (u && !lc_check_name(u))
        ini_put(OWN_INI, "launcher", "name", u);
    free(u);
    GetWindowTextW(g_port, w, 16);
    u = to_utf8(w);
    if (u && !lc_check_port(u, NULL))
        ini_put(OWN_INI, "launcher", "port", u);
    free(u);
    GetWindowTextW(g_addr, w, 128);
    u = to_utf8(w);
    if (u && u[0] && !lc_check_addr(u))
        ini_put(OWN_INI, "launcher", "addr", u);
    free(u);
    if (g_image[0] && (u = to_utf8(g_image))) {
        ini_put(OWN_INI, "launcher", "disc", u);
        free(u);
    }
}

// Starts gbwii.exe in one mode. The log goes to the file the .bat files use for that mode.
static void run(int mode)
{
    wchar_t exe[MAX_PATH], logp[MAX_PATH], w[128], args[1200], cmd[MAX_PATH + 1300], err[200];
    char *u;
    lc_run r = { mode, 27015, "", "", "" };
    char a8[1100];
    const char *e;

    path_join(exe, GAME_DIR L"gbwii.exe");
    if (!file_exists(exe)) {
        MessageBoxW(g_wnd, L"game\\gbwii.exe is missing. Unzip the whole GBWii folder again.", L"GBWii", MB_ICONERROR);
        return;
    }
    GetWindowTextW(g_port, w, 16);
    u = to_utf8(w);
    if (mode == LC_HOST || mode == LC_JOIN) {
        e = u ? lc_check_port(u, &r.port) : "Out of memory.";
        if (e) {
            from_utf8(e, err, 200);
            MessageBoxW(g_wnd, err, L"GBWii", MB_ICONERROR);
            free(u);
            return;
        }
    }
    free(u);
    GetWindowTextW(g_addr, w, 128);
    u = to_utf8(w);
    if (u)
        snprintf(r.addr, sizeof r.addr, "%.95s", u);
    free(u);
    GetWindowTextW(g_name, w, 128);
    u = to_utf8(w);
    if (u)
        snprintf(r.name, sizeof r.name, "%.39s", u);
    free(u);
    u = to_utf8(g_dir);
    if (u)
        snprintf(r.root, sizeof r.root, "%.1023s", u);
    free(u);
    e = lc_args(&r, a8, sizeof a8);
    if (e) {
        from_utf8(e, err, 200);
        MessageBoxW(g_wnd, err, L"GBWii", MB_ICONERROR);
        return;
    }
    from_utf8(a8, args, 1200);
    save_own();

    from_utf8(lc_log_name(mode), w, 128);
    path_join(logp, w);
    SECURITY_ATTRIBUTES sa = { sizeof sa, NULL, TRUE };
    HANDLE log = CreateFileW(logp, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                             FILE_ATTRIBUTE_NORMAL, NULL);
    if (log == INVALID_HANDLE_VALUE) {
        MessageBoxW(g_wnd, L"Cannot write the log file. Is the folder read-only?", L"GBWii", MB_ICONERROR);
        return;
    }
    _snwprintf(cmd, sizeof cmd / sizeof *cmd, L"\"%ls\" %ls", exe, args);
    cmd[sizeof cmd / sizeof *cmd - 1] = 0;
    HANDLE proc = spawn(cmd, log);
    CloseHandle(log);
    if (!proc) {
        MessageBoxW(g_wnd, L"Cannot start gbwii.exe.", L"GBWii", MB_ICONERROR);
        return;
    }
    g_busy = 1;
    refresh();
    set_status(L"Game running");
    HANDLE t = CreateThread(NULL, 0, play_thread, proc, 0, NULL);
    if (t)
        CloseHandle(t);
}

static void open_logs(void)
{
    ShellExecuteW(g_wnd, L"open", g_dir, NULL, NULL, SW_SHOWNORMAL);
}

// Settings controls write straight to gbwii.ini, the file the game reads.
static void setting_changed(int id)
{
    static const char *const aa[] = { "off", "fxaa", "smaa" }, *const msaa[] = { "1", "2", "4", "8" };
    static const char *const beam[] = { "auto", "classic", "locked" };
    char v[8];
    int i;
    switch (id) {
    case ID_FULL:
        ini_put(GAME_INI, "graphics", "fullscreen", g_fullscreen ? "1" : "0");
        break;
    case ID_SCALE:
        i = (int)SendMessageW(g_scale, CB_GETCURSEL, 0, 0);
        snprintf(v, sizeof v, "%d", i + 1);
        if (i >= 0)
            ini_put(GAME_INI, "graphics", "scale", v);
        break;
    case ID_AA:
        i = (int)SendMessageW(g_aa, CB_GETCURSEL, 0, 0);
        if (i >= 0 && i < 3)
            ini_put(GAME_INI, "graphics", "post_aa", aa[i]);
        break;
    case ID_MSAA:
        i = (int)SendMessageW(g_msaa, CB_GETCURSEL, 0, 0);
        if (i >= 0 && i < 4)
            ini_put(GAME_INI, "graphics", "msaa", msaa[i]);
        break;
    case ID_BEAM:
        i = (int)SendMessageW(g_beam, CB_GETCURSEL, 0, 0);
        if (i >= 0 && i < 3)
            ini_put(GAME_INI, "controls", "beam_aim", beam[i]);
        break;
    }
}

static void combo_fill(HWND c, const wchar_t *const *items, int n, int sel)
{
    for (int i = 0; i < n; i++)
        SendMessageW(c, CB_ADDSTRING, 0, (LPARAM)items[i]);
    SendMessageW(c, CB_SETCURSEL, sel < 0 || sel >= n ? 0 : sel, 0);
}

static int index_of(const char *v, const char *const *list, int n)
{
    for (int i = 0; i < n; i++)
        if (!strcasecmp(v, list[i]))
            return i;
    return 0;
}

static void select_image(void)
{
    wchar_t file[MAX_PATH] = L"";
    OPENFILENAMEW of = {0};
    of.lStructSize = sizeof of;
    of.hwndOwner = g_wnd;
    of.lpstrFilter = L"Wii disc image (*.wbfs, *.iso)\0*.wbfs;*.iso\0All files\0*.*\0";
    of.lpstrFile = file;
    of.nMaxFile = MAX_PATH;
    of.lpstrTitle = L"Select your Ghostbusters Wii disc image";
    of.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&of))
        return;
    wchar_t msg[MAX_PATH + 256];
    if (check_image(file, msg, sizeof msg / sizeof *msg)) {
        MessageBoxW(g_wnd, msg, L"Wrong disc image", MB_ICONERROR);
        return;
    }
    wcscpy(g_image, file);
    refresh();
}

static void open_saves(void)
{
    wchar_t p[MAX_PATH];
    path_join(p, GAME_DIR L"saves");
    CreateDirectoryW(p, NULL);
    ShellExecuteW(g_wnd, L"open", p, NULL, NULL, SW_SHOWNORMAL);
}

static void open_bindings(void)
{
    wchar_t p[MAX_PATH], arg[MAX_PATH + 2];
    path_join(p, GAME_DIR L"input_bindings.txt");
    _snwprintf(arg, MAX_PATH + 2, L"\"%ls\"", p);
    arg[MAX_PATH + 1] = 0;
    ShellExecuteW(g_wnd, L"open", L"notepad.exe", arg, NULL, SW_SHOWNORMAL);
}

static void on_done(int was_play, DWORD code)
{
    g_busy = 0;
    g_pct = -1;
    refresh();
    wchar_t s[MAX_PATH + 160];
    if (was_play) {
        if (code == 0)
            return;
        _snwprintf(s, MAX_PATH + 160, L"The game stopped with exit code 0x%08lX.\n"
                   L"The log is %ls\\gbwii.log", (unsigned long)code, g_dir);
        s[MAX_PATH + 159] = 0;
        set_status(L"The game stopped with an error.");
        MessageBoxW(g_wnd, s, L"GBWii", MB_ICONWARNING);
    } else if (code == 0) {
        set_status(L"Disc ready");
    } else if (code == WIT_MISSING) {
        _snwprintf(s, MAX_PATH + 160, L"Cannot start %ls\\tools\\wit\\wit.exe.\n"
                   L"The tools\\wit folder from the zip must be next to gblaunch.exe.", g_dir);
        s[MAX_PATH + 159] = 0;
        set_status(L"Cannot start wit.exe.");
        MessageBoxW(g_wnd, s, L"GBWii", MB_ICONERROR);
    } else {
        wchar_t e[MAX_PATH + 600];
        _snwprintf(e, MAX_PATH + 600, L"The extract failed (wit exit code %lu).\n\nLast wit line:\n%hs\n\n"
                   L"Full wit output: %ls\\wit_extract.log", (unsigned long)code,
                   g_wit_last[0] ? g_wit_last : "(none)", g_dir);
        e[MAX_PATH + 599] = 0;
        set_status(L"The extract failed. See wit_extract.log.");
        MessageBoxW(g_wnd, e, L"GBWii", MB_ICONERROR);
    }
}

// Layout in 96 dpi pixels. Every rectangle comes from these constants.
#define CLIENT_W 680
#define MARGIN   28
#define CONT_W   (CLIENT_W - 2 * MARGIN)
#define HEAD_H   84
#define COL_GAP  24
#define COL_W    ((CONT_W - COL_GAP) / 2)
#define COL1_X   MARGIN
#define COL2_X   (MARGIN + COL_W + COL_GAP)
#define LBL_W    104
#define FLD_W    (COL_W - LBL_W)
#define FLD_H    30
#define HERO_Y   (HEAD_H + 20)
#define HERO_H   60
#define SIDE_W   176
#define PLAY_W   (CONT_W - 12 - SIDE_W)
#define STAT_Y   (HERO_Y + HERO_H + 14)
#define STAT_H   36
#define SEC_Y    (STAT_Y + STAT_H + 16)
#define PITCH    38
#define ROW(i)   (SEC_Y + 34 + (i) * PITCH)
#define BTN_W    ((FLD_W - 8) / 2)
#define BTN_H    34
#define FOOT_Y   (ROW(5) + 18)
#define FOOT_H   30
#define CLIENT_H (FOOT_Y + FOOT_H + 14)
// Footer text buttons: the text is centred, so the row starts LINK_PAD left of the margin.
#define LINK_PAD 12
#define SAVES_W  60
#define KEYS_W   102
#define LOGS_W   54
#define DISC_W   100
#define QUIT_W   52
#define SAVES_X  (MARGIN - LINK_PAD)
#define KEYS_X   (SAVES_X + SAVES_W)
#define LOGS_X   (KEYS_X + KEYS_W)
#define QUIT_X   (CLIENT_W - MARGIN + LINK_PAD - QUIT_W)
#define DISC_X   (QUIT_X - DISC_W)

typedef struct {
    HWND *wnd;
    int id;
    const wchar_t *cls, *text;
    DWORD style;
    int x, y, w, h;
    const wchar_t *tip;
} ctl_def;

#define OD (BS_OWNERDRAW | WS_TABSTOP)
#define DL (CBS_DROPDOWNLIST | CBS_OWNERDRAWFIXED | CBS_HASSTRINGS | WS_VSCROLL | WS_TABSTOP)
#define FX(col) ((col) + LBL_W)
static HWND g_saves, g_bindings, g_logs, g_quit, g_tip;
static HICON g_logo;
static HBRUSH g_br_bg, g_br_input;
static int g_dpi_fixed;   // preview: a set DPI that ignores the monitor
static int g_line_h;      // body text line height in device pixels

// Creation order is the tab order.
static const ctl_def g_defs[] = {
    { &g_status, ID_STATUS, L"STATIC", L"", SS_LEFT | SS_NOPREFIX, COL1_X + 16, STAT_Y, CONT_W - 16, STAT_H, NULL },
    { &g_play, ID_PLAY, L"BUTTON", L"Play", OD, COL1_X, HERO_Y, PLAY_W, HERO_H, NULL },
    { &g_local, ID_LOCAL, L"BUTTON", L"Local co-op", OD, COL1_X + PLAY_W + 12, HERO_Y, SIDE_W, HERO_H,
      L"Two players on this PC." },
    { &g_name, ID_NAME, L"EDIT", L"", ES_AUTOHSCROLL | WS_TABSTOP, FX(COL1_X), ROW(0), FLD_W, FLD_H,
      L"Shown to the other players." },
    { &g_addr, ID_ADDR, L"COMBOBOX", L"", CBS_DROPDOWN | CBS_AUTOHSCROLL | WS_VSCROLL | WS_TABSTOP, FX(COL1_X), ROW(1),
      FLD_W, FLD_H, L"Host name or IP. Add :port if needed." },
    { &g_port, ID_PORT, L"EDIT", L"27015", ES_AUTOHSCROLL | ES_NUMBER | WS_TABSTOP, FX(COL1_X), ROW(2), BTN_W, FLD_H,
      L"UDP port. The host must open it." },
    { &g_host, ID_HOST, L"BUTTON", L"Host", OD, FX(COL1_X), ROW(3) + 2, BTN_W, BTN_H, L"Start a game others can join." },
    { &g_join, ID_JOIN, L"BUTTON", L"Join", OD, FX(COL1_X) + BTN_W + 8, ROW(3) + 2, BTN_W, BTN_H,
      L"Join the address above." },
    { &g_full, ID_FULL, L"BUTTON", L"", OD, FX(COL2_X), ROW(0), FLD_W, FLD_H, NULL },
    { &g_scale, ID_SCALE, L"COMBOBOX", L"", DL, FX(COL2_X), ROW(1), FLD_W, FLD_H, L"Render size, as a multiple of the Wii's." },
    { &g_aa, ID_AA, L"COMBOBOX", L"", DL, FX(COL2_X), ROW(2), FLD_W, FLD_H, NULL },
    { &g_msaa, ID_MSAA, L"COMBOBOX", L"", DL, FX(COL2_X), ROW(3), FLD_W, FLD_H, L"Higher values cost more GPU time." },
    { &g_beam, ID_BEAM, L"COMBOBOX", L"", DL, FX(COL2_X), ROW(4), FLD_W, FLD_H, L"How the beam follows the crosshair." },
    { &g_saves, ID_SAVES, L"BUTTON", L"Saves", OD, SAVES_X, FOOT_Y, SAVES_W, FOOT_H, NULL },
    { &g_bindings, ID_BINDINGS, L"BUTTON", L"Key bindings", OD, KEYS_X, FOOT_Y, KEYS_W, FOOT_H,
      L"Opens input_bindings.txt in Notepad." },
    { &g_logs, ID_LOGS, L"BUTTON", L"Logs", OD, LOGS_X, FOOT_Y, LOGS_W, FOOT_H, NULL },
    { &g_select, ID_SELECT, L"BUTTON", L"Choose disc", OD, DISC_X, FOOT_Y, DISC_W, FOOT_H,
      L"A .wbfs or .iso image of your own disc." },
    { &g_quit, ID_QUIT, L"BUTTON", L"Quit", OD, QUIT_X, FOOT_Y, QUIT_W, FOOT_H, NULL },
};
#define NDEFS (int)(sizeof g_defs / sizeof *g_defs)

static const struct { const wchar_t *text; int x, y; } g_labels[] = {
    { L"Name", COL1_X, ROW(0) }, { L"Address", COL1_X, ROW(1) }, { L"Port", COL1_X, ROW(2) },
    { L"Fullscreen", COL2_X, ROW(0) }, { L"Resolution", COL2_X, ROW(1) }, { L"Anti-aliasing", COL2_X, ROW(2) },
    { L"MSAA", COL2_X, ROW(3) }, { L"Beam aim", COL2_X, ROW(4) },
};

#define S(v) sk_px(v)

typedef void (*any_fn)(void);
static any_fn user32_fn(const char *name)
{
    return (any_fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), name);
}

static int dpi_of(HWND w)
{
    typedef UINT (WINAPI *fn)(HWND);
    fn f = (fn)user32_fn("GetDpiForWindow");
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
    fn f = (fn)user32_fn("AdjustWindowRectExForDpi");
    SetRect(r, 0, 0, MulDiv(CLIENT_W, dpi, 96), MulDiv(CLIENT_H, dpi, 96));
    if (!f || !f(r, style, FALSE, 0, (UINT)dpi))
        AdjustWindowRect(r, style, FALSE);
}

static RECT lrect(int x, int y, int w, int h)
{
    RECT r = { S(x), S(y), S(x + w), S(y + h) };
    return r;
}

static RECT def_rect(HWND h)
{
    for (int i = 0; i < NDEFS; i++)
        if (*g_defs[i].wnd == h)
            return lrect(g_defs[i].x, g_defs[i].y, g_defs[i].w, g_defs[i].h);
    return (RECT){0};
}

static void layout(void)
{
    HDC dc = GetDC(g_wnd);
    TEXTMETRICW tm;
    HGDIOBJ old = SelectObject(dc, sk_font(SKF_BODY));
    GetTextMetricsW(dc, &tm);
    SelectObject(dc, old);
    ReleaseDC(g_wnd, dc);
    g_line_h = tm.tmHeight;
    for (int i = 0; i < NDEFS; i++) {
        const ctl_def *d = &g_defs[i];
        RECT r = lrect(d->x, d->y, d->w, d->h);
        HWND h = *d->wnd;
        SendMessageW(h, WM_SETFONT, (WPARAM)sk_font(SKF_BODY), FALSE);
        if (!wcscmp(d->cls, L"EDIT")) {
            // Borderless edit, centred in the frame that paint() draws.
            int top = r.top + (r.bottom - r.top - tm.tmHeight) / 2;
            MoveWindow(h, r.left + S(10), top, r.right - r.left - S(20), tm.tmHeight, FALSE);
        } else if (!wcscmp(d->cls, L"COMBOBOX")) {
            MoveWindow(h, r.left, r.top, r.right - r.left, S(240), FALSE);
            SendMessageW(h, CB_SETITEMHEIGHT, (WPARAM)-1, r.bottom - r.top - 6);
            SendMessageW(h, CB_SETITEMHEIGHT, 0, S(26));
            COMBOBOXINFO ci = { .cbSize = sizeof ci };
            // Keep the address edit clear of the chevron that paint_combo draws.
            if (GetComboBoxInfo(h, &ci) && ci.hwndItem && ci.hwndItem != h)
                MoveWindow(ci.hwndItem, S(10), (r.bottom - r.top - tm.tmHeight) / 2, r.right - r.left - S(10 + 30),
                           tm.tmHeight, FALSE);
        } else
            MoveWindow(h, r.left, r.top, r.right - r.left, r.bottom - r.top, FALSE);
    }
    SendMessageW(g_tip, TTM_SETMAXTIPWIDTH, 0, S(280));
    if (g_logo)
        DestroyIcon(g_logo);
    g_logo = LoadImageW(GetModuleHandleW(NULL), MAKEINTRESOURCEW(1), IMAGE_ICON, S(44), S(44), 0);
    InvalidateRect(g_wnd, NULL, TRUE);
}

static COLORREF state_colour(void)
{
    static const COLORREF col[] = { SK_GOOD, SK_BUSY, SK_MUTED, SK_RED, SK_BUSY, SK_GOOD };
    return col[g_chip];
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
    sk_text(dc, SKF_SMALL, L"The Video Game  \x00B7  Wii", &r, SK_MUTED, DT_LEFT | DT_SINGLELINE | DT_VCENTER);

    // The state dot sits on the centre of the first status line.
    float dot = (float)S(8);
    sk_ellipse(dc, (float)S(COL1_X + 1), S(STAT_Y) + (g_line_h - dot) / 2, dot, dot, state_colour());

    static const struct { const wchar_t *text; int x; } heads[] = { { L"Online", COL1_X }, { L"Settings", COL2_X } };
    for (int i = 0; i < 2; i++) {
        r = lrect(heads[i].x, SEC_Y, COL_W, 24);
        sk_text(dc, SKF_HEAD, heads[i].text, &r, SK_TEXT, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    }
    for (size_t i = 0; i < sizeof g_labels / sizeof *g_labels; i++) {
        r = lrect(g_labels[i].x, g_labels[i].y, LBL_W - 8, FLD_H);
        sk_text(dc, SKF_BODY, g_labels[i].text, &r, SK_MUTED, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
    }
    HWND focus = GetFocus();
    for (int i = 0; i < 2; i++) {
        HWND e = i ? g_port : g_name;
        r = def_rect(e);
        sk_round(dc, &r, S(6), IsWindowEnabled(e) ? SK_INPUT : SK_BTN_LO, e == focus ? SK_ACCENT : SK_BTN_LINE, 1);
    }
    r = lrect(MARGIN, FOOT_Y - 10, CONT_W, 1);
    sk_fill(dc, &r, SK_LINE);
}

static void draw_toggle(HDC dc, RECT r, int hot, int off)
{
    int h = S(22), w = S(40), top = r.top + (r.bottom - r.top - h) / 2;
    RECT t = { r.left, top, r.left + w, top + h }, txt = { r.left + w + S(10), r.top, r.right, r.bottom };
    COLORREF track = g_fullscreen ? (hot ? SK_ACCENT_HI : SK_ACCENT) : (hot ? SK_BTN_HI : SK_BTN);
    if (off)
        track = SK_BTN_LO;
    sk_round(dc, &t, h / 2.f, track, g_fullscreen ? CLR_INVALID : SK_BTN_LINE, 1);
    float k = h - S(8);
    sk_ellipse(dc, g_fullscreen ? t.right - S(4) - k : t.left + S(4), top + S(4), k, k,
               g_fullscreen ? SK_ON_ACCENT : SK_MUTED);
    sk_text(dc, SKF_BODY, g_fullscreen ? L"On" : L"Off", &txt, off ? SK_DIM : SK_TEXT,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER);
}

static int is_footer(int id)
{
    return id == ID_SAVES || id == ID_BINDINGS || id == ID_LOGS || id == ID_SELECT || id == ID_QUIT;
}

static void draw_button(const DRAWITEMSTRUCT *d)
{
    RECT r = { 0, 0, d->rcItem.right - d->rcItem.left, d->rcItem.bottom - d->rcItem.top };
    int hot = GetWindowLongPtrW(d->hwndItem, GWLP_USERDATA) != 0, down = d->itemState & ODS_SELECTED;
    int off = d->itemState & ODS_DISABLED;
    int focus = (d->itemState & ODS_FOCUS) && !(d->itemState & ODS_NOFOCUSRECT);
    int id = (int)d->CtlID, primary = id == ID_PLAY, link = is_footer(id);
    int extracting = primary && g_busy && !g_have_extract && g_pct >= 0;
    float rad = S(primary ? 10 : link ? 6 : 7);
    HDC dc = CreateCompatibleDC(d->hDC);
    HBITMAP bm = CreateCompatibleBitmap(d->hDC, r.right, r.bottom);
    HGDIOBJ oldbm = SelectObject(dc, bm);
    sk_fill(dc, &r, SK_BG);

    if (id == ID_FULL)
        draw_toggle(dc, r, hot, off);
    else {
        COLORREF fg = SK_TEXT;
        wchar_t text[64];
        GetWindowTextW(d->hwndItem, text, 64);
        if (extracting) {
            // Play turns into the progress bar while wit runs.
            int save = SaveDC(dc);
            sk_round(dc, &r, rad, SK_BTN_LO, SK_BTN_LINE, 1);
            IntersectClipRect(dc, 0, 0, MulDiv(r.right, g_pct, 100), r.bottom);
            sk_round(dc, &r, rad, sk_blend(SK_BTN_LO, SK_ACCENT, 110), CLR_INVALID, 0);
            RestoreDC(dc, save);
        } else if (primary) {
            sk_round(dc, &r, rad, off ? SK_BTN_LO : down ? SK_ACCENT_LO : hot ? SK_ACCENT_HI : SK_ACCENT, CLR_INVALID, 1);
            fg = off ? SK_DIM : SK_ON_ACCENT;
            if (!off) {
                RECT shine = { r.left + S(1), r.top + S(1), r.right - S(1), r.top + (r.bottom - r.top) / 2 };
                sk_grad(dc, &shine, RGB(255, 255, 255), down ? 0 : 34, RGB(255, 255, 255), 0, 1);
            }
        } else if (link) {
            if ((hot || down) && !off)
                sk_round(dc, &r, rad, down ? SK_BTN_LO : SK_BTN, CLR_INVALID, 1);
            fg = off ? SK_DIM : id == ID_QUIT && hot ? SK_RED : hot ? SK_TEXT : SK_MUTED;
        } else {
            COLORREF bg = off ? SK_BTN_LO : down ? SK_BTN_LO : hot ? SK_BTN_HI : SK_BTN;
            sk_round(dc, &r, rad, bg, off ? SK_BTN_LO : SK_BTN_LINE, 1);
            fg = off ? SK_DIM : SK_TEXT;
        }
        int font = primary ? SKF_PLAY : id == ID_LOCAL ? SKF_HEAD : link ? SKF_BODY : SKF_SEMI;
        RECT t = r;
        if (primary && !wcscmp(text, L"Play")) {
            // A play triangle in front of the word, centred as one group.
            SIZE sz;
            HGDIOBJ of = SelectObject(dc, sk_font(font));
            GetTextExtentPoint32W(dc, text, (int)wcslen(text), &sz);
            SelectObject(dc, of);
            int tri = S(14), gap = S(12), x = (r.right - (tri + gap + sz.cx)) / 2;
            sk_triangle(dc, x, (r.bottom - S(16)) / 2.f, tri, S(16), fg);
            t.left = x + tri + gap;
            sk_text(dc, font, text, &t, fg, DT_LEFT | DT_SINGLELINE | DT_VCENTER);
        } else
            sk_text(dc, font, text, &t, fg, DT_CENTER | DT_SINGLELINE | DT_VCENTER);
    }
    if (focus) {
        RECT f = r;
        InflateRect(&f, -S(2), -S(2));
        sk_outline(dc, id == ID_FULL ? &r : &f, primary ? S(8) : S(5), primary && !extracting ? SK_ON_ACCENT : SK_ACCENT,
                   S(15) / 10.f);
    }
    BitBlt(d->hDC, d->rcItem.left, d->rcItem.top, r.right, r.bottom, dc, 0, 0, SRCCOPY);
    SelectObject(dc, oldbm);
    DeleteObject(bm);
    DeleteDC(dc);
}

static void draw_combo_item(const DRAWITEMSTRUCT *d)
{
    RECT r = d->rcItem;
    wchar_t text[64] = L"";
    int field = d->itemState & ODS_COMBOBOXEDIT, sel = d->itemState & ODS_SELECTED;
    if ((int)d->itemID >= 0 && SendMessageW(d->hwndItem, CB_GETLBTEXTLEN, d->itemID, 0) < 64)
        SendMessageW(d->hwndItem, CB_GETLBTEXT, d->itemID, (LPARAM)text);
    sk_fill(d->hDC, &r, !field && sel ? SK_BTN_HI : SK_INPUT);
    if (!field && sel) {
        RECT bar = { r.left, r.top + S(5), r.left + S(3), r.bottom - S(5) };
        sk_fill(d->hDC, &bar, SK_ACCENT);
    }
    r.left += S(field ? 7 : 12);
    sk_text(d->hDC, SKF_BODY, text, &r, d->itemState & ODS_DISABLED ? SK_DIM : SK_TEXT,
            DT_LEFT | DT_SINGLELINE | DT_VCENTER | DT_END_ELLIPSIS);
}

// Rounded frame and chevron over the combo box. The field itself is the owner-drawn item.
static void paint_combo(HWND h, HDC dc)
{
    RECT r;
    COMBOBOXINFO ci = { .cbSize = sizeof ci };
    GetClientRect(h, &r);
    int hot = GetWindowLongPtrW(h, GWLP_USERDATA) != 0, off = !IsWindowEnabled(h);
    int focus = GetFocus() == h || IsChild(h, GetFocus()) || SendMessageW(h, CB_GETDROPPEDSTATE, 0, 0);
    sk_fill(dc, &r, SK_BG);
    sk_round(dc, &r, S(6), off ? SK_BTN_LO : SK_INPUT,
             focus ? SK_ACCENT : hot ? sk_blend(SK_BTN_LINE, SK_MUTED, 110) : SK_BTN_LINE, 1);
    sk_chevron(dc, r.right - S(16), (r.top + r.bottom) / 2.f, S(9), off ? SK_DIM : SK_MUTED, S(15) / 10.f);
    if (GetComboBoxInfo(h, &ci) && GetWindowLongW(h, GWL_STYLE) & CBS_OWNERDRAWFIXED) {
        DRAWITEMSTRUCT d = { ODT_COMBOBOX, (UINT)GetDlgCtrlID(h), (UINT)SendMessageW(h, CB_GETCURSEL, 0, 0),
                             ODA_DRAWENTIRE, ODS_COMBOBOXEDIT | (off ? ODS_DISABLED : 0), h, dc, ci.rcItem, 0 };
        d.rcItem.right = r.right - S(30);
        draw_combo_item(&d);
    }
}

// Hover state for the owner-drawn buttons and combo boxes, kept in GWLP_USERDATA.
static LRESULT CALLBACK button_proc(HWND h, UINT m, WPARAM wp, LPARAM lp, UINT_PTR id, DWORD_PTR ref)
{
    (void)ref;
    if (id == 2 && (m == WM_PAINT || m == WM_PRINTCLIENT || m == WM_PRINT)) {
        PAINTSTRUCT ps;
        HDC dc = m == WM_PAINT ? BeginPaint(h, &ps) : (HDC)wp;
        RECT r;
        GetClientRect(h, &r);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bm = CreateCompatibleBitmap(dc, r.right, r.bottom);
        HGDIOBJ old = SelectObject(mem, bm);
        paint_combo(h, mem);
        COMBOBOXINFO ci = { .cbSize = sizeof ci };
        int saved = SaveDC(dc);
        // The edit of the address box paints itself.
        if (GetComboBoxInfo(h, &ci) && ci.hwndItem && ci.hwndItem != h) {
            RECT e;
            GetWindowRect(ci.hwndItem, &e);
            MapWindowPoints(NULL, h, (POINT *)&e, 2);
            ExcludeClipRect(dc, e.left, e.top, e.right, e.bottom);
        }
        BitBlt(dc, 0, 0, r.right, r.bottom, mem, 0, 0, SRCCOPY);
        RestoreDC(dc, saved);
        SelectObject(mem, old);
        DeleteObject(bm);
        DeleteDC(mem);
        if (m == WM_PAINT)
            EndPaint(h, &ps);
        return 0;
    }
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
        if (id == 1 && IsWindowEnabled(h)) {
            SetCursor(LoadCursor(NULL, IDC_HAND));
            return TRUE;
        }
        break;
    case WM_ERASEBKGND:
        return 1;
    }
    return DefSubclassProc(h, m, wp, lp);
}

static void add_tip(HWND c, const wchar_t *text)
{
    TTTOOLINFOW ti = {0};
    ti.cbSize = sizeof ti;
    ti.uFlags = TTF_IDISHWND | TTF_SUBCLASS;
    ti.hwnd = g_wnd;
    ti.uId = (UINT_PTR)c;
    ti.lpszText = (wchar_t *)text;
    SendMessageW(g_tip, TTM_ADDTOOLW, 0, (LPARAM)&ti);
}

static void create_controls(HWND w)
{
    g_tip = CreateWindowExW(0, TOOLTIPS_CLASSW, NULL, WS_POPUP | TTS_ALWAYSTIP | TTS_NOPREFIX, 0, 0, 0, 0, w, NULL,
                            NULL, NULL);
    SetWindowTheme(g_tip, L"DarkMode_Explorer", NULL);
    for (int i = 0; i < NDEFS; i++) {
        const ctl_def *d = &g_defs[i];
        HWND h = CreateWindowW(d->cls, d->text, WS_CHILD | WS_VISIBLE | d->style, 0, 0, 0, 0, w,
                               (HMENU)(INT_PTR)d->id, NULL, NULL);
        *d->wnd = h;
        if (d->style & BS_OWNERDRAW && !wcscmp(d->cls, L"BUTTON"))
            SetWindowSubclass(h, button_proc, 1, 0);
        if (!wcscmp(d->cls, L"COMBOBOX")) {
            COMBOBOXINFO ci = { .cbSize = sizeof ci };
            SetWindowSubclass(h, button_proc, 2, 0);
            SetWindowTheme(h, L"DarkMode_CFD", NULL);
            if (GetComboBoxInfo(h, &ci)) {
                SetWindowTheme(ci.hwndList, L"DarkMode_Explorer", NULL);
                if (ci.hwndItem && ci.hwndItem != h && d->tip)
                    add_tip(ci.hwndItem, d->tip);
            }
        }
        if (d->tip)
            add_tip(h, d->tip);
    }
    SendMessageW(g_name, EM_SETLIMITTEXT, 39, 0);
    SendMessageW(g_port, EM_SETLIMITTEXT, 5, 0);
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

static void load_controls(void)
{
    static const wchar_t *const scale[] = { L"1x", L"2x", L"3x", L"4x", L"5x", L"6x", L"7x", L"8x" };
    static const wchar_t *const aa[] = { L"Off", L"FXAA", L"SMAA" }, *const msaa[] = { L"Off", L"2x", L"4x", L"8x" };
    static const wchar_t *const beam[] = { L"Auto", L"Classic (Wii delay)", L"Locked to crosshair" };
    static const char *const aa_k[] = { "off", "fxaa", "smaa" }, *const msaa_k[] = { "1", "2", "4", "8" };
    static const char *const beam_k[] = { "auto", "classic", "locked" };
    char v[64] = "";
    char *t = read_text(GAME_INI);
    // the defaults of the game when the key is missing
    int fs = 0, sc = 1;
    const char *ma = "1", *pa = "off", *ba = "auto";
    if (t && lc_ini_get(t, "graphics", "fullscreen", v, sizeof v)) fs = atoi(v) != 0;
    if (t && lc_ini_get(t, "graphics", "scale", v, sizeof v)) sc = atoi(v);
    char vm[64] = "1", vp[64] = "off", vb[64] = "auto";
    if (t && lc_ini_get(t, "graphics", "msaa", vm, sizeof vm)) ma = vm;
    if (t && lc_ini_get(t, "graphics", "post_aa", vp, sizeof vp)) pa = vp;
    if (t && lc_ini_get(t, "controls", "beam_aim", vb, sizeof vb)) ba = vb;
    free(t);
    g_fullscreen = fs;
    combo_fill(g_scale, scale, 8, sc - 1);
    combo_fill(g_aa, aa, 3, index_of(pa, aa_k, 3));
    combo_fill(g_msaa, msaa, 4, index_of(ma, msaa_k, 4));
    combo_fill(g_beam, beam, 3, index_of(ba, beam_k, 3));

    wchar_t w[128];
    if (ini_text(OWN_INI, "launcher", "name", v, sizeof v)) { from_utf8(v, w, 128); SetWindowTextW(g_name, w); }
    if (ini_text(OWN_INI, "launcher", "port", v, sizeof v) && !lc_check_port(v, NULL)) { from_utf8(v, w, 128); SetWindowTextW(g_port, w); }
    // newest joined host first, from the list the game keeps
    char *h = read_text(GAME_DIR L"netplay_hosts.txt");
    for (int i = 0; h && lc_hosts_line(h, i, v, sizeof v); i++) {
        from_utf8(v, w, 128);
        SendMessageW(g_addr, CB_ADDSTRING, 0, (LPARAM)w);
    }
    free(h);
    v[0] = 0;
    if (ini_text(OWN_INI, "launcher", "addr", v, sizeof v) && !lc_check_addr(v)) {
        from_utf8(v, w, 128);
        SetWindowTextW(g_addr, w);
    } else if (SendMessageW(g_addr, CB_GETLBTEXT, 0, (LPARAM)w) > 0) {
        SetWindowTextW(g_addr, w);
    }
    if (!g_image[0] && ini_text(OWN_INI, "launcher", "disc", v, sizeof v)) {
        wchar_t d[MAX_PATH];
        from_utf8(v, d, MAX_PATH);
        if (file_exists(d))
            wcscpy(g_image, d);
    }
}

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE: {
        RECT r;
        g_wnd = w;
        g_br_bg = CreateSolidBrush(SK_BG);
        g_br_input = CreateSolidBrush(SK_INPUT);
        create_controls(w);
        int dpi = dpi_of(w);
        apply_dpi(dpi);
        window_rect(&r, GetWindowLongW(w, GWL_STYLE), dpi);
        SetWindowPos(w, NULL, 0, 0, r.right - r.left, r.bottom - r.top, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
        dark_frame(w);
        load_controls();
        refresh();
        return 0;
    }
    case WM_DPICHANGED:
        if (!g_dpi_fixed) {
            const RECT *s = (const RECT *)lp;
            apply_dpi(HIWORD(wp));
            SetWindowPos(w, NULL, s->left, s->top, s->right - s->left, s->bottom - s->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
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
        if (((const DRAWITEMSTRUCT *)lp)->CtlType == ODT_COMBOBOX)
            draw_combo_item((const DRAWITEMSTRUCT *)lp);
        else
            draw_button((const DRAWITEMSTRUCT *)lp);
        return TRUE;
    case WM_MEASUREITEM:
        ((MEASUREITEMSTRUCT *)lp)->itemHeight = S(26);
        return TRUE;
    case WM_CTLCOLORSTATIC:
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX: {
        HDC dc = (HDC)wp;
        int on_bg = (HWND)lp == g_status;
        SetTextColor(dc, IsWindowEnabled((HWND)lp) ? SK_TEXT : SK_DIM);
        SetBkColor(dc, on_bg ? SK_BG : SK_INPUT);
        return (LRESULT)(on_bg ? g_br_bg : g_br_input);
    }
    case DM_GETDEFID:
        return MAKELRESULT(ID_PLAY, DC_HASDEFID);
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case ID_PLAY:
            // Enter reaches here through DM_GETDEFID even while the button is disabled.
            if (!IsWindowEnabled(g_play)) break;
            if (g_have_extract) run(LC_PLAY); else if (g_image[0]) start_extract(); else select_image();
            break;
        case ID_LOCAL:    run(LC_LOCAL); break;
        case ID_HOST:     run(LC_HOST); break;
        case ID_JOIN:     run(LC_JOIN); break;
        case ID_LOGS:     open_logs(); break;
        case ID_FULL:
            g_fullscreen = !g_fullscreen;
            InvalidateRect(g_full, NULL, FALSE);
            setting_changed(ID_FULL);
            break;
        case ID_SCALE: case ID_AA: case ID_MSAA: case ID_BEAM: case ID_ADDR:
            if (HIWORD(wp) == CBN_SELCHANGE && LOWORD(wp) != ID_ADDR) setting_changed(LOWORD(wp));
            if (HIWORD(wp) == CBN_SETFOCUS || HIWORD(wp) == CBN_KILLFOCUS || HIWORD(wp) == CBN_DROPDOWN ||
                HIWORD(wp) == CBN_CLOSEUP)
                InvalidateRect((HWND)lp, NULL, FALSE);
            break;
        case ID_NAME: case ID_PORT:
            if (HIWORD(wp) == EN_SETFOCUS || HIWORD(wp) == EN_KILLFOCUS) InvalidateRect(w, NULL, FALSE);
            break;
        case ID_SELECT:   select_image(); break;
        case ID_SAVES:    open_saves(); break;
        case ID_BINDINGS: open_bindings(); break;
        case ID_QUIT:     DestroyWindow(w); break;
        }
        return 0;
    case WM_APP_STATUS:
        if (wp) {
            g_pct = (int)wp - 1;
            InvalidateRect(g_play, NULL, FALSE);
        }
        set_status((wchar_t *)lp);
        free((void *)lp);
        return 0;
    case WM_APP_DONE:
        on_done((int)wp, (DWORD)lp);
        return 0;
    case WM_CLOSE:
        // Closing during an extract would leave wit running with no window.
        if (g_busy && !g_have_extract &&
            MessageBoxW(w, L"The extract is still running. Quit anyway?", L"GBWii",
                        MB_YESNO | MB_ICONQUESTION) != IDYES)
            return 0;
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
        GetWindowRect(c, &r);
        MapWindowPoints(NULL, parent, (POINT *)&r, 2);
        SetViewportOrgEx(dc, ox + r.left, oy + r.top, &o);
        SendMessageW(c, WM_PRINT, (WPARAM)dc, PRF_NONCLIENT | PRF_CLIENT | PRF_ERASEBKGND);
        SetViewportOrgEx(dc, o.x, o.y, NULL);
        print_tree(c, dc, ox + r.left, oy + r.top);
    }
}

// --render-preview: paints the hidden window into a 24-bit BMP. Nothing starts and no file but the BMP is written.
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

    GetModuleFileNameW(NULL, g_dir, MAX_PATH);
    wchar_t *slash = wcsrchr(g_dir, L'\\');
    if (slash)
        *slash = 0;

    INITCOMMONCONTROLSEX icc = { sizeof icc, ICC_STANDARD_CLASSES | ICC_BAR_CLASSES };
    InitCommonControlsEx(&icc);
    sk_start();

    WNDCLASSEXW wc = {0};
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXICON),
                          GetSystemMetrics(SM_CYICON), 0);
    wc.hIconSm = LoadImageW(inst, MAKEINTRESOURCEW(1), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
                            GetSystemMetrics(SM_CYSMICON), 0);
    wc.lpszClassName = L"GBWiiLauncher";
    RegisterClassExW(&wc);

    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    HWND w = CreateWindowW(wc.lpszClassName, L"GBWii", style, CW_USEDEFAULT, CW_USEDEFAULT, 400, 400, NULL, NULL,
                           inst, NULL);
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
    SetFocus(IsWindowEnabled(g_play) ? g_play : g_select);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0) {
        if (!IsDialogMessageW(w, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
    return 0;
}
