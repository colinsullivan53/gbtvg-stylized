// ui_netplay.cpp: the online co-op lobby before boot and the connection indicator in the game (Dear ImGui)
// SPDX-License-Identifier: GPL-3.0-or-later
#include <ctype.h>
#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define IMGUI_DEFINE_MATH_OPERATORS
#include "imgui.h"
#include "mp_session.h"
#include "ui.h"

extern "C" int ui_netplay_wanted(void)
{
    if (mp_session_lobby_open()) return 1;
    return mp_local_player() >= 0;
}

static const char *state_text(int s)
{
    static const char *const t[] = { "Not connected", "Waiting for players", "Joining", "Connecting", "In the lobby",
                                     "Playing", "A player left", "Out of sync", "Connection failed" };
    return s >= 0 && s <= MS_FAILED ? t[s] : "";
}

static ImU32 ping_col(int ms)
{
    return ImGui::GetColorU32(ms < 0 ? ui_col_muted : ms <= 100 ? ui_col_good : ms <= 180 ? ui_col_accent : ui_col_warn);
}

// The session messages start in lower case; the lobby shows them as a sentence.
static void sentence(const char *in, char *out, size_t n)
{
    snprintf(out, n, "%s", in);
    if (out[0]) out[0] = (char)toupper((unsigned char)out[0]);
}

static bool big_button(const char *label, float w, bool accent)
{
    if (accent) {
        ImGui::PushStyleColor(ImGuiCol_Button, ui_col_accent);
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(1.00f, 0.60f, 0.25f, 1));
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.08f, 0.06f, 0.04f, 1));
    }
    ImGui::PushFont(ui_font_bold);
    ImVec2 fp = ImGui::GetStyle().FramePadding;
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(fp.x * 1.5f, fp.y * 1.5f));
    bool r = ImGui::Button(label, ImVec2(w, 0));
    ImGui::PopStyleVar();
    ImGui::PopFont();
    if (accent) ImGui::PopStyleColor(3);
    return r;
}

static float big_button_h(void)
{
    return ui_font_bold->FontSize + ImGui::GetStyle().FramePadding.y * 3.0f;
}

// A pill: tinted fill, text in the tint, an optional dot in front.
static void pill(const char *t, ImU32 col, bool dot)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    ImFont *f = ui_font_head;
    float fs = f->FontSize * 0.95f, h = ImGui::GetFrameHeight();
    ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, t), pad(fs * 0.7f, fs * 0.25f);
    float dw = dot ? fs * 0.8f : 0;
    ImVec2 p = ImGui::GetCursorScreenPos();
    p.y += (h - ts.y - 2 * pad.y) * 0.5f;
    ImVec4 c = ImGui::ColorConvertU32ToFloat4(col);
    ImVec2 q = p + ImVec2(ts.x + dw + 2 * pad.x, ts.y + 2 * pad.y);
    dl->AddRectFilled(p, q, ImGui::GetColorU32(ImVec4(c.x, c.y, c.z, 0.15f)), q.y - p.y);
    if (dot) dl->AddCircleFilled(ImVec2(p.x + pad.x + fs * 0.25f, (p.y + q.y) * 0.5f), fs * 0.22f, col);
    dl->AddText(f, fs, ImVec2(p.x + pad.x + dw, p.y + pad.y), col, t);
    ImGui::Dummy(ImVec2(q.x - p.x, h));
}

static float pill_w(const char *t, bool dot)
{
    float fs = ui_font_head->FontSize * 0.95f;
    return ui_font_head->CalcTextSizeA(fs, FLT_MAX, 0, t).x + (dot ? fs * 0.8f : 0) + fs * 1.4f;
}

static void card_begin(const char *id, ImVec2 size)
{
    ImGui::PushStyleColor(ImGuiCol_ChildBg, ImVec4(1, 1, 1, 0.035f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImGui::GetStyle().WindowPadding * 0.75f);
    ImGui::BeginChild(id, size, ImGuiChildFlags_AlwaysUseWindowPadding | ImGuiChildFlags_NavFlattened,
                      ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_NoScrollWithMouse);
}

static void card_end(void)
{
    ImGui::EndChild();
    ImGui::PopStyleVar();
    ImGui::PopStyleColor();
}

static void lobby(float W, float H, float k)
{
    static char port[8] = "27015", addr[64], name[32];
    static int init;
    mp_session_status s;
    mp_session_get(&s);
    if (!init) {
        init = 1;
        snprintf(name, sizeof name, "%s", s.name);
        char rec[1][64];
        if (mp_session_recent(rec, 1)) snprintf(addr, sizeof addr, "%s", rec[0]);
    }
    ImGui::SetNextWindowPos(ImVec2(W * 0.5f, H * 0.5f), ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(820 * k, 600 * k), ImGuiCond_Always);
    ImGui::Begin("Online co-op", 0, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoMove |
                                        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoSavedSettings);
    const ImGuiStyle &st = ImGui::GetStyle();
    float fs = ImGui::GetFontSize(), full = ImGui::GetContentRegionAvail().x;
    int idle = s.state == MS_OFF || s.state == MS_FAILED;
    int in_lobby = s.state >= MS_HOSTING && s.state <= MS_LOBBY;

    float y0 = ImGui::GetCursorPosY();
    ui_title("Online co-op", fs * 1.8f, ImGui::GetColorU32(ImGuiCol_Text));
    float y1 = ImGui::GetCursorPosY();
    if (s.rtt_ms >= 0 && s.state >= MS_SYNC) {
        char b[32];
        snprintf(b, sizeof b, "%d ms", s.rtt_ms);
        ImGui::SetCursorPos(ImVec2(ImGui::GetCursorPosX() + full - pill_w(b, true), y0 + (y1 - y0 - ImGui::GetFrameHeight()) * 0.5f));
        pill(b, ping_col(s.rtt_ms), true);
        ImGui::SetCursorPosY(y1);
    }
    ImGui::Spacing();

    float bottom = big_button_h() + st.ItemSpacing.y + st.WindowPadding.y * 0.25f;
    ImGui::BeginChild("body", ImVec2(0, -bottom), ImGuiChildFlags_NavFlattened);
    if (idle) {
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Your name");
        ImGui::SameLine(fs * 7);
        ImGui::SetNextItemWidth(fs * 16);
        if (ImGui::InputText("##name", name, sizeof name)) mp_session_set_name(name);
        if (s.state == MS_FAILED && s.msg[0]) {
            char m[200];
            sentence(s.msg, m, sizeof m);
            ImGui::Spacing();
            ImGui::PushStyleColor(ImGuiCol_Text, ui_col_warn);
            ImGui::TextWrapped("%s", m);
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        ImGui::Spacing();
        float gap = st.ItemSpacing.x * 1.5f, cw = (full - gap) * 0.5f, ch = ImGui::GetContentRegionAvail().y;
        float bw = cw - st.WindowPadding.x * 1.5f;

        card_begin("host", ImVec2(cw, ch));
        ImGui::PushFont(ui_font_big);
        ImGui::TextUnformatted("Host a game");
        ImGui::PopFont();
        ImGui::TextDisabled("Friends join you.");
        ImGui::Spacing();
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("Port");
        ImGui::SameLine(fs * 5);
        ImGui::SetNextItemWidth(fs * 5);
        ImGui::InputText("##port", port, sizeof port, ImGuiInputTextFlags_CharsDecimal);
        ImGui::TextDisabled("Up to %d players.", s.max_players);
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() - st.WindowPadding.y - big_button_h());
        if (big_button("Host", bw, true)) mp_session_host(atoi(port) > 0 ? atoi(port) : MP_DEFAULT_PORT);
        ImGui::SetItemDefaultFocus();
        card_end();

        ImGui::SameLine(0, gap);
        card_begin("join", ImVec2(cw, ch));
        ImGui::PushFont(ui_font_big);
        ImGui::TextUnformatted("Join a game");
        ImGui::PopFont();
        ImGui::TextDisabled("Use your friend's address.");
        ImGui::Spacing();
        ImGui::SetNextItemWidth(bw);
        ImGui::InputTextWithHint("##addr", "IP or IP:port", addr, sizeof addr);
        char rec[6][64];
        int nrec = mp_session_recent(rec, 6);
        if (nrec) {
            ImGui::Spacing();
            ImGui::TextDisabled("Recent");
            ImGui::PushStyleVar(ImGuiStyleVar_FrameRounding, fs);
            ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(fs * 0.7f, fs * 0.25f));
            float x0 = ImGui::GetCursorPosX(), xr = x0 + bw;
            for (int i = 0; i < nrec; i++) {
                float w = ImGui::CalcTextSize(rec[i]).x + fs * 1.4f;
                if (i && ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + st.ItemSpacing.x * 0.6f + w <= xr) ImGui::SameLine(0, st.ItemSpacing.x * 0.6f);
                ImGui::PushID(i);
                bool on = !strcmp(rec[i], addr);
                if (on) ImGui::PushStyleColor(ImGuiCol_Text, ui_col_accent);
                if (ImGui::Button(rec[i])) snprintf(addr, sizeof addr, "%.63s", rec[i]);
                if (on) ImGui::PopStyleColor();
                ImGui::PopID();
            }
            ImGui::PopStyleVar(2);
        }
        ImGui::SetCursorPosY(ImGui::GetWindowHeight() - st.WindowPadding.y - big_button_h());
        ImGui::BeginDisabled(!addr[0]);
        if (big_button("Join", bw, true) && addr[0]) mp_session_join(addr);
        ImGui::EndDisabled();
        card_end();
    } else {
        char head[96] = "", sub[160] = "";
        if (s.state == MS_HOSTING) {
            snprintf(head, sizeof head, "%s", s.players > 1 ? "Players are joining" : "Waiting for a friend to join");
            snprintf(sub, sizeof sub, "Friends join your IP address on port %s.", port);
            if (strstr(s.msg, "could not join")) sentence(s.msg, sub, sizeof sub);
        } else if (s.state == MS_JOINING) {
            snprintf(head, sizeof head, "Joining %.60s", addr);
            snprintf(sub, sizeof sub, "Waiting for the host to answer.");
        } else if (s.state == MS_SYNC) {
            snprintf(head, sizeof head, "%s", s.player == 0 ? "A friend is joining" : "Getting the host's settings and saves");
        } else if (s.state == MS_LOBBY && s.player != 0) {
            snprintf(head, sizeof head, "Connected to %.31s", s.peer_name[0] ? s.peer_name : "the host");
            snprintf(sub, sizeof sub, "The host starts the game.");
        } else if (s.state == MS_LOBBY) {
            snprintf(head, sizeof head, "%s", s.ready_peer ? "Everyone is ready" : "Waiting for everyone to get ready");
            snprintf(sub, sizeof sub, "%s", s.ready_local ? "Start when you like." : "Get ready, then start.");
        } else {
            snprintf(head, sizeof head, "%s", state_text(s.state));
            if (s.msg[0]) sentence(s.msg, sub, sizeof sub);
        }
        ImGui::PushFont(ui_font_big);
        ImGui::TextUnformatted(head);
        ImGui::PopFont();
        if (sub[0]) ImGui::TextDisabled("%s", sub);
        if (s.state == MS_SYNC && s.files_total) {
            char b[48];
            snprintf(b, sizeof b, "Saves %d of %d", s.files_done, s.files_total);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ui_col_accent);
            ImGui::ProgressBar((float)s.files_done / s.files_total, ImVec2(full * 0.6f, 0), b);
            ImGui::PopStyleColor();
        }
        ImGui::Spacing();
        ImGui::Spacing();

        if (s.players > 0 && in_lobby) {
            static const char *const rk[] = { "Host picks", "Male", "Female" };
            int slots = s.max_players > s.players ? s.max_players : s.players;
            if (slots > MP_MAX_PLAYERS) slots = MP_MAX_PLAYERS;
            ImGui::PushStyleVar(ImGuiStyleVar_CellPadding, ImVec2(st.CellPadding.x * 1.4f, st.CellPadding.y * 1.6f));
            if (ImGui::BeginTable("players", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_PadOuterX)) {
                ImGui::TableSetupColumn("##p", ImGuiTableColumnFlags_WidthFixed, fs * 2.2f);
                ImGui::TableSetupColumn("Player", ImGuiTableColumnFlags_WidthStretch, 2.0f);
                ImGui::TableSetupColumn("Rookie", ImGuiTableColumnFlags_WidthStretch, 1.0f);
                ImGui::TableSetupColumn("##ready", ImGuiTableColumnFlags_WidthFixed, pill_w("Not ready", true));
                ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
                ImGui::TableHeadersRow();
                ImGui::PopStyleColor();
                for (int i = 0; i < slots; i++) {
                    ImGui::TableNextRow(0, ImGui::GetFrameHeight());
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextDisabled("P%d", i + 1);
                    ImGui::TableNextColumn();
                    if (i >= s.players) {
                        ImGui::AlignTextToFramePadding();
                        ImGui::TextDisabled("Open");
                        continue;
                    }
                    ImGui::AlignTextToFramePadding();
                    ImGui::TextUnformatted(s.names[i][0] ? s.names[i] : "Player");
                    if (i == s.player) { ImGui::SameLine(); ImGui::TextDisabled("(you)"); }
                    if (i == 0) { ImGui::SameLine(); pill("Host", ImGui::GetColorU32(ui_col_accent), false); }
                    ImGui::TableNextColumn();
                    ImGui::AlignTextToFramePadding();
                    int c = s.slot_char[i] >= 0 && s.slot_char[i] <= 2 ? s.slot_char[i] : 0;
                    ImGui::TextUnformatted(c ? rk[c] : "Auto");
                    ImGui::TableNextColumn();
                    if (s.slot_ready[i]) pill("Ready", ImGui::GetColorU32(ui_col_good), true);
                    else pill("Not ready", ImGui::GetColorU32(ui_col_muted), true);
                }
                ImGui::EndTable();
            }
            ImGui::PopStyleVar();
        }
        if (in_lobby) {
            static int pick = -1;
            static const char *const rk[] = { "Host picks", "Male", "Female" };
            if (pick < 0) pick = s.player >= 0 && s.player < MP_MAX_PLAYERS ? s.slot_char[s.player] : 0;
            ImGui::Spacing();
            ImGui::AlignTextToFramePadding();
            ImGui::TextDisabled("Your rookie");
            ImGui::SameLine(fs * 7);
            ImGui::SetNextItemWidth(fs * 10);
            if (ImGui::Combo("##rookie", &pick, rk, 3)) mp_session_set_character(pick);
        }
    }
    ImGui::EndChild();

    float bw = fs * 9;
    float yb = ImGui::GetCursorPosY() + (big_button_h() - ImGui::GetFrameHeight()) * 0.5f, x0 = ImGui::GetCursorPosX();
    float y = ImGui::GetCursorPosY();
    ImGui::SetCursorPosY(yb);
    if (!idle) {
        if (ImGui::Button("Leave")) mp_session_leave();
        ImGui::SameLine();
    }
    if (ImGui::Button("Play alone")) mp_session_solo();
    // the nav cursor jumps to Ready when the lobby opens, so a pad or the keyboard can confirm at once
    static int last_state = -1;
    bool enter = s.state == MS_LOBBY && last_state != MS_LOBBY;
    last_state = s.state;
    if (s.state == MS_LOBBY) {
        int host = s.player == 0;
        ImGui::SetCursorPos(ImVec2(x0 + full - bw * (host ? 2 : 1) - (host ? st.ItemSpacing.x : 0), y));
        if (enter) { ImGui::SetKeyboardFocusHere(); ImGui::SetNavCursorVisible(true); }
        if (big_button(s.ready_local ? "Not ready" : "Ready", bw, !s.ready_local)) mp_session_set_ready(!s.ready_local);
        if (host) {
            ImGui::SameLine();
            ImGui::BeginDisabled(!(s.ready_local && s.ready_peer));
            if (big_button("Start", bw, true)) mp_session_start();
            ImGui::EndDisabled();
        }
    }
    ImGui::End();
}

// Top right: player, name and ping. In the middle: the waiting and the stop messages.
static void indicator(float W, float H, float k)
{
    mp_session_status s;
    mp_session_get(&s);
    ImDrawList *dl = ImGui::GetForegroundDrawList();
    ImFont *f = ui_font_bold;
    char b[160];
    if (s.state == MS_RUNNING) snprintf(b, sizeof b, "P%d   %s   %d ms", s.player + 1, s.peer_name, s.rtt_ms);
    else snprintf(b, sizeof b, "P%d   %s", s.player + 1, state_text(s.state));
    float fs = f->FontSize;
    ImVec2 ts = f->CalcTextSizeA(fs, FLT_MAX, 0, b), pad(12 * k, 6 * k);
    float dot = fs * 0.8f;
    ImVec2 q(W - 14 * k, 14 * k + ts.y + 2 * pad.y), p(q.x - ts.x - dot - 2 * pad.x, 14 * k);
    dl->AddRectFilled(p, q, IM_COL32(16, 17, 20, 200), (q.y - p.y) * 0.5f);
    ImU32 c = s.state == MS_RUNNING ? ping_col(s.rtt_ms) : ImGui::GetColorU32(ui_col_warn);
    dl->AddCircleFilled(ImVec2(p.x + pad.x + fs * 0.25f, (p.y + q.y) * 0.5f), fs * 0.22f, c);
    dl->AddText(f, fs, ImVec2(p.x + pad.x + dot, p.y + pad.y), IM_COL32(235, 232, 227, 255), b);
    const char *big = 0;
    if (s.state == MS_RUNNING && s.stall_ms > 500) big = "Waiting for the other players";
    else if (s.state == MS_DESYNC) big = s.msg;
    if (big) {
        ImFont *bf = ui_font_big;
        float bs = bf->FontSize, wrap = W * 0.6f;
        ImVec2 sz = bf->CalcTextSizeA(bs, FLT_MAX, wrap, big);
        ImVec2 a((W - sz.x) * 0.5f, (H - sz.y) * 0.5f);
        dl->AddRectFilled(ImVec2(a.x - 28 * k, a.y - 18 * k), ImVec2(a.x + sz.x + 28 * k, a.y + sz.y + 18 * k), IM_COL32(16, 17, 20, 225), 12 * k);
        dl->AddText(bf, bs, a, IM_COL32(245, 242, 238, 255), big, 0, wrap);
    }
}

// Called by ui_render between ImGui::NewFrame and ImGui::Render.
extern "C" void ui_netplay_draw(float W, float H, float k)
{
    if (mp_session_lobby_open()) lobby(W, H, k);
    else if (mp_local_player() >= 0) indicator(W, H, k);
}
