// ui_imgui.cpp: the PC Settings screen, the pause menu button and the perf overlay, drawn with Dear ImGui
// SPDX-License-Identifier: GPL-3.0-or-later
#include <ctype.h>
#include <float.h>
#include <math.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <chrono>
#include <map>
#include <string>
#include <vector>
#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "backends/imgui_impl_opengl3.h"
#include "backends/imgui_impl_opengl3_loader.h"
#include "ui.h"
#include "ui_disc.h"
#include "settings.h"
#include "input.h"
#include "input_wiimote.h"
#include "game_camera.h"
#include "mp_session.h"
#include "game_extras.h"
#include "game_patch.h"
#include "game_tweaks.h"
#include "savestate.h"

extern "C" {
extern uint64_t gfx_gl_ns, gfx_gl_wait_ns, rt_calls;
extern int gfx_scale;
extern uint32_t vi_retrace_count;
}

volatile int ui_close_request, ui_text_active, ui_nav_busy;

// ---- events from other threads ----

enum { EV_POS, EV_BUTTON, EV_WHEEL, EV_PAD, EV_KEY, EV_CHAR };
struct ui_ev { int type, a; float x, y; };
static pthread_mutex_t ev_mx = PTHREAD_MUTEX_INITIALIZER;
static ui_ev evq[256];
static int nev;

static void push(ui_ev e)
{
    pthread_mutex_lock(&ev_mx);
    // a full queue keeps the newest position and drops the rest
    if (nev < 256) evq[nev++] = e;
    pthread_mutex_unlock(&ev_mx);
}

extern "C" void ui_event_mouse_pos(float x, float y) { push({EV_POS, 0, x, y}); }
extern "C" void ui_event_mouse_button(int b, int down) { push({EV_BUTTON, b, (float)down, 0}); }
extern "C" void ui_event_wheel(float dy) { push({EV_WHEEL, 0, 0, dy}); }
extern "C" void ui_event_pad(int key, int down) { push({EV_PAD, key, (float)down, 0}); }
extern "C" void ui_event_key(int key, int down) { push({EV_KEY, key, (float)down, 0}); }
extern "C" void ui_event_char(unsigned c) { push({EV_CHAR, (int)c, 0, 0}); }

static ImGuiKey pad_key(int k)
{
    static const ImGuiKey btn[IK_PAD_BUTTONS] = {
        ImGuiKey_GamepadFaceDown, ImGuiKey_GamepadFaceRight, ImGuiKey_GamepadFaceLeft, ImGuiKey_GamepadFaceUp,
        ImGuiKey_GamepadBack, ImGuiKey_None, ImGuiKey_GamepadStart, ImGuiKey_GamepadL3, ImGuiKey_GamepadR3,
        ImGuiKey_GamepadL1, ImGuiKey_GamepadR1, ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadDpadDown,
        ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadDpadRight,
    };
    static const ImGuiKey ana[] = {
        ImGuiKey_GamepadL2, ImGuiKey_GamepadR2,
        ImGuiKey_GamepadLStickUp, ImGuiKey_GamepadLStickDown, ImGuiKey_GamepadLStickLeft, ImGuiKey_GamepadLStickRight,
        ImGuiKey_GamepadRStickUp, ImGuiKey_GamepadRStickDown, ImGuiKey_GamepadRStickLeft, ImGuiKey_GamepadRStickRight,
    };
    if (k >= IK_PAD_FIRST && k < IK_PAD_FIRST + IK_PAD_BUTTONS) return btn[k - IK_PAD_FIRST];
    if (k >= IK_PAD_LT && k < IK_COUNT) return ana[k - IK_PAD_LT];
    return ImGuiKey_None;
}

static ImGuiKey text_key(int k)
{
    static const ImGuiKey m[UI_KEY_COUNT] = {ImGuiKey_Backspace, ImGuiKey_Delete, ImGuiKey_Enter, ImGuiKey_Escape,
                                             ImGuiKey_LeftArrow, ImGuiKey_RightArrow, ImGuiKey_Home, ImGuiKey_End,
                                             ImGuiKey_UpArrow, ImGuiKey_DownArrow, ImGuiKey_Tab, ImGuiKey_Space,
                                             ImGuiKey_PageUp, ImGuiKey_PageDown};
    return k >= 0 && k < UI_KEY_COUNT ? m[k] : ImGuiKey_None;
}

// ---- disc assets ----

static int inited;
static GLuint tex_btn, tex_btn_hi;
static char renderer[128] = "unknown";
static ImGuiStyle base_style;
static float style_k = -1;

extern "C" void ui_set_renderer(const char *name) { snprintf(renderer, sizeof renderer, "%s", name); }

static const char *const pods[2] = {"WIIPKGART.POD", "WIIART.POD"};

static uint8_t *pod_file(const char *name, size_t *n)
{
    for (const char *p : pods) {
        uint8_t *d = disc_pod_read(p, name, n);
        if (d) return d;
    }
    return 0;
}

static GLuint load_tex(const char *name)
{
    size_t n;
    int w, h;
    uint8_t *t = pod_file(name, &n), *px = t ? disc_tex_rgba(t, n, &w, &h) : 0;
    free(t);
    if (!px) { printf("ui: %s not found on the disc\n", name); return 0; }
    GLuint id;
    glGenTextures(1, &id);
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, px);
    free(px);
    return id;
}

// ---- fonts: Segoe UI (Windows) or DejaVu Sans (Linux) for text, the game's menu font for titles ----

#ifndef UI_FONT_REG
#ifdef _WIN32
#define UI_FONT_REG "Fonts\\segoeui.ttf"
#define UI_FONT_BOLD "Fonts\\segoeuib.ttf"
#else
#define UI_FONT_REG "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf"
#define UI_FONT_BOLD "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf"
#endif
#endif

ImFont *ui_font_body, *ui_font_head, *ui_font_bold, *ui_font_big, *ui_font_title;
float ui_title_px;   // the title font's own size; draw it at another size with ui_title()
static float font_k = -1;

struct ttf { void *data; int size; bool tried; };
static ttf ttf_reg, ttf_bold;

static void ttf_load(ttf &t, const char *rel)
{
    if (t.tried) return;
    t.tried = true;
    char p[600];
#ifdef _WIN32
    const char *wd = getenv("WINDIR");
    snprintf(p, sizeof p, "%s\\%s", wd && *wd ? wd : "C:\\Windows", rel);
#else
    snprintf(p, sizeof p, "%s", rel);
#endif
    FILE *f = fopen(p, "rb");
    if (!f) { printf("ui: font %s not found\n", p); return; }
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    t.data = n > 0 ? malloc(n) : 0;
    if (t.data && fread(t.data, 1, n, f) == (size_t)n) t.size = (int)n;
    else { free(t.data); t.data = 0; }
    fclose(f);
    if (t.data) printf("ui: font %s\n", p);
}

static ImFont *add_font(ImGuiIO &io, ttf &t, float px)
{
    static const ImWchar ranges[] = {0x0020, 0x024F, 0x2010, 0x2027, 0x2122, 0x2122, 0};
    ImFontConfig cfg;
    cfg.SizePixels = px;
    if (!t.data) return io.Fonts->AddFontDefault(&cfg);
    cfg.FontDataOwnedByAtlas = false;
    cfg.OversampleH = 2;
    return io.Fonts->AddFontFromMemoryTTF(t.data, t.size, px, &cfg, ranges);
}

// The game's menu font (Elan bold, 38 px), read once from the disc.
static struct { disc_glyph g[400]; uint8_t *px; int n, w, h, tried; } gf;

static void game_font_read(void)
{
    if (gf.tried) return;
    gf.tried = 1;
    size_t nf = 0, nt = 0;
    uint8_t *fnt = pod_file("data\\ui\\EN\\font_elanbold.fnt", &nf), *tex = pod_file("art\\ui\\EN\\font_elanbold.tex", &nt);
    int line_h = 0;
    gf.px = tex ? disc_tex_rgba(tex, nt, &gf.w, &gf.h) : 0;
    if (fnt && gf.px) gf.n = disc_fnt_parse(fnt, nf, gf.g, 400, &line_h);
    printf("ui: %s\n", gf.n ? "game font font_elanbold loaded from the disc" : "game font not found, bold text font for titles");
    free(fnt);
    free(tex);
}

// Rebuilds the atlas at the pixel sizes of scale k. The game glyphs go over the bold font as custom rects.
static void load_fonts(float k)
{
    ImGuiIO &io = ImGui::GetIO();
    ttf_load(ttf_reg, UI_FONT_REG);
    ttf_load(ttf_bold, UI_FONT_BOLD);
    game_font_read();
    io.Fonts->Clear();
    ui_font_body = add_font(io, ttf_reg, roundf(19 * k));
    ui_font_head = add_font(io, ttf_bold, roundf(15 * k));
    ui_font_bold = add_font(io, ttf_bold, roundf(19 * k));
    ui_font_big = add_font(io, ttf_bold, roundf(27 * k));
    ui_title_px = gf.n ? 38 : roundf(30 * k);
    ui_font_title = add_font(io, ttf_bold, ui_title_px);
    int ids[400];
    for (int i = 0; i < gf.n; i++) {
        const disc_glyph &g = gf.g[i];
        if (g.cp > 0xFFFF || g.x < 0 || g.y < 0 || g.x + g.w > gf.w || g.y + g.h > gf.h) { ids[i] = -1; continue; }
        ids[i] = io.Fonts->AddCustomRectFontGlyph(ui_font_title, (ImWchar)g.cp, g.w, g.h, (float)g.w + 1, ImVec2(0, (float)g.top));
    }
    io.Fonts->Build();
    unsigned char *atlas;
    int aw, ah;
    io.Fonts->GetTexDataAsRGBA32(&atlas, &aw, &ah);
    for (int i = 0; i < gf.n; i++) {
        if (ids[i] < 0) continue;
        const disc_glyph &g = gf.g[i];
        const ImFontAtlasCustomRect *r = io.Fonts->GetCustomRectByIndex(ids[i]);
        for (int y = 0; y < g.h; y++)
            for (int x = 0; x < g.w; x++) {
                uint8_t *d = atlas + 4 * ((size_t)(r->Y + y) * aw + r->X + x);
                d[0] = d[1] = d[2] = 255;
                d[3] = gf.px[4 * ((size_t)(g.y + y) * gf.w + g.x + x) + 3];
            }
    }
    io.FontDefault = ui_font_body;
    if (font_k >= 0) { ImGui_ImplOpenGL3_DestroyFontsTexture(); ImGui_ImplOpenGL3_CreateFontsTexture(); }
    font_k = k;
}

// Palette: charcoal base and slime green as the accent, the same as gblaunch. Orange marks a middle state.
const ImVec4 ui_col_accent(0.486f, 0.820f, 0.180f, 1), ui_col_accent_hi(0.588f, 0.910f, 0.290f, 1),
    ui_col_on_accent(0.047f, 0.102f, 0.016f, 1), ui_col_good(0.55f, 0.85f, 0.30f, 1), ui_col_busy(0.95f, 0.48f, 0.17f, 1),
    ui_col_warn(0.95f, 0.36f, 0.28f, 1), ui_col_muted(0.60f, 0.62f, 0.66f, 1);

static void set_style(void)
{
    ImGuiStyle &s = ImGui::GetStyle();
    ImGui::StyleColorsDark(&s);
    ImVec4 *c = s.Colors;
    const ImVec4 acc = ui_col_accent, acc_hi = ui_col_accent_hi, acc_lo(0.369f, 0.659f, 0.110f, 1);
    c[ImGuiCol_WindowBg] = ImVec4(0.075f, 0.078f, 0.088f, 0.99f);
    c[ImGuiCol_ChildBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_PopupBg] = ImVec4(0.10f, 0.105f, 0.12f, 0.99f);
    c[ImGuiCol_ModalWindowDimBg] = ImVec4(0, 0, 0, 0.55f);
    c[ImGuiCol_TitleBg] = c[ImGuiCol_TitleBgActive] = c[ImGuiCol_TitleBgCollapsed] = ImVec4(0.075f, 0.078f, 0.088f, 1);
    c[ImGuiCol_Text] = ImVec4(0.92f, 0.91f, 0.89f, 1);
    c[ImGuiCol_TextDisabled] = ImVec4(0.52f, 0.54f, 0.58f, 1);
    c[ImGuiCol_Border] = ImVec4(1, 1, 1, 0.07f);
    c[ImGuiCol_BorderShadow] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_FrameBg] = ImVec4(0.15f, 0.155f, 0.17f, 1);
    c[ImGuiCol_FrameBgHovered] = ImVec4(0.19f, 0.195f, 0.215f, 1);
    c[ImGuiCol_FrameBgActive] = ImVec4(0.22f, 0.225f, 0.25f, 1);
    c[ImGuiCol_Button] = ImVec4(0.17f, 0.175f, 0.195f, 1);
    c[ImGuiCol_ButtonHovered] = ImVec4(0.23f, 0.235f, 0.26f, 1);
    c[ImGuiCol_ButtonActive] = acc_lo;
    c[ImGuiCol_Tab] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TabHovered] = ImVec4(0.17f, 0.175f, 0.195f, 1);
    c[ImGuiCol_TabSelected] = ImVec4(0.15f, 0.155f, 0.17f, 1);
    c[ImGuiCol_TabSelectedOverline] = acc;
    c[ImGuiCol_TabDimmed] = c[ImGuiCol_Tab];
    c[ImGuiCol_TabDimmedSelected] = c[ImGuiCol_TabSelected];
    c[ImGuiCol_TabDimmedSelectedOverline] = acc;
    c[ImGuiCol_SliderGrab] = acc;
    c[ImGuiCol_SliderGrabActive] = acc_hi;
    c[ImGuiCol_CheckMark] = acc;
    c[ImGuiCol_Header] = ImVec4(0.17f, 0.175f, 0.195f, 1);
    c[ImGuiCol_HeaderHovered] = ImVec4(0.21f, 0.215f, 0.24f, 1);
    c[ImGuiCol_HeaderActive] = ImVec4(0.24f, 0.245f, 0.27f, 1);
    c[ImGuiCol_TableHeaderBg] = ImVec4(0.12f, 0.125f, 0.14f, 1);
    c[ImGuiCol_TableRowBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_TableRowBgAlt] = ImVec4(1, 1, 1, 0.025f);
    c[ImGuiCol_TableBorderLight] = c[ImGuiCol_TableBorderStrong] = ImVec4(1, 1, 1, 0.06f);
    c[ImGuiCol_Separator] = ImVec4(1, 1, 1, 0.08f);
    c[ImGuiCol_SeparatorHovered] = c[ImGuiCol_SeparatorActive] = acc;
    c[ImGuiCol_ScrollbarBg] = ImVec4(0, 0, 0, 0);
    c[ImGuiCol_ScrollbarGrab] = ImVec4(1, 1, 1, 0.12f);
    c[ImGuiCol_ScrollbarGrabHovered] = ImVec4(1, 1, 1, 0.20f);
    c[ImGuiCol_ScrollbarGrabActive] = acc;
    c[ImGuiCol_TextSelectedBg] = ImVec4(acc.x, acc.y, acc.z, 0.35f);
    c[ImGuiCol_NavCursor] = acc;
    c[ImGuiCol_ResizeGrip] = c[ImGuiCol_ResizeGripHovered] = c[ImGuiCol_ResizeGripActive] = ImVec4(0, 0, 0, 0);
    s.WindowRounding = 12;
    s.ChildRounding = 10;
    s.FrameRounding = 7;
    s.PopupRounding = 10;
    s.GrabRounding = 7;
    s.TabRounding = 7;
    s.ScrollbarRounding = 7;
    s.WindowBorderSize = 1;
    s.FrameBorderSize = 0;
    s.PopupBorderSize = 1;
    s.TabBarBorderSize = 1;
    s.TabBarOverlineSize = 3;
    s.WindowPadding = ImVec2(28, 22);
    s.FramePadding = ImVec2(12, 7);
    s.ItemSpacing = ImVec2(12, 9);
    s.ItemInnerSpacing = ImVec2(9, 6);
    s.CellPadding = ImVec2(10, 5);
    s.ScrollbarSize = 12;
    s.GrabMinSize = 14;
    s.WindowTitleAlign = ImVec2(0.5f, 0.5f);
    base_style = s;
}

// A title in the game's menu font, size px, then the cursor moves below it.
void ui_title(const char *t, float px, unsigned col)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    ImVec2 ts = ui_font_title->CalcTextSizeA(px, FLT_MAX, 0, t);
    dl->AddText(ui_font_title, px, p, col, t);
    ImGui::Dummy(ts);
}

static void init(void)
{
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = 0;
    io.LogFilename = 0;
    io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad | ImGuiConfigFlags_NavEnableKeyboard;
    io.BackendFlags |= ImGuiBackendFlags_HasGamepad;
    ImGui_ImplOpenGL3_Init("#version 330 core");
    tex_btn = load_tex("art\\ui\\pauseScreen_button_normal.tex");
    tex_btn_hi = load_tex("art\\ui\\pauseScreen_button_highlight.tex");
    set_style();
    inited = 1;
}

// ---- overlays ----

static double now_s(void)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

static double last_t, ft_sum, ft_max, ft_avg, ft_peak;
static int ft_n;
static double perf_t0, perf_gl, perf_wait, perf_calls, perf_fps;
static uint64_t p_gl, p_wait, p_calls;
static int p_frames;

static void frame_stats(double t)
{
    if (last_t > 0) {
        double d = (t - last_t) * 1000;
        ft_sum += d;
        if (d > ft_max) ft_max = d;
        ft_n++;
    }
    last_t = t;
    p_frames++;
    if (t - perf_t0 >= 1.0) {
        double dt = t - perf_t0;
        ft_avg = ft_n ? ft_sum / ft_n : 0;
        ft_peak = ft_max;
        perf_fps = p_frames / dt;
        perf_gl = (double)(gfx_gl_ns - p_gl) / 1e6 / (p_frames ? p_frames : 1);
        perf_wait = (double)(gfx_gl_wait_ns - p_wait) / 1e6 / dt;
        perf_calls = (double)(rt_calls - p_calls) / dt;
        p_gl = gfx_gl_ns; p_wait = gfx_gl_wait_ns; p_calls = rt_calls;
        perf_t0 = t;
        p_frames = 0;
        ft_sum = ft_max = 0;
        ft_n = 0;
    }
}

static void text_center(ImDrawList *dl, ImVec2 a, ImVec2 b, const char *s, float size)
{
    ImFont *f = ui_font_title;
    ImVec2 ts = f->CalcTextSizeA(size, 1e9f, 0, s);
    ImVec2 p((a.x + b.x - ts.x) * 0.5f, (a.y + b.y - ts.y) * 0.5f);
    dl->AddText(f, size, ImVec2(p.x + 2, p.y + 2), IM_COL32(0, 0, 0, 200), s);
    dl->AddText(f, size, p, IM_COL32(255, 240, 210, 255), s);
}

static void pause_button(float W, float H)
{
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImVec2 a(UI_BTN_X0 * W, UI_BTN_Y0 * H), b(UI_BTN_X1 * W, UI_BTN_Y1 * H);
    GLuint t = ui_button_hover && tex_btn_hi ? tex_btn_hi : tex_btn;
    if (t) dl->AddImage((ImTextureID)(intptr_t)t, a, b);
    else dl->AddRectFilled(a, b, ui_button_hover ? IM_COL32(74, 138, 24, 255) : IM_COL32(46, 92, 14, 255), 6);
    text_center(dl, a, b, "PC Settings", (b.y - a.y) * 0.62f);
}

static bool perf_wanted(void)
{
    return settings.ov_fps || settings.ov_frame || settings.ov_render || settings.ov_guest || settings.ov_res || settings.ov_gpu;
}

static void perf_window(float k)
{
    ImGui::SetNextWindowPos(ImVec2(10 * k, 10 * k));
    ImGui::SetNextWindowBgAlpha(0.6f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(12 * k, 9 * k));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(8 * k, 3 * k));
    ImGui::Begin("##perf", 0, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoInputs |
                                  ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoSavedSettings);
    if (settings.ov_fps) ImGui::Text("%.0f fps", perf_fps);
    if (settings.ov_frame) ImGui::Text("frame %.1f ms (max %.1f)", ft_avg, ft_peak);
    if (settings.ov_render) ImGui::Text("render thread %.1f ms/frame", perf_gl);
    if (settings.ov_guest) ImGui::Text("guest wait %.0f ms/s   %.1f M calls/s", perf_wait, perf_calls / 1e6);
    if (settings.ov_res) ImGui::Text("internal %dx%d   retrace %u", 640 * gfx_scale, 528 * gfx_scale, vi_retrace_count);
    if (settings.ov_gpu) ImGui::Text("%s", renderer);
    ImGui::End();
    ImGui::PopStyleVar(2);
}

static void frame_time_text(float W, float H, float k)
{
    char s[32];
    snprintf(s, sizeof s, "%.1f ms", ft_avg);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    float size = 22 * k;
    ImVec2 ts = ImGui::GetFont()->CalcTextSizeA(size, 1e9f, 0, s);
    ImVec2 p(W - ts.x - 12 * k, H - ts.y - 8 * k);
    dl->AddText(ImGui::GetFont(), size, ImVec2(p.x + 1, p.y + 1), IM_COL32(0, 0, 0, 220), s);
    dl->AddText(ImGui::GetFont(), size, p, IM_COL32(200, 255, 140, 255), s);
}

// ---- settings screen: shared parts ----

static int shown_tab = -1;
static const char *foot_desc;           // footer text: the hint of the hovered or focused item
static bool row_hot;                    // the mouse or the nav cursor is on the current row
static std::vector<tweak_info> tw;      // registry copy, refreshed each frame while the screen is open

static const ImVec4 &col_muted = ui_col_muted, &col_accent = ui_col_accent, &col_good = ui_col_good, &col_warn = ui_col_warn;

static bool ci_find(const char *hay, const char *needle)
{
    if (!*needle) return true;
    for (; *hay; hay++) {
        const char *h = hay, *n = needle;
        while (*h && *n && tolower((unsigned char)*h) == tolower((unsigned char)*n)) h++, n++;
        if (!*n) return true;
    }
    return false;
}

// The hint goes to the footer line only: no tooltips, so nothing covers the next rows.
static void tip(const char *help)
{
    if (!ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !ImGui::IsItemFocused()) return;
    row_hot = true;
    if (help) foot_desc = help;
}

// A small pill after the label: tinted fill, text in the tint.
static void badge(const char *t, const ImVec4 &c)
{
    ImGui::SameLine(0, ImGui::GetStyle().ItemInnerSpacing.x * 1.5f);
    ImFont *f = ui_font_head;
    float fs = ImGui::GetFontSize() * 0.72f, h = ImGui::GetTextLineHeight();
    ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, t), pad(fs * 0.55f, fs * 0.18f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    p.y += (h - ts.y - 2 * pad.y) * 0.5f + ImGui::GetStyle().FramePadding.y;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(p, p + ts + pad * 2, ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, 0.16f)), ts.y);
    dl->AddText(f, fs, p + pad, ImGui::GetColorU32(c), t);
    ImGui::Dummy(ImVec2(ts.x + 2 * pad.x, h));
}

static void heading(const char *title)
{
    char up[64];
    size_t i = 0;
    for (; title[i] && i < sizeof up - 1; i++) up[i] = (char)toupper((unsigned char)title[i]);
    up[i] = 0;
    ImGui::Dummy(ImVec2(0, ImGui::GetStyle().ItemSpacing.y));
    ImGui::PushFont(ui_font_head);
    ImGui::PushStyleColor(ImGuiCol_Text, col_accent);
    ImGui::TextUnformatted(up);
    ImGui::PopStyleColor();
    ImGui::PopFont();
}

// Option rows: the label on the left, the control fills the right column, so no text is cut.
static bool sect(const char *title)
{
    heading(title);
    if (!ImGui::BeginTable(title, 2, ImGuiTableFlags_None)) return false;
    ImGui::TableSetupColumn("label", ImGuiTableColumnFlags_WidthStretch, 0.40f);
    ImGui::TableSetupColumn("value", ImGuiTableColumnFlags_WidthStretch, 0.60f);
    return true;
}

static void row(const char *label, const char *tag = 0, const ImVec4 &tc = col_muted)
{
    row_hot = false;
    ImGui::TableNextRow();
    ImGui::TableNextColumn();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (tag) badge(tag, tc);
    ImGui::TableNextColumn();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::PushID(label);
}

static void end(const char *help)
{
    tip(help);
    if (row_hot) ImGui::TableSetBgColor(ImGuiTableBgTarget_RowBg0, IM_COL32(255, 255, 255, 12));
    ImGui::PopID();
}

static bool combo_int(int *v, const int *vals, const char *const *names, int n)
{
    int cur = 0;
    for (int i = 0; i < n; i++)
        if (vals[i] == *v) cur = i;
    if (ImGui::Combo("##v", &cur, names, n) && vals[cur] != *v) { *v = vals[cur]; settings_commit(v); return true; }
    return false;
}

static bool check(int *v)
{
    bool b = *v != 0;
    if (!ImGui::Checkbox("##v", &b)) return false;
    *v = b;
    settings_commit(v);
    return true;
}

static const tweak_info *find_tw(const char *cat, const char *name)
{
    for (const tweak_info &t : tw)
        if (!strcmp(t.cat, cat) && !strcmp(t.name, name)) return &t;
    return 0;
}

static float tw_value(const tweak_info &t) { return t.flags & (TWK_F_USER | TWK_F_FORCED) ? t.want : t.cur; }

static bool tw_same(const tweak_info &t, float a, float b)
{
    if (t.type == TWK_BOOL) return (a != 0) == (b != 0);
    if (t.type == TWK_INT) return (int)a == (int)b;
    return fabsf(a - b) <= fabsf(b) * 1e-6f;
}

// A user change: back to "no override" when it lands on the game value.
static void tw_put(const tweak_info &t, float v, bool save)
{
    if (tw_same(t, v, t.def)) { if (t.flags & TWK_F_USER) tweaks_reset(t.cat, t.name); return; }
    tweaks_set(t.cat, t.name, v);
    if (save) tweaks_save();
}

static const char *dev_name(int d)
{
    static const char *const n[4] = {"Keyboard and mouse", "Xbox gamepad", "PlayStation gamepad", "Gamepad"};
    return d >= 0 && d < 4 ? n[d] : "?";
}

// ---- display changes that need a confirm: fullscreen and monitor ----

static struct { int pending, full, mon; double t0; } dconf;
#define DCONF_SECONDS 10

static void display_apply(int full, int mon)
{
    int was_full = settings.fullscreen, was_mon = settings.monitor;
    settings.fullscreen = full;
    settings.monitor = mon;
    if (full != was_full) settings_commit(&settings.fullscreen);
    if (mon != was_mon) settings_commit(&settings.monitor);
    if (!ui_win_fullscreen) return;
    if (full != was_full) ui_win_fullscreen(full);
    else if (full && mon != was_mon) ui_win_fullscreen(1);
}

static void display_change(int full, int mon)
{
    if (!dconf.pending) dconf.full = settings.fullscreen, dconf.mon = settings.monitor;
    display_apply(full, mon);
    if (full == dconf.full && mon == dconf.mon) { dconf.pending = 0; return; }
    dconf.pending = 1;
    dconf.t0 = now_s();
    printf("ui: display change, fullscreen %d monitor %d, confirm within %d s\n", full, mon, DCONF_SECONDS);
}

static void display_revert(const char *why)
{
    printf("ui: display change reverted (%s)\n", why);
    dconf.pending = 0;
    display_apply(dconf.full, dconf.mon);
}

static void display_confirm_popup(void)
{
    if (!dconf.pending) return;
    if (!ImGui::IsPopupOpen("Keep display settings?")) ImGui::OpenPopup("Keep display settings?");
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Keep display settings?", 0, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoTitleBar)) return;
    int left = DCONF_SECONDS - (int)(now_s() - dconf.t0);
    ImGui::PushFont(ui_font_big);
    ImGui::TextUnformatted("Keep these display settings?");
    ImGui::PopFont();
    ImGui::TextDisabled("Going back in %d s", left < 0 ? 0 : left);
    ImGui::Spacing();
    ImGui::Spacing();
    float w = ImGui::GetFontSize() * 6;
    ImGui::PushStyleColor(ImGuiCol_Button, col_accent);
    if (ImGui::Button("Keep", ImVec2(w, 0))) { dconf.pending = 0; printf("ui: display change kept\n"); ImGui::CloseCurrentPopup(); }
    ImGui::PopStyleColor();
    ImGui::SetItemDefaultFocus();
    ImGui::SameLine();
    if (ImGui::Button("Revert", ImVec2(w, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape) || ImGui::IsKeyPressed(ImGuiKey_GamepadFaceRight)) {
        display_revert("by the user");
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

// ---- Graphics ----

struct preset { const char *name; int scale, msaa, ssaa, aniso, aa; const char *help; };
static const preset presets[4] = {
    {"Low", 1, 1, 1, 1, AA_OFF, "Wii resolution, no smoothing."},
    {"Medium", 2, 2, 1, 4, AA_FXAA, "2x resolution, 2x MSAA, FXAA."},
    {"High", 3, 4, 1, 8, AA_SMAA, "3x resolution, 4x MSAA, SMAA."},
    {"Ultra", 4, 8, 1, 16, AA_SMAA, "4x resolution, 8x MSAA, SMAA. Needs a fast GPU."},
};

static int preset_now(void)
{
    for (int i = 0; i < 4; i++) {
        const preset &p = presets[i];
        if (settings.gfx_scale == p.scale && settings.msaa == p.msaa && settings.ssaa == p.ssaa && settings.aniso == p.aniso &&
            settings.post_aa == p.aa)
            return i;
    }
    return -1;
}

static void preset_apply(const preset &p)
{
    settings.gfx_scale = p.scale; settings_commit(&settings.gfx_scale);
    settings.msaa = p.msaa; settings_commit(&settings.msaa);
    settings.ssaa = p.ssaa; settings_commit(&settings.ssaa);
    settings.aniso = p.aniso; settings_commit(&settings.aniso);
    settings.post_aa = p.aa; settings_commit(&settings.post_aa);
    printf("ui: graphics preset %s\n", p.name);
}

// Segmented buttons: the active one in the accent colour.
static bool seg_button(const char *label, bool on, float w)
{
    if (on) {
        ImGui::PushStyleColor(ImGuiCol_Button, col_accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ui_col_accent_hi);
        ImGui::PushStyleColor(ImGuiCol_Text, ui_col_on_accent);
    }
    bool r = ImGui::Button(label, ImVec2(w, 0));
    if (on) ImGui::PopStyleColor(3);
    return r;
}

static void preset_row(void)
{
    int cur = preset_now();
    row("Preset", cur < 0 ? "Custom" : 0);
    float sp = ImGui::GetStyle().ItemSpacing.x * 0.5f, w = (ImGui::GetContentRegionAvail().x - 3 * sp) / 4;
    for (int i = 0; i < 4; i++) {
        if (i) ImGui::SameLine(0, sp);
        if (seg_button(presets[i].name, i == cur, w)) preset_apply(presets[i]);
        tip(presets[i].help);
    }
    end(0);
}

// Game render switches: the game's own tweak variables. The frame test results are in SETTINGS.md.
static const struct { const char *label, *cat, *name, *help; } rswitch[] = {
    {"Bump maps", "Rendering", "Render bump maps", 0},
    {"Specular maps", "Rendering", "Render spec maps", 0},
    {"Character shadows", "Rendering", "Render actor shadows", 0},
    {"HDR glow", "PostProcessFx", "enableHDR", "Glow around bright lights."},
    {"Off-screen effects", "__Debug", "Disable FX Culling", "Draws effects that are just out of view."},
};

static void render_switches(void)
{
    if (!sect("Game effects")) return;
    for (const auto &r : rswitch) {
        const tweak_info *t = find_tw(r.cat, r.name);
        row(r.label, t && (t->flags & TWK_F_USER) ? "Changed" : 0, col_accent);
        if (!t) {
            ImGui::BeginDisabled();
            bool b = false;
            ImGui::Checkbox("##v", &b);
            ImGui::EndDisabled();
            end("Available once the game has started.");
            continue;
        }
        bool b = tw_value(*t) != 0;
        if (ImGui::Checkbox("##v", &b)) tw_put(*t, b ? 1.0f : 0.0f, true);
        // the game's default goes in the hint, so the row stays clean
        static char hint[sizeof rswitch / sizeof rswitch[0]][80];
        int i = (int)(&r - rswitch);
        snprintf(hint[i], sizeof hint[i], "%s%sGame default: %s.", r.help ? r.help : "", r.help ? " " : "", t->def != 0 ? "on" : "off");
        end(hint[i]);
    }
    ImGui::EndTable();
}

static void graphics_tab(void)
{
    if (sect("Display")) {
        preset_row();
        row("Fullscreen");
        bool b = settings.fullscreen;
        if (ImGui::Checkbox("##v", &b)) display_change(b, settings.monitor);
        end("Alt+Enter also works.");

        static char names[17][64];
        static int nmon = -1;
        if (nmon < 0) {
            snprintf(names[0], 64, "Current monitor");
            nmon = ui_win_monitors ? ui_win_monitors(names + 1, 16) : 0;
        }
        row("Monitor");
        const char *cur = settings.monitor == 0 ? names[0] : settings.monitor <= nmon ? names[settings.monitor] : "Not found, using current";
        if (ImGui::BeginCombo("##v", cur)) {
            nmon = ui_win_monitors ? ui_win_monitors(names + 1, 16) : 0;
            for (int i = 0; i <= nmon; i++)
                if (ImGui::Selectable(names[i], settings.monitor == i) && settings.monitor != i) display_change(settings.fullscreen, i);
            ImGui::EndCombo();
        }
        end("The monitor used for fullscreen.");

        row("Vsync");
        check(&settings.vsync);
        end("Stops tearing.");
        row("Widescreen");
        check(&settings.widescreen);
        end("Off gives 4:3 with side bars.");
        row("Widescreen HUD");
        ImGui::BeginDisabled(!settings.widescreen);
        check(&settings.ws_hud);
        ImGui::EndDisabled();
        end("Keeps the HUD in shape at 16:9. Off stretches it like the Wii.");
        static const int asp[2] = {ASPECT_16_9, ASPECT_WINDOW};
        static const char *const aspn[2] = {"16:9", "Fill window"};
        row("Aspect ratio");
        ImGui::BeginDisabled(!settings.widescreen);
        combo_int(&settings.aspect, asp, aspn, 2);
        ImGui::EndDisabled();
        end("Fill window shows more on wide screens. Online play stays 16:9.");
        static const int ha[2] = {HUD_AREA_SCREEN, HUD_AREA_16_9};
        static const char *const han[2] = {"Screen edges", "Centre 16:9"};
        row("HUD area");
        ImGui::BeginDisabled(!settings.widescreen || settings.aspect != ASPECT_WINDOW);
        combo_int(&settings.hud_area, ha, han, 2);
        ImGui::EndDisabled();
        end("Where the HUD sits on screens wider than 16:9.");
        static const int mb[2] = {MENU_BARS_OFF, MENU_BARS_BLACK};
        static const char *const mbn[2] = {"Off", "Black"};
        row("Menu bars");
        ImGui::BeginDisabled(!settings.widescreen || !settings.ws_hud);
        combo_int(&settings.menu_bars, mb, mbn, 2);
        ImGui::EndDisabled();
        end("Black bars beside the 4:3 menu screens.");
        static const int caps[4] = {30, 60, 120, 0};
        static const char *const capn[4] = {"30 (Wii)", "60", "120", "Unlimited"};
        row("Frame rate");
        combo_int(&settings.fps_cap, caps, capn, 4);
        end("Above 30 is smoother. Physics stays at Wii speed.");
        row("Frame limiter");
        ImGui::SliderInt("##v", &settings.frame_limit, 0, 240, settings.frame_limit ? "%d fps" : "Off");
        if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.frame_limit);
        end("Caps how often a new frame is shown.");
        row("Frame interpolation");
        check(&settings.interpolation);
        end("Blends frames for smooth motion at 30 fps. Adds a little delay. OpenGL only.");
        row("Show frame time");
        check(&settings.frame_time);
        end(0);
        ImGui::EndTable();
    }
    if (sect("Quality")) {
        row("Resolution");
        int sc = settings.gfx_scale;
        char fmt[64];
        snprintf(fmt, sizeof fmt, "%%dx   %dx%d", 640 * sc, 528 * sc);
        if (ImGui::SliderInt("##v", &sc, 1, 8, fmt)) settings.gfx_scale = sc;
        if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.gfx_scale);
        end("Higher is sharper and slower.");
        static const int ms[4] = {1, 2, 4, 8};
        static const char *const msn[4] = {"Off", "2x", "4x", "8x"};
        row("MSAA");
        combo_int(&settings.msaa, ms, msn, 4);
        end("Smooths the edges of objects.");
        static const int ss[4] = {1, 2, 3, 4};
        static const char *const ssn[4] = {"Off", "2x", "3x", "4x"};
        row("SSAA");
        combo_int(&settings.ssaa, ss, ssn, 4);
        end("Smooths everything. Very slow.");
        static const int an[5] = {1, 2, 4, 8, 16};
        static const char *const ann[5] = {"Off", "2x", "4x", "8x", "16x"};
        row("Anisotropic filtering");
        combo_int(&settings.aniso, an, ann, 5);
        end("Sharper floors and walls at an angle.");
        static const int tf[3] = {TEXF_GAME, TEXF_NEAREST, TEXF_LINEAR};
        static const char *const tfn[3] = {"Game default", "Nearest", "Linear"};
        row("Texture filtering");
        combo_int(&settings.tex_filter, tf, tfn, 3);
        end("Game default looks like the Wii.");
        row("Texture detail");
        ImGui::SliderFloat("##v", &settings.tex_lod_bias, -3.0f, 1.0f, settings.tex_lod_bias == 0.0f ? "Game" : "%+.2f");
        if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.tex_lod_bias);
        end("Lower is sharper far away, but can shimmer.");
        static const int pa[3] = {AA_OFF, AA_FXAA, AA_SMAA};
        static const char *const pan[3] = {"Off", "FXAA", "SMAA"};
        row("Post-process AA");
        combo_int(&settings.post_aa, pa, pan, 3);
        end("SMAA is sharper than FXAA.");
        static const int er[2] = {COPYRES_NATIVE, COPYRES_FULL};
        static const char *const ern[2] = {"Native (fast)", "Full"};
        row("Effects resolution");
        combo_int(&settings.copy_res, er, ern, 2);
        end("Resolution of glow, blur and post-process AA.");
        row("Graphics thread", "Restart");
        check(&settings.gpu_thread);
        end("Faster on most PCs.");
        row("Gamma");
        ImGui::SliderFloat("##v", &settings.gamma, 0.5f, 2.0f, "%.2f");
        if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.gamma);
        end("1.00 is the original picture.");
        ImGui::EndTable();
    }
    if (sect("View")) {
        float def = game_fov_default();
        bool custom = settings.fov >= 30;
        row("Field of view", custom ? "Changed" : 0, col_accent);
        float v = custom ? settings.fov : def > 0 ? def : 76.0f;
        char fmt[48];
        snprintf(fmt, sizeof fmt, custom ? "%%.0f\xC2\xB0" : "%%.0f\xC2\xB0 (game)");
        float bw = ImGui::CalcTextSize("Reset").x + ImGui::GetStyle().FramePadding.x * 2;
        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x - bw - ImGui::GetStyle().ItemSpacing.x);
        if (ImGui::SliderFloat("##v", &v, 50.0f, 110.0f, fmt)) settings.fov = roundf(v);
        if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.fov);
        tip("Cut scenes keep their own view.");
        ImGui::SameLine();
        ImGui::BeginDisabled(!custom);
        if (ImGui::Button("Reset")) { settings.fov = 0; settings_commit(&settings.fov); }
        ImGui::EndDisabled();
        end("Back to the game's field of view.");
        ImGui::EndTable();
    }
    render_switches();
}

// ---- Controls ----

static void profile_row(void)
{
    static char list[32][32];
    static int n;
    static char name[32];
    const char *act = input_profile_active();
    row("Profile");
    float sp = ImGui::GetStyle().ItemSpacing.x * 0.5f, bw = (ImGui::GetContentRegionAvail().x - 2 * sp) / 3;
    ImGui::SetNextItemWidth(bw);
    if (ImGui::BeginCombo("##profile", act[0] ? act : "Default")) {
        n = input_profile_list(list, 32);
        for (int i = 0; i < n; i++)
            if (ImGui::Selectable(list[i][0] ? list[i] : "Default", !strcmp(list[i], act))) { ui_capture_action = -1; input_profile_switch(list[i]); }
        ImGui::EndCombo();
    }
    tip(0);
    ImGui::SameLine(0, sp);
    if (ImGui::Button("Reload", ImVec2(bw, 0))) { ui_capture_action = -1; input_profile_load(); }
    tip("Reads the profile file again.");
    ImGui::SameLine(0, sp);
    if (ImGui::Button("Reset", ImVec2(bw, 0))) { ui_capture_action = -1; input_bindings_reset(); input_bindings_save(); }
    end("Puts back the default keys and buttons.");
    row("New profile");
    ImGui::SetNextItemWidth(2 * bw + sp);
    bool enter = ImGui::InputTextWithHint("##newname", "Name", name, sizeof name, ImGuiInputTextFlags_EnterReturnsTrue);
    tip("Saves the current bindings under a new name.");
    ImGui::SameLine(0, sp);
    ImGui::BeginDisabled(!name[0]);
    if ((ImGui::Button("Save as", ImVec2(bw, 0)) || enter) && name[0]) { input_profile_save_as(name); name[0] = 0; }
    ImGui::EndDisabled();
    end("Saves the current bindings under a new name.");
}

// Local co-op: P2 is Wii Remote 2 with its own device. The game starts every mission in co-op.
static void coop_dev_row(const char *label, int p)
{
    static const char *const names[5] = {"Keyboard and mouse", "Gamepad 1", "Gamepad 2", "Gamepad 3", "Gamepad 4"};
    int d = settings.coop_dev[p];
    char pad[64] = "";
    bool there = d == COOP_DEV_KM || input_sdl_pad_name(d - 1, pad, sizeof pad);
    row(label, there ? "Ready" : "Missing", there ? col_good : col_warn);
    if (ImGui::Combo("##v", &settings.coop_dev[p], names, 5)) settings_commit(&settings.coop_dev[p]);
    if (pad[0]) ImGui::TextDisabled("%s", pad);
    end(p ? "Without a device, this player stands still." : "Player 1 has the menus.");
}

static void coop_section(void)
{
    if (!sect("Local co-op")) return;
    bool net = mp_local_player() >= 0;
    ImGui::BeginDisabled(net);
    row("Local co-op", "Restart");
    check(&settings.local_coop);
    end("Split screen on this PC. Off during online play.");
    if (settings.local_coop) {
        static const char *const counts[3] = {"2", "3", "4"};
        int ci = settings.coop_players < 2 ? 0 : settings.coop_players > 4 ? 2 : settings.coop_players - 2;
        row("Players", "Restart");
        if (ImGui::Combo("##v", &ci, counts, 3)) { settings.coop_players = ci + 2; settings_commit(&settings.coop_players); }
        end(0);
        coop_dev_row("Player 1", 0);
        coop_dev_row("Player 2", 1);
        if (settings.coop_players >= 3) coop_dev_row("Player 3", 2);
        if (settings.coop_players >= 4) coop_dev_row("Player 4", 3);
        int np = settings.coop_players < 2 ? 2 : settings.coop_players > 4 ? 4 : settings.coop_players;
        bool same = false;
        for (int i = 0; i < np; i++)
            for (int j = i + 1; j < np; j++) same |= settings.coop_dev[i] == settings.coop_dev[j];
        if (same) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TextColored(col_warn, "Each player needs their own device.");
        }
        static const char *const views[3] = {"Split", "Player 1 only", "Player 2 only"};
        row("View");
        if (ImGui::Combo("##v", &settings.view_player, views, 3)) settings_commit(&settings.view_player);
        end("Online play ignores this.");
    }
    ImGui::EndDisabled();
    ImGui::EndTable();
}

// Wii Remote (gbwii.ini) and pad motion (the bind profile, as the pointer speed)
static void wiimote_rows(void)
{
    static const char *const modes[3] = {"Off", "Direct (IR)", "As gamepad"};
    inwm_state s;
    int on = inwm_get(&s);
    row("Wii Remote", "Restart");
    if (ImGui::Combo("##v", &settings.wiimote, modes, 3)) settings_commit(&settings.wiimote);
    if (settings.wiimote == WIIMOTE_DIRECT) ImGui::TextDisabled("%s", on ? (s.nunchuk ? "Connected, with Nunchuk" : "Connected, no Nunchuk") : "Not found");
    end("A real Wii Remote over Bluetooth or a DolphinBar.");
    if (settings.wiimote == WIIMOTE_DIRECT) {
        row("IR pointer");
        check(&settings.wiimote_ir);
        end("Uses a sensor bar for the pointer.");
        row("IR range");
        ImGui::SliderFloat("##v", &settings.wiimote_ir_range, 0.5f, 3.0f, "%.2f");
        if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.wiimote_ir_range);
        end("Higher needs less turning.");
        static const char *const flips[4] = {"Off", "Flip X", "Flip Y", "Flip X and Y"};
        row("IR flip");
        if (ImGui::Combo("##v", &settings.wiimote_ir_flip, flips, 4)) settings_commit(&settings.wiimote_ir_flip);
        end("Use this if the pointer moves the wrong way.");
    }
    row("Motion controls");
    if (check(&inwm_cfg.motion)) input_bindings_save();
    end("Shake and tilt a motion pad like a Wii Remote.");
    row("Gyro aim");
    if (check(&inwm_cfg.gyro_aim)) input_bindings_save();
    end("Turn the pad to aim.");
    row("Gyro speed");
    ImGui::BeginDisabled(!inwm_cfg.gyro_aim);
    ImGui::SliderFloat("##v", &inwm_cfg.gyro_sens, 0.1f, 5.0f, "%.2f");
    if (ImGui::IsItemDeactivatedAfterEdit()) input_bindings_save();
    ImGui::EndDisabled();
    end(0);
}

static void controls_tab(void)
{
    if (ImGui::BeginTable("cols", 2, ImGuiTableFlags_None)) {
        ImGui::TableNextColumn();
        if (sect("Camera")) {
            row("Camera");
            int cam = settings.camera_mode;
            if (ImGui::RadioButton("PC", cam == CAM_PC)) cam = CAM_PC;
            tip("Mouse or right stick turns the camera.");
            ImGui::SameLine(0, ImGui::GetFontSize());
            if (ImGui::RadioButton("Wii", cam == CAM_WII)) cam = CAM_WII;
            if (cam != settings.camera_mode) { settings.camera_mode = cam; settings_commit(&settings.camera_mode); }
            end("The pointer moves, the camera turns at the screen edge.");
            row("Sensitivity");
            ImGui::SliderFloat("##v", (float *)&settings.camera_sens, 0.1f, 5.0f, "%.2f");
            if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.camera_sens);
            end(0);
            row("Invert Y");
            check(&settings.invert_y);
            end(0);
            static const char *const assist[3] = {"Gamepad only", "Off", "On"};
            row("Aim assist");
            if (ImGui::Combo("##v", (int *)&settings.aim_assist, assist, 3)) {
                settings_commit(&settings.aim_assist);
                camera_set_aim_assist(settings.aim_assist);
            }
            end("The beam bends toward a near ghost.");
            static const char *const beam[3] = {"Auto", "Classic", "Locked"};
            row("Beam aim");
            if (ImGui::Combo("##v", (int *)&settings.beam_aim, beam, 3)) settings_commit(&settings.beam_aim);
            end("Locked keeps the beam on the crosshair. Classic trails it like the Wii.");
            static const char *const wrangle[2] = {"Free cursor", "Centre"};
            row("Wrangle aim");
            if (ImGui::Combo("##v", (int *)&settings.camera_wrangle, wrangle, 2)) {
                settings_commit(&settings.camera_wrangle);
                camera_set_wrangle(settings.camera_wrangle);
            }
            end("How you aim while you wrangle a ghost.");
            static const char *const prompts[5] = {"Auto", "Keyboard", "Xbox", "PlayStation", "Wii"};
            row("Button prompts", "Restart");
            if (ImGui::Combo("##v", (int *)&settings.button_prompts, prompts, 5)) settings_commit(&settings.button_prompts);
            end("Auto follows the last device you used.");
            ImGui::EndTable();
        }
        ImGui::TableNextColumn();
        if (sect("Pointer and gamepad")) {
            row("Pointer speed");
            float ps = input_pointer_speed() * 1000;
            if (ImGui::SliderFloat("##v", &ps, 0.5f, 10.0f, "%.2f")) input_set_pointer_speed(ps / 1000);
            if (ImGui::IsItemDeactivatedAfterEdit()) input_bindings_save();
            end("The Wii pointer in menus and with the Wii camera.");
            row("Left dead zone");
            ImGui::SliderFloat("##v", (float *)&settings.deadzone_left, 0.0f, 0.9f, "%.2f");
            if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.deadzone_left);
            end("Raise it if your character drifts.");
            row("Right dead zone");
            ImGui::SliderFloat("##v", (float *)&settings.deadzone_right, 0.0f, 0.9f, "%.2f");
            if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.deadzone_right);
            end("Raise it if the camera drifts.");
            row("Rumble");
            ImGui::SliderInt("##v", (int *)&settings.rumble, 0, 100, settings.rumble ? "%d %%" : "Off");
            if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.rumble);
            end(0);
            wiimote_rows();
            ImGui::EndTable();
        }
        ImGui::EndTable();
    }

    coop_section();
    if (sect("Bindings")) {
        profile_row();
        ImGui::EndTable();
    }
    int lt = input_pad_label_type();
    float h = fmaxf(ImGui::GetContentRegionAvail().y, ImGui::GetFrameHeightWithSpacing() * 8);
    if (ImGui::BeginTable("keys", 1 + INPUT_ALL_SLOTS, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_PadOuterX, ImVec2(0, h))) {
        ImGui::TableSetupScrollFreeze(0, 1);
        ImGui::TableSetupColumn("Action", ImGuiTableColumnFlags_WidthStretch, 2.2f);
        static const char *const head[INPUT_ALL_SLOTS] = {"Key", "Key 2", "Key 3", "Pad", "Pad 2"};
        for (int s = 0; s < INPUT_ALL_SLOTS; s++) ImGui::TableSetupColumn(head[s], ImGuiTableColumnFlags_WidthStretch, 1);
        ImGui::TableHeadersRow();
        for (int a = 0; a < input_action_count(); a++) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::AlignTextToFramePadding();
            ImGui::TextUnformatted(input_action_get(a)->label);
            for (int s = 0; s < INPUT_ALL_SLOTS; s++) {
                ImGui::TableNextColumn();
                int key = input_action_key(a, s);
                char lbl[64];
                bool cap = ui_capture_action == a && ui_capture_slot == s;
                if (cap) snprintf(lbl, sizeof lbl, "%s##%d_%d", s >= INPUT_SLOTS ? "Press a button" : "Press a key", a, s);
                else snprintf(lbl, sizeof lbl, "%s##%d_%d", key ? input_key_label(key, lt) : "", a, s);
                if (cap) ImGui::PushStyleColor(ImGuiCol_Button, col_accent);
                if (ImGui::Button(lbl, ImVec2(-FLT_MIN, 0))) { ui_capture_slot = s; ui_capture_action = a; }
                if (cap) ImGui::PopStyleColor();
                if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && key) { input_action_set(a, s, 0); input_bindings_save(); }
                tip(cap ? "Esc or View cancels." : s >= INPUT_SLOTS ? "Select, then press a pad button. Right click clears." : "Select, then press a key. Right click clears.");
            }
        }
        ImGui::EndTable();
    }
}

// ---- Audio ----

static void audio_tab(void)
{
    if (!sect("Volume")) return;
    row("Master");
    ImGui::SliderInt("##v", &settings.volume, 0, 100, "%d %%");
    if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.volume);
    end(0);
    row("Music");
    ImGui::SliderInt("##m", &settings.volume_music, 0, 100, "%d %%");
    if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.volume_music);
    end("Music and long sound loops.");
    row("Effects");
    ImGui::SliderInt("##s", &settings.volume_sfx, 0, 100, "%d %%");
    if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.volume_sfx);
    end(0);
    row("Dialogue");
    ImGui::SliderInt("##d", &settings.volume_dialogue, 0, 100, "%d %%");
    if (ImGui::IsItemDeactivatedAfterEdit()) settings_commit(&settings.volume_dialogue);
    end("Videos follow Master only.");
    ImGui::EndTable();
}

// ---- Game ----

// Save states: quick slot on F5 and F7, menu slots 1..4. They live in memory until the game closes.
static void savestate_rows(void)
{
    row("Save states");
    check(&settings.savestates);
    end("F5 saves, F7 loads. Lost when the game closes. Off in online play.");
    if (settings.savestates) {
        for (int i = 1; i < SS_SLOTS; i++) {
            char l[32];
            snprintf(l, sizeof l, "Slot %d", i);
            row(l);
            if (ImGui::Button("Save")) ss_request_save(i);
            ImGui::SameLine();
            ImGui::BeginDisabled(!ss_slot_used(i));
            if (ImGui::Button("Load")) ss_request_load(i);
            ImGui::EndDisabled();
            ImGui::SameLine();
            ImGui::TextDisabled("%s", ss_slot_used(i) ? "Saved" : "Empty");
            end(0);
        }
        row("Status");
        ImGui::AlignTextToFramePadding();
        ImGui::TextWrapped("%s", ss_status()[0] ? ss_status() : "-");
        end(0);
    }
}

static void game_tab(void)
{
    static const char *const langs[3] = {"English", "French", "Spanish"};
    if (sect("Start")) {
        int run = game_language_running();
        row("Language", "Restart");
        int l = settings.language;
        if (ImGui::Combo("##v", &l, langs, 3) && l != settings.language) { settings.language = l; settings_commit(&settings.language); }
        end(0);
        if (run >= 0 && run != settings.language) {
            row("In use");
            ImGui::AlignTextToFramePadding();
            ImGui::TextColored(col_accent, "%s until you restart", langs[run]);
            end(0);
        }
        row("Skip intro videos", "Restart");
        check(&settings.skip_logos);
        end(0);
        ImGui::EndTable();
    }
    if (sect("Features")) {
        row("Photo mode");
        check(&settings.photo_mode);
        end("F9 or both sticks to enter. WASD and mouse move. F8 saves a shot.");
        savestate_rows();
        ImGui::EndTable();
    }
}

// ---- Game Tweaks ----

struct tw_row { int kind, idx, count, changed; };   // kind 0: category header, 1: entry

static void tw_number(const char *fmtv, float v, char *out, size_t n, int type)
{
    if (type == TWK_BOOL) snprintf(out, n, "%s", v != 0 ? "on" : "off");
    else if (type == TWK_INT) snprintf(out, n, "%d", (int)v);
    else snprintf(out, n, fmtv, (double)v);
}

static const char *tw_fmt(const tweak_info &t)
{
    float s = t.step > 0 ? t.step : 0.01f;
    return s >= 1 ? "%.0f" : s >= 0.1f ? "%.1f" : s >= 0.01f ? "%.2f" : "%.3f";
}

static void tw_value_cell(const tweak_info &t)
{
    float v = tw_value(t);
    bool ro = (t.flags & (TWK_F_LOCKED | TWK_F_FORCED)) != 0;
    ImGui::BeginDisabled(ro);
    ImGui::SetNextItemWidth(-FLT_MIN);
    // an int with the range 0..1 is a switch in all but its type (Render spec maps, Render bump maps)
    if (t.type == TWK_BOOL || (t.type == TWK_INT && t.min == 0 && t.max == 1)) {
        bool b = v != 0;
        if (ImGui::Checkbox("##v", &b)) tw_put(t, b, true);
    } else if (t.type == TWK_INT) {
        int iv = (int)v;
        bool ch = t.max > t.min ? ImGui::SliderInt("##v", &iv, (int)t.min, (int)t.max, "%d", ImGuiSliderFlags_AlwaysClamp)
                                : ImGui::InputInt("##v", &iv, t.step >= 1 ? (int)t.step : 1);
        if (ch) tw_put(t, (float)iv, false);
        if (ImGui::IsItemDeactivatedAfterEdit()) tweaks_save();
    } else {
        float fv = v;
        bool ch = t.max > t.min ? ImGui::SliderFloat("##v", &fv, t.min, t.max, tw_fmt(t))
                                : ImGui::DragFloat("##v", &fv, t.step > 0 ? t.step : 0.01f, 0, 0, tw_fmt(t));
        if (ch) tw_put(t, fv, false);
        if (ImGui::IsItemDeactivatedAfterEdit()) tweaks_save();
    }
    ImGui::EndDisabled();
    if (t.flags & TWK_F_LOCKED) tip(!strcmp(t.name, "Snap Beam Enabled") ? "Set by Controls > Aim assist." : "Set by Graphics > Frame rate.");
    else if (t.flags & TWK_F_FORCED) tip("Set by Extras.");
    else if (t.type != TWK_BOOL) tip("Ctrl+click to type a value.");
}

static void tweaks_tab(void)
{
    static char search[64];
    static bool changed_only;
    static std::map<std::string, bool> open_cat;
    static std::vector<tw_row> rows;
    static std::vector<std::string> cats;

    int nuser = 0;
    for (const tweak_info &t : tw) nuser += (t.flags & TWK_F_USER) != 0;
    float u = ImGui::GetFontSize();
    ImGui::SetNextItemWidth(u * 8);
    ImGui::InputTextWithHint("##search", "Search", search, sizeof search);
    tip(0);
    ImGui::SameLine();
    ImGui::Checkbox("Changed only", &changed_only);
    tip(0);
    ImGui::SameLine();
    ImGui::BeginDisabled(!nuser);
    if (ImGui::Button("Reset all")) ImGui::OpenPopup("Reset all tweaks?");
    ImGui::EndDisabled();
    tip(0);
    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%d tweaks, %d changed", (int)tw.size(), nuser);
    if (ImGui::BeginPopupModal("Reset all tweaks?", 0, ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar)) {
        ImGui::PushFont(ui_font_big);
        ImGui::Text("Reset %d changed tweaks?", nuser);
        ImGui::PopFont();
        ImGui::Spacing();
        float bw = ImGui::GetFontSize() * 6;
        ImGui::PushStyleColor(ImGuiCol_Button, col_accent);
        if (ImGui::Button("Reset all", ImVec2(bw, 0))) { tweaks_reset_all(); ImGui::CloseCurrentPopup(); }
        ImGui::PopStyleColor();
        ImGui::SetItemDefaultFocus();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(bw, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    if (tw.empty()) {
        ImGui::TextDisabled("Tweaks appear once the title screen loads.");
        return;
    }

    // Rows: categories in registry order, each with its matching entries.
    bool filt = search[0] || changed_only;
    rows.clear();
    cats.clear();
    std::map<std::string, int> cat_of;
    std::vector<std::vector<int>> members;
    for (int i = 0; i < (int)tw.size(); i++) {
        const tweak_info &t = tw[i];
        if (changed_only && !(t.flags & (TWK_F_USER | TWK_F_FORCED))) continue;
        if (search[0] && !ci_find(t.name, search) && !ci_find(t.cat, search)) continue;
        auto it = cat_of.find(t.cat);
        int c;
        if (it == cat_of.end()) { c = (int)cats.size(); cat_of[t.cat] = c; cats.push_back(t.cat); members.emplace_back(); }
        else c = it->second;
        members[c].push_back(i);
    }
    for (int c = 0; c < (int)cats.size(); c++) {
        int ch = 0;
        for (int i : members[c]) ch += (tw[i].flags & TWK_F_USER) != 0;
        rows.push_back({0, c, (int)members[c].size(), ch});
        if (filt || open_cat[cats[c]])
            for (int i : members[c]) rows.push_back({1, i, 0, 0});
    }
    if (rows.empty()) { ImGui::TextDisabled("No match."); return; }

    float rw = ImGui::CalcTextSize("Reset").x + ImGui::GetStyle().FramePadding.x * 2;
    if (!ImGui::BeginTable("tw", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_ScrollY | ImGuiTableFlags_PadOuterX,
                           ImVec2(0, ImGui::GetContentRegionAvail().y)))
        return;
    ImGui::TableSetupScrollFreeze(0, 1);
    ImGui::TableSetupColumn("Tweak", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("Value", ImGuiTableColumnFlags_WidthStretch, 2.4f);
    ImGui::TableSetupColumn("Default", ImGuiTableColumnFlags_WidthStretch, 1.0f);
    ImGui::TableSetupColumn("##reset", ImGuiTableColumnFlags_WidthFixed, rw);
    ImGui::TableHeadersRow();
    ImGuiListClipper clip;
    clip.Begin((int)rows.size());
    while (clip.Step())
        for (int r = clip.DisplayStart; r < clip.DisplayEnd; r++) {
            const tw_row &w = rows[r];
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::PushID(r);
            if (w.kind == 0) {
                const std::string &c = cats[w.idx];
                bool open = filt || open_cat[c];
                char lbl[128];
                // the label is drawn over the selectable: the name in bold, the count muted
                ImGui::AlignTextToFramePadding();
                if (ImGui::Selectable("##cat", false, ImGuiSelectableFlags_SpanAllColumns) && !filt) open_cat[c] = !open;
                tip(0);
                snprintf(lbl, sizeof lbl, "%s   %s", open ? "-" : "+", c.c_str());
                ImVec2 p = ImGui::GetItemRectMin() + ImVec2(ImGui::GetStyle().CellPadding.x, 0);
                ImDrawList *dl = ImGui::GetWindowDrawList();
                dl->AddText(ui_font_bold, ui_font_bold->FontSize, p, ImGui::GetColorU32(ImGuiCol_Text), lbl);
                if (w.changed) snprintf(lbl, sizeof lbl, "%d, %d changed", w.count, w.changed);
                else snprintf(lbl, sizeof lbl, "%d", w.count);
                float nx = p.x + ui_font_bold->CalcTextSizeA(ui_font_bold->FontSize, FLT_MAX, 0, "+   ").x +
                           ui_font_bold->CalcTextSizeA(ui_font_bold->FontSize, FLT_MAX, 0, c.c_str()).x + u * 0.8f;
                dl->AddText(ImVec2(nx, p.y), ImGui::GetColorU32(w.changed ? ImGuiCol_Text : ImGuiCol_TextDisabled), lbl);
                ImGui::PopID();
                continue;
            }
            const tweak_info &t = tw[w.idx];
            ImGui::AlignTextToFramePadding();
            ImGui::Indent(u);
            ImGui::TextUnformatted(t.name);
            ImGui::Unindent(u);
            if (!(t.flags & TWK_F_SIM)) badge("Visual", col_muted);
            if (t.flags & TWK_F_LOCKED) badge("Locked", col_muted);
            if (t.flags & TWK_F_FORCED) badge("Extras", col_accent);
            ImGui::TableNextColumn();
            tw_value_cell(t);
            ImGui::TableNextColumn();
            char d[32];
            tw_number(tw_fmt(t), t.def, d, sizeof d, t.type == TWK_INT && t.min == 0 && t.max == 1 ? TWK_BOOL : t.type);
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("%s", d);
            ImGui::TableNextColumn();
            ImGui::BeginDisabled(!(t.flags & TWK_F_USER));
            if (ImGui::SmallButton("Reset")) tweaks_reset(t.cat, t.name);
            ImGui::EndDisabled();
            tip(0);
            ImGui::PopID();
        }
    ImGui::EndTable();
}

// ---- Extras ----

static void extras_tab(void)
{
    if (!sect("Unlocks")) return;
    row("Enable extras");
    check(&settings.extras);
    end("Unlocks you get stay in your save.");
    ImGui::BeginDisabled(!settings.extras);
    for (int i = 0; i < extras_count; i++) {
        const extras_item &x = extras_list[i];
        row(x.label);
        check(x.flag);
        end(x.help);
    }
    ImGui::EndDisabled();
    ImGui::EndTable();
    if (settings.extras) ImGui::TextDisabled("%d of %d on", extras_active(), extras_count);
}

// ---- Debug ----

static void debug_tab(void)
{
    if (sect("Performance overlay")) {
        row("FPS");
        check(&settings.ov_fps);
        end(0);
        row("Frame time");
        check(&settings.ov_frame);
        end("Average and longest frame in the last second.");
        row("Render thread");
        check(&settings.ov_render);
        end(0);
        row("Game thread");
        check(&settings.ov_guest);
        end(0);
        row("Resolution");
        check(&settings.ov_res);
        end(0);
        row("Graphics card");
        check(&settings.ov_gpu);
        end(0);
        ImGui::EndTable();
    }
    if (!sect("Debug")) return;
    row("Renderer");
    ImGui::AlignTextToFramePadding();
    ImGui::TextWrapped("OpenGL 3.3, %s", renderer);
    end(0);
    row("Tweaks");
    ImGui::AlignTextToFramePadding();
    ImGui::Text("%d, %d changed, %d change gameplay", (int)tw.size(), tweaks_user_count(), tweaks_count_sim_overrides());
    end(0);
    row("Dear ImGui");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(IMGUI_VERSION);
    end(0);
    row("Game thread profiler");
    check(&settings.profiler);
    end("Writes the busiest game functions for each slow frame and the long disc waits to gbwii.log. The game runs a little slower.");
    row("Crash reports");
    check(&settings.crash_report);
    end("Saves a crash folder to send with a bug report.");
    row("Include memory");
    check(&settings.crash_ram_dump);
    end("Adds 88 MB of Wii memory. Only if a developer asks.");
    ImGui::EndTable();
}

// ---- the window ----

static const char *const tab_names[UI_TAB_COUNT] = {"Graphics", "Controls", "Audio", "Game", "Game Tweaks", "Extras", "Debug"};

// Small key caps for the footer legend.
static void key_hint(const char *key, const char *what)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImFont *f = ui_font_head;
    float fs = ImGui::GetFontSize() * 0.8f, h = ImGui::GetFrameHeight();
    ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, key), pad(fs * 0.45f, fs * 0.15f);
    ImVec2 p = ImGui::GetCursorScreenPos();
    p.y += (h - ts.y - 2 * pad.y) * 0.5f;
    dl->AddRectFilled(p, p + ts + pad * 2, ImGui::GetColorU32(ImGuiCol_Button), fs * 0.3f);
    dl->AddText(f, fs, p + pad, ImGui::GetColorU32(ImGuiCol_Text), key);
    ImGui::Dummy(ImVec2(ts.x + 2 * pad.x, h));
    ImGui::SameLine(0, fs * 0.5f);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", what);
}

static float key_hint_w(const char *key, const char *what)
{
    float fs = ImGui::GetFontSize() * 0.8f;
    return ui_font_head->CalcTextSizeA(fs, FLT_MAX, 0, key).x + fs * 0.9f + fs * 0.5f + ImGui::CalcTextSize(what).x;
}

static void header(void)
{
    float fs = ImGui::GetFontSize();
    float y0 = ImGui::GetCursorPosY();
    ui_title("Settings", fs * 1.8f, ImGui::GetColorU32(ImGuiCol_Text));
    float y1 = ImGui::GetCursorPosY(), right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    int dev = input_active_device();
    const char *prof = input_profile_active();
    char b[160];
    snprintf(b, sizeof b, "%s    Profile: %s", dev_name(dev), prof[0] ? prof : "Default");
    float w = ImGui::CalcTextSize(b).x;
    float ex = settings.extras ? ImGui::CalcTextSize("Extras on").x + fs * 1.6f : 0;
    ImGui::SetCursorPos(ImVec2(right - w - ex, y0 + (y1 - y0 - ImGui::GetFrameHeight()) * 0.5f));
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", b);
    if (settings.extras) badge("Extras on", col_accent);
    ImGui::SetCursorPosY(y1);
}

static void settings_window(float W, float H, bool first)
{
    float ww = fminf(W * 0.86f, H * 1.85f), wh = H * 0.9f;
    ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ww, wh), ImGuiCond_Always);
    if (first) ImGui::SetNextWindowFocus();
    ImGui::Begin("PC Settings", 0, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoResize |
                                       ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
    foot_desc = 0;
    header();
    const ImGuiStyle &st = ImGui::GetStyle();
    float foot = ImGui::GetTextLineHeightWithSpacing() + ImGui::GetFrameHeight() + st.ItemSpacing.y * 3 + 1;
    int tab = shown_tab < 0 ? 0 : shown_tab;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(st.FramePadding.x * 1.4f, st.FramePadding.y * 1.2f));
    ImGui::PushStyleVar(ImGuiStyleVar_ItemInnerSpacing, ImVec2(st.ItemInnerSpacing.x * 0.6f, st.ItemInnerSpacing.y));
    if (ImGui::BeginTabBar("tabs")) {
        for (int i = 0; i < UI_TAB_COUNT; i++) {
            // ui_tab can come from a script or the pad bumpers; a click on a tab sets it here
            ImGuiTabItemFlags f = (ui_tab == i && shown_tab != i) ? ImGuiTabItemFlags_SetSelected : 0;
            if (i != tab) ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
            bool open = ImGui::BeginTabItem(tab_names[i], 0, f);
            if (i != tab) ImGui::PopStyleColor();
            if (open) {
                if (shown_tab != i) ui_tab = shown_tab = i;
                tab = i;
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
    }
    ImGui::PopStyleVar(2);
    ImGui::BeginChild("page", ImVec2(0, -foot), ImGuiChildFlags_NavFlattened);
    switch (tab) {
    case UI_TAB_GRAPHICS: graphics_tab(); break;
    case UI_TAB_CONTROLS: controls_tab(); break;
    case UI_TAB_AUDIO: audio_tab(); break;
    case UI_TAB_GAME: game_tab(); break;
    case UI_TAB_TWEAKS: tweaks_tab(); break;
    case UI_TAB_EXTRAS: extras_tab(); break;
    default: debug_tab(); break;
    }
    ImGui::EndChild();
    ImGui::Separator();
    const char *def = tab == UI_TAB_TWEAKS ? "Visual tweaks only change the picture." : "Changes save at once.";
    ImGui::TextColored(foot_desc ? ImGui::GetStyleColorVec4(ImGuiCol_Text) : col_muted, "%s", foot_desc ? foot_desc : def);
    float right = ImGui::GetCursorPosX() + ImGui::GetContentRegionAvail().x;
    if (ImGui::Button("Back", ImVec2(ImGui::GetFontSize() * 6, 0))) ui_close_request = 1;
    static const char *const keys[3][2] = {{"Esc", "Back"}, {"LB / RB", "Tabs"}, {"F1", "Close"}};
    float gap = ImGui::GetFontSize() * 1.4f, w = 0;
    for (auto &k : keys) w += key_hint_w(k[0], k[1]) + gap;
    ImGui::SameLine(right - w + gap);
    for (int i = 0; i < 3; i++) {
        if (i) ImGui::SameLine(0, gap);
        key_hint(keys[i][0], keys[i][1]);
    }
    display_confirm_popup();
    ImGui::End();
}



// ---- frame ----

extern "C" int ui_netplay_wanted(void);
extern "C" void ui_netplay_draw(float W, float H, float k);

extern "C" int ui_overlay_wanted(void)
{
    return ui_netplay_wanted() || ui_settings_open || ui_pause_button || perf_wanted() || settings.frame_time || dconf.pending;
}

extern "C" void ui_render(int fb_w, int fb_h)
{
    if (!inited) init();
    ImGuiIO &io = ImGui::GetIO();
    double t = now_s();
    frame_stats(t);
    static double prev;
    io.DeltaTime = prev > 0 && t > prev ? (float)(t - prev) : 1.0f / 60;
    prev = t;
    float W = (float)fb_w, H = (float)fb_h, k = fminf(W / 1280.0f, H / 720.0f);
    io.DisplaySize = ImVec2(W, H);
    if (fabsf(k - style_k) > 0.01f) {
        ImGui::GetStyle() = base_style;
        ImGui::GetStyle().ScaleAllSizes(k);
        load_fonts(k);
        style_k = k;
    }
    pthread_mutex_lock(&ev_mx);
    for (int i = 0; i < nev; i++) {
        const ui_ev &e = evq[i];
        if (e.type == EV_POS) io.AddMousePosEvent(e.x * W, e.y * H);
        else if (e.type == EV_BUTTON && e.a < 3) io.AddMouseButtonEvent(e.a, e.x != 0);
        else if (e.type == EV_WHEEL) io.AddMouseWheelEvent(0, e.y);
        else if (e.type == EV_PAD && pad_key(e.a) != ImGuiKey_None) io.AddKeyEvent(pad_key(e.a), e.x != 0);
        else if (e.type == EV_KEY && text_key(e.a) != ImGuiKey_None) io.AddKeyEvent(text_key(e.a), e.x != 0);
        else if (e.type == EV_CHAR) io.AddInputCharacter((unsigned)e.a);
    }
    nev = 0;
    pthread_mutex_unlock(&ev_mx);
#ifndef _WIN32
    io.MouseDrawCursor = ui_settings_open != 0;   // a headless run has no host cursor: draw it into the frame
#endif
    // a display change that nobody confirmed goes back, also with the screen closed
    if (dconf.pending && t - dconf.t0 > DCONF_SECONDS) display_revert("no confirm in time");
    static bool was_open;
    bool open = ui_settings_open != 0, first = open && !was_open;
    was_open = open;
    if (open) {
        static uint32_t gen = ~0u;
        if (first || tweaks_generation() != gen) {
            gen = tweaks_generation();
            tw.resize(1024);
            tw.resize(tweaks_snapshot(tw.data(), 1024));
        }
    }

    ImGui_ImplOpenGL3_NewFrame();
    ImGui::NewFrame();
    if (open) settings_window(W, H, first);
    else if (ui_pause_button) pause_button(W, H);
    if (!open && dconf.pending) display_confirm_popup();
    if (perf_wanted()) perf_window(k);
    if (settings.frame_time) frame_time_text(W, H, k);
    ui_netplay_draw(W, H, k);
    ImGui::Render();
    ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
    ui_text_active = open && io.WantTextInput;
    ui_nav_busy = open && (io.WantTextInput || ImGui::IsAnyItemActive() ||
                           ImGui::IsPopupOpen("", ImGuiPopupFlags_AnyPopupId | ImGuiPopupFlags_AnyPopupLevel));
}
