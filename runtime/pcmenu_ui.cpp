/* The runtime's own windows (pcmenu.c) with Dear ImGui (third_party/imgui, MIT), drawn into BGRA pixels on the CPU: the
 * renderer copies them over the picture (nvn_vk_pcmenu.c), so no graphics API is involved here. ImGui is compiled as a
 * part of this file. */
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "pcmenu_ui.h"
#ifndef IM_ASSERT
#define IM_ASSERT(e) ((void)(e))                   /* a mistake in a menu does not end the game */
#endif
#define IMGUI_DISABLE_DEMO_WINDOWS
#define IMGUI_DISABLE_DEBUG_TOOLS
#define IMGUI_DISABLE_WIN32_FUNCTIONS
#define IMGUI_DISABLE_OBSOLETE_FUNCTIONS
#include "third_party/imgui/imgui.cpp"
#include "third_party/imgui/imgui_draw.cpp"
#include "third_party/imgui/imgui_tables.cpp"
#include "third_party/imgui/imgui_widgets.cpp"

static float g_s;
static uint64_t g_hash;
static bool g_row;                                 /* a row's id is on the stack */

/* ---- the pixels ---- */
typedef struct { uint8_t *px; int w, h; } Target;
static float coverage(const ImTextureData *t, float u, float v) {      /* the atlas (one byte a texel), bilinear */
    float x = u * t->Width - 0.5f, y = v * t->Height - 0.5f;
    int x0 = (int)ImFloor(x), y0 = (int)ImFloor(y);
    float fx = x - x0, fy = y - y0;
    auto at = [t](int i, int j) { return (float)t->Pixels[ImClamp(j, 0, t->Height - 1) * t->Width + ImClamp(i, 0, t->Width - 1)]; };
    return ImLerp(ImLerp(at(x0, y0), at(x0 + 1, y0), fx), ImLerp(at(x0, y0 + 1), at(x0 + 1, y0 + 1), fx), fy) / 255;
}
/* one triangle, its corners on 1/256 of a pixel: two that share an edge neither overlap nor leave a gap on it */
static void triangle(const Target *t, const ImVec4 &clip, const ImTextureData *tex, const ImDrawVert *a, const ImDrawVert *b, const ImDrawVert *c) {
    typedef long long I;
    auto fix = [](float f) { return (I)ImFloor(f * 256 + 0.5f); };
    I ax = fix(a->pos.x), ay = fix(a->pos.y), bx = fix(b->pos.x), by = fix(b->pos.y), cx = fix(c->pos.x), cy = fix(c->pos.y);
    I area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
    if (!area) return;
    if (area < 0) { ImSwap(b, c); ImSwap(bx, cx); ImSwap(by, cy); area = -area; }
    int x0 = ImMax((int)(ImMin(ax, ImMin(bx, cx)) >> 8), ImMax(0, (int)clip.x)), x1 = ImMin((int)(ImMax(ax, ImMax(bx, cx)) >> 8) + 1, ImMin(t->w, (int)clip.z));
    int y0 = ImMax((int)(ImMin(ay, ImMin(by, cy)) >> 8), ImMax(0, (int)clip.y)), y1 = ImMin((int)(ImMax(ay, ImMax(by, cy)) >> 8) + 1, ImMin(t->h, (int)clip.w));
    if (x0 >= x1 || y0 >= y1) return;
    I px = ((I)x0 << 8) + 128, py = ((I)y0 << 8) + 128;
    auto edge = [&](I ux, I uy, I vx, I vy) { I dx = vx - ux, dy = vy - uy; return dx * (py - uy) - dy * (px - ux) - (dy < 0 || (dy == 0 && dx > 0) ? 0 : 1); };      /* the top and left edges own their pixels */
    I ea = edge(bx, by, cx, cy), eb = edge(cx, cy, ax, ay), ec = edge(ax, ay, bx, by);
    I ax_ = (by - cy) << 8, ay_ = (cx - bx) << 8, bx_ = (cy - ay) << 8, by_ = (ax - cx) << 8, cx_ = (ay - by) << 8, cy_ = (bx - ax) << 8;      /* a pixel right, a pixel down */
    bool one_uv = a->uv.x == b->uv.x && a->uv.y == b->uv.y && a->uv.x == c->uv.x && a->uv.y == c->uv.y, one_col = a->col == b->col && a->col == c->col;
    float cov = one_uv ? coverage(tex, a->uv.x, a->uv.y) : 0, inv = 1.0f / (float)area;
    ImVec4 ca = ImGui::ColorConvertU32ToFloat4(a->col), cb = ImGui::ColorConvertU32ToFloat4(b->col), cc = ImGui::ColorConvertU32ToFloat4(c->col);
    bool flat = one_uv && one_col && cov * ca.w > 0.998f;      /* most of a window: one opaque colour */
    uint32_t fill = 0xff000000u | (a->col & 255) << 16 | (a->col & 0xff00) | (a->col >> 16 & 255);
    for (int y = y0; y < y1; y++, ea += ay_, eb += by_, ec += cy_) {
        I wa = ea, wb = eb, wc = ec;
        uint8_t *p = t->px + ((size_t)y * t->w + x0) * 4;
        for (int x = x0; x < x1; x++, p += 4, wa += ax_, wb += bx_, wc += cx_) {
            if ((wa | wb | wc) < 0) continue;
            if (flat) { memcpy(p, &fill, 4); continue; }
            float fa = wa * inv, fb = wb * inv, fc = 1 - fa - fb;
            float k = one_uv ? cov : coverage(tex, a->uv.x * fa + b->uv.x * fb + c->uv.x * fc, a->uv.y * fa + b->uv.y * fb + c->uv.y * fc);
            ImVec4 col = one_col ? ca : ImVec4(ca.x * fa + cb.x * fb + cc.x * fc, ca.y * fa + cb.y * fb + cc.y * fc, ca.z * fa + cb.z * fb + cc.z * fc, ca.w * fa + cb.w * fb + cc.w * fc);
            k *= col.w;
            p[0] = (uint8_t)(p[0] + (col.z * 255 - p[0]) * k + 0.5f); p[1] = (uint8_t)(p[1] + (col.y * 255 - p[1]) * k + 0.5f); p[2] = (uint8_t)(p[2] + (col.x * 255 - p[2]) * k + 0.5f);
        }
    }
}
static uint64_t mix(uint64_t h, const void *p, size_t n) {
    const uint8_t *b = (const uint8_t *)p;
    for (; n >= 4; n -= 4, b += 4) { uint32_t v; memcpy(&v, b, 4); h = (h ^ v) * 0x100000001b3ull; }
    for (; n; n--) h = (h ^ *b++) * 0x100000001b3ull;
    return h;
}

/* ---- a frame ---- */
void ui_begin(int w, int h, float s, const UiInput *in) {
    if (!ImGui::GetCurrentContext()) {
        ImGui::CreateContext();
        ImGuiIO &io = ImGui::GetIO();
        io.IniFilename = io.LogFilename = nullptr;
        io.BackendFlags |= ImGuiBackendFlags_RendererHasTextures | ImGuiBackendFlags_HasGamepad;
        io.ConfigFlags |= ImGuiConfigFlags_NavEnableGamepad;      /* the keyboard too: pcmenu.c turns its keys into these */
        io.Fonts->TexDesiredFormat = ImTextureFormat_Alpha8;
        io.Fonts->AddFontDefaultVector();
    }
    ImGuiIO &io = ImGui::GetIO();
    if (g_s != s) {
        g_s = s;
        ImGuiStyle st;
        ImGui::StyleColorsDark(&st);
        st.FontSizeBase = 16;
        st.ScaleAllSizes(s);
        st.FontScaleMain = s;
        st.WindowBorderSize = 0;
        ImGui::GetStyle() = st;
    }
    static double last;
    LARGE_INTEGER q, f;
    QueryPerformanceCounter(&q); QueryPerformanceFrequency(&f);
    double now = (double)q.QuadPart / (double)f.QuadPart;
    io.DeltaTime = ImClamp((float)(now - last), 0.001f, 0.1f);
    last = now;
    io.DisplaySize = ImVec2((float)w, (float)h);
    static const UiInput none = {-1, -1};
    if (!in) in = &none;
    if (in->mx < 0) io.AddMousePosEvent(-FLT_MAX, -FLT_MAX); else io.AddMousePosEvent((float)in->mx, (float)in->my);
    io.AddMouseButtonEvent(0, in->click != 0);
    if (in->wheel) io.AddMouseWheelEvent(0, (float)in->wheel);
    const struct { ImGuiKey key; int down; } keys[] = {{ImGuiKey_GamepadDpadUp, in->up}, {ImGuiKey_GamepadDpadDown, in->down}, {ImGuiKey_GamepadDpadLeft, in->left},
                                                       {ImGuiKey_GamepadDpadRight, in->right}, {ImGuiKey_GamepadFaceDown, in->ok}, {ImGuiKey_GamepadFaceRight, in->back}};
    for (auto &k : keys) io.AddKeyEvent(k.key, k.down != 0);
    ImGui::NewFrame();
}
int ui_end(uint8_t *px, int w, int h) {
    ImGui::Render();
    ImDrawData *d = ImGui::GetDrawData();
    for (ImTextureData *t : *d->Textures) {        /* its pixels are read where they are */
        if (t->Status == ImTextureStatus_WantDestroy) { t->SetTexID(ImTextureID_Invalid); t->SetStatus(ImTextureStatus_Destroyed); }
        else if (t->Status != ImTextureStatus_OK && t->Status != ImTextureStatus_Destroyed) { t->SetTexID(1); t->SetStatus(ImTextureStatus_OK); }
    }
    uint64_t hash = 0xcbf29ce484222325ull ^ (uint64_t)w << 32 ^ (uint64_t)h;
    for (ImDrawList *l : d->CmdLists) {
        hash = mix(hash, l->VtxBuffer.Data, l->VtxBuffer.size_in_bytes());
        hash = mix(hash, l->IdxBuffer.Data, l->IdxBuffer.size_in_bytes());
        for (const ImDrawCmd &c : l->CmdBuffer) hash = mix(hash, &c.ClipRect, sizeof c.ClipRect);
    }
    if (hash == g_hash || !px) return 0;
    g_hash = hash;
    Target t = {px, w, h};
    for (size_t i = 0; i < (size_t)w * h; i++) { px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = 0; px[i * 4 + 3] = 255; }
    for (ImDrawList *l : d->CmdLists)
        for (const ImDrawCmd &c : l->CmdBuffer) {
            const ImDrawVert *v = l->VtxBuffer.Data + c.VtxOffset;
            const ImDrawIdx *ix = l->IdxBuffer.Data + c.IdxOffset;
            for (unsigned i = 0; i + 2 < c.ElemCount; i += 3) triangle(&t, c.ClipRect, c.TexRef._TexData, v + ix[i], v + ix[i + 1], v + ix[i + 2]);
        }
    return 1;
}

/* ---- an overlay ---- */
static ImU32 colour(uint32_t rgb) { return IM_COL32(rgb >> 16 & 255, rgb >> 8 & 255, rgb & 255, 255); }
float ui_text_w(const char *t, float px) { return ImGui::GetFont()->CalcTextSizeA(px, FLT_MAX, 0, t).x; }
float ui_text(float x, float y, const char *t, float px, uint32_t rgb) {
    ImGui::GetBackgroundDrawList()->AddText(ImGui::GetFont(), px, ImVec2(ImFloor(x), ImFloor(y)), colour(rgb), t);
    return x + ui_text_w(t, px);
}
void ui_rect(float x, float y, float w, float h, uint32_t rgb) { ImGui::GetBackgroundDrawList()->AddRectFilled(ImVec2(x, y), ImVec2(x + w, y + h), colour(rgb)); }

/* ---- the menu ---- */
int ui_popup(void) { return ImGui::GetCurrentContext() && GImGui->OpenPopupStack.Size > 0; }
int ui_menu(const char *title) {
    bool open = true;
    ImGui::SetNextWindowPos(ImVec2(0, 0));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::SetNextWindowBgAlpha(1);
    ImGui::Begin(title, &open, ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings);
    return open;
}
int ui_tabs(const char *const *names, int n, int page, int go, int off) {
    if (ImGui::BeginTabBar("pages")) {
        for (int i = 0; i < n; i++) {
            ImGui::BeginDisabled(off >> i & 1);
            if (ImGui::BeginTabItem(names[i], nullptr, go && i == page ? ImGuiTabItemFlags_SetSelected : 0)) { if (!go && !(off >> i & 1)) page = i; ImGui::EndTabItem(); }
            ImGui::EndDisabled();
        }
        ImGui::EndTabBar();
    }
    return page;
}
void ui_rows(float foot_lines) {
    ImGui::BeginChild("rows", ImVec2(0, -foot_lines * ImGui::GetTextLineHeightWithSpacing()), ImGuiChildFlags_NavFlattened);
}
void ui_row(int id, const char *label, int mark, int focus) {
    if (g_row) ImGui::PopID();
    ImGui::PushID(id); g_row = true;
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(label);
    if (mark) { ImGui::SameLine(); ImGui::TextColored(ImVec4(1, 0.85f, 0.35f, 1), "*"); }
    ImGui::SameLine(ImGui::GetContentRegionAvail().x * 0.45f);
    if (focus) ImGui::SetKeyboardFocusHere();
}
int ui_combo(const char *shown, const char *const *names, int n, int cur, int locked) {
    int pick = -1;
    ImGui::BeginDisabled(locked != 0);
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##v", shown)) {
        for (int i = 0; i < n; i++) {
            if (ImGui::Selectable(names[i], i == cur)) pick = i;
            if (i == cur) ImGui::SetItemDefaultFocus();
        }
        ImGui::EndCombo();
    }
    ImGui::EndDisabled();
    return pick;
}
int ui_button(const char *t, int k, int of, int lit) {
    if (k) ImGui::SameLine();
    ImGui::PushID(k);
    float w = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * (of - k - 1)) / (of - k);
    if (lit) ImGui::PushStyleColor(ImGuiCol_Button, ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive));
    char id[96];
    ImFormatString(id, sizeof id, "%s###b", t);    /* its words change, it stays the same button */
    int hit = ImGui::Button(id, ImVec2(w, 0));
    if (lit) ImGui::PopStyleColor();
    ImGui::PopID();
    return hit;
}
int ui_hot(void) { return GImGui->NavHighlightItemUnderNav ? ImGui::IsItemFocused() : ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled); }      /* whichever moved last, the keys or the mouse */
void ui_foot(const char *state, const char *help) {
    if (g_row) { ImGui::PopID(); g_row = false; }
    ImGui::EndChild();
    ImGui::Separator();
    ImGui::TextColored(ImVec4(1, 0.85f, 0.35f, 1), "%s", state);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("%s", help);
    ImGui::PopStyleColor();
    ImGui::End();
}
