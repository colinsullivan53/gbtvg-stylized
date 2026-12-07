// gbinstall.c: Win32 installer window: pick the disc and a folder, then run installer\install.py with a pinned Python
// SPDX-License-Identifier: GPL-3.0-or-later
#define WIN32_LEAN_AND_MEAN
#define COBJMACROS
#include <windows.h>
#include <commctrl.h>
#include <commdlg.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <urlmon.h>
#include <wchar.h>
#include "wiicrypt.h"

#define NEED_FREE 4000000000ull   // extracted disc 2.9 GB, build files, downloads
enum { WM_APP_LOG = WM_APP + 1, WM_APP_STEP, WM_APP_PROGRESS, WM_APP_DONE };
enum { ID_DISC = 100, ID_DISC_B, ID_DEST, ID_DEST_B, ID_KEY, ID_KEY_B, ID_SHORTCUT, ID_INSTALL, ID_CANCEL, ID_PLAY };

static HWND g_wnd, g_disc, g_dest, g_key, g_short, g_install, g_cancel, g_play, g_step, g_bar, g_log;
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

static void set_busy(int busy)
{
    EnableWindow(g_install, !busy);
    EnableWindow(g_cancel, busy);
    EnableWindow(g_disc, !busy);
    EnableWindow(g_dest, !busy);
    EnableWindow(g_key, !busy);
}

static void start(void)
{
    get_text(g_disc, g_args.disc);
    get_text(g_dest, g_args.dest);
    get_text(g_key, g_args.key);
    g_args.shortcut = SendMessageW(g_short, BM_GETCHECK, 0, 0) == BST_CHECKED;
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
    set_busy(1);
    ShowWindow(g_play, SW_HIDE);
    SendMessageW(g_bar, PBM_SETPOS, 0, 0);
    g_thread = CreateThread(NULL, 0, worker, NULL, 0, NULL);
}

static HWND ctl(const wchar_t *cls, const wchar_t *text, DWORD style, int id, int x, int y, int w, int h, HFONT f)
{
    HWND b = CreateWindowW(cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, g_wnd, (HMENU)(INT_PTR)id, NULL, NULL);
    SendMessageW(b, WM_SETFONT, (WPARAM)f, TRUE);
    return b;
}

static void append_log(const wchar_t *s)
{
    int n = GetWindowTextLengthW(g_log);
    SendMessageW(g_log, EM_SETSEL, n, n);
    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)s);
    SendMessageW(g_log, EM_REPLACESEL, FALSE, (LPARAM)L"\r\n");
}

static void create_controls(void)
{
    NONCLIENTMETRICSW m = { 0 };
    m.cbSize = sizeof m;
    SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof m, &m, 0);
    HFONT f = CreateFontIndirectW(&m.lfMessageFont);
    HFONT mono = CreateFontW(-12, 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET, 0, 0, 0, FIXED_PITCH, L"Consolas");
    int y = 12;
    ctl(L"STATIC", L"Disc image of Ghostbusters (Wii, USA, RGQE70): ISO or WBFS", SS_LEFT, -1, 12, y, 540, 18, f);
    g_disc = ctl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, ID_DISC, 12, y + 20, 440, 24, f);
    ctl(L"BUTTON", L"Browse...", BS_PUSHBUTTON | WS_TABSTOP, ID_DISC_B, 460, y + 19, 92, 26, f);
    y += 56;
    ctl(L"STATIC", L"Install folder", SS_LEFT, -1, 12, y, 540, 18, f);
    g_dest = ctl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, ID_DEST, 12, y + 20, 440, 24, f);
    ctl(L"BUTTON", L"Browse...", BS_PUSHBUTTON | WS_TABSTOP, ID_DEST_B, 460, y + 19, 92, 26, f);
    y += 56;
    ctl(L"STATIC", L"Wii key file (optional). Empty: the installer downloads wit to read the disc.", SS_LEFT, -1, 12, y,
        540, 18, f);
    g_key = ctl(L"EDIT", L"", WS_BORDER | ES_AUTOHSCROLL | WS_TABSTOP, ID_KEY, 12, y + 20, 440, 24, f);
    ctl(L"BUTTON", L"Browse...", BS_PUSHBUTTON | WS_TABSTOP, ID_KEY_B, 460, y + 19, 92, 26, f);
    y += 56;
    g_short = ctl(L"BUTTON", L"Make a desktop shortcut", BS_AUTOCHECKBOX | WS_TABSTOP, ID_SHORTCUT, 12, y, 300, 20, f);
    SendMessageW(g_short, BM_SETCHECK, BST_CHECKED, 0);
    y += 28;
    g_step = ctl(L"STATIC", L"Ready.", SS_LEFT, -1, 12, y, 540, 18, f);
    g_bar = ctl(PROGRESS_CLASSW, L"", 0, -1, 12, y + 20, 540, 16, f);
    SendMessageW(g_bar, PBM_SETRANGE, 0, MAKELPARAM(0, 1000));
    y += 44;
    g_log = ctl(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, -1, 12, y, 540, 210,
                mono);
    SendMessageW(g_log, EM_SETLIMITTEXT, 0, 0);
    y += 220;
    g_install = ctl(L"BUTTON", L"Install", BS_DEFPUSHBUTTON | WS_TABSTOP, ID_INSTALL, 12, y, 120, 30, f);
    g_cancel = ctl(L"BUTTON", L"Cancel", BS_PUSHBUTTON | WS_TABSTOP, ID_CANCEL, 140, y, 120, 30, f);
    g_play = ctl(L"BUTTON", L"Start GBWii", BS_PUSHBUTTON | WS_TABSTOP, ID_PLAY, 432, y, 120, 30, f);
    ShowWindow(g_play, SW_HIDE);
    EnableWindow(g_cancel, FALSE);

    wchar_t def[MAX_PATH];
    if (SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, def) == S_OK) {
        wcsncat(def, L"\\Programs\\GBWii", MAX_PATH - wcslen(def) - 1);
        SetWindowTextW(g_dest, def);
    }
}

static LRESULT CALLBACK wndproc(HWND w, UINT m, WPARAM wp, LPARAM lp)
{
    switch (m) {
    case WM_CREATE:
        g_wnd = w;
        create_controls();
        return 0;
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
        case ID_INSTALL:
            start();
            break;
        case ID_CANCEL:
            if (g_job) {
                InterlockedExchange(&g_cancelled, 1);
                TerminateJobObject(g_job, 1);
                append_log(L"Cancelled. Click Retry to continue where it stopped.");
            }
            break;
        case ID_PLAY: {
            wchar_t t[MAX_PATH], d[MAX_PATH];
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
            SetWindowTextW(g_step, s);
            SendMessageW(g_bar, PBM_SETPOS, 0, 0);
        }
        append_log(s);
        free(s);
        return 0;
    }
    case WM_APP_PROGRESS:
        SendMessageW(g_bar, PBM_SETPOS, (WPARAM)lp, 0);
        return 0;
    case WM_APP_DONE:
        WaitForSingleObject(g_thread, INFINITE);
        CloseHandle(g_thread);
        g_thread = NULL;
        set_busy(0);
        if (lp == 0) {
            SetWindowTextW(g_step, L"Installed.");
            SendMessageW(g_bar, PBM_SETPOS, 1000, 0);
            SetWindowTextW(g_install, L"Install again");
            ShowWindow(g_play, SW_SHOW);
        } else {
            SetWindowTextW(g_step, lp == -2 ? L"Cancelled." : L"The install stopped. See the log, then click Retry.");
            SetWindowTextW(g_install, L"Retry");
            if (lp != -2 && g_err[0])
                MessageBoxW(w, g_err, L"GBWii installer", MB_ICONERROR);
        }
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

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE prev, PWSTR cmdline, int show)
{
    (void)prev;
    (void)cmdline;
    GetModuleFileNameW(NULL, g_kit, MAX_PATH);
    wchar_t *slash = wcsrchr(g_kit, L'\\');
    if (slash)
        *slash = 0;
    INITCOMMONCONTROLSEX ic = { sizeof ic, ICC_PROGRESS_CLASS };
    InitCommonControlsEx(&ic);
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    WNDCLASSW wc = { 0 };
    wc.lpfnWndProc = wndproc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(NULL, IDC_ARROW);
    wc.hIcon = LoadIcon(NULL, IDI_APPLICATION);
    wc.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
    wc.lpszClassName = L"GBWiiInstaller";
    RegisterClassW(&wc);
    RECT r = { 0, 0, 564, 528 };
    DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX;
    AdjustWindowRect(&r, style, FALSE);
    HWND w = CreateWindowW(wc.lpszClassName, L"GBWii installer", style, CW_USEDEFAULT, CW_USEDEFAULT, r.right - r.left,
                           r.bottom - r.top, NULL, NULL, inst, NULL);
    ShowWindow(w, show);
    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0) > 0)
        if (!IsDialogMessageW(w, &msg)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    CoUninitialize();
    return 0;
}
