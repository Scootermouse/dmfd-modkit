// Screen Shake: a strength slider for the camera shake (0% = none).
//
// Every shake in the game (player moves, bosses, enemy shots, quakes, events) goes through three
// setters on the camera task cTaskCamera (app +178h): 0xDFF7F0 (x), 0xDFF860 (y), 0xDFF8D0 (both),
// which store an amplitude (+170h/+174h), a length in frames (+17Ch/+180h) and restart a timer
// (+188h/+18Ch). Once a frame the camera's task (0xDFFDC9..0xDFFEC3) turns them into an offset
// {x, y, 0} that fades out over the length, and hands it to 0xBC6810 (the view matrix: translate
// by offset - camera center, zoom, rotate) at 0xDFFF9E. 0xBC6810 has ten other callers (with no
// shake in them), so the hook below only scales the vector when it comes from that one call.
// The shake never leaves this PC: it moves only the picture, not the camera center (+194h) that
// the game's on-screen tests use.
#include "../common/modbase.h"
#include <cstdio>
#include <intrin.h>
#include "imgui.h"

const char MOD_NAME_STR[] = "Screen Shake";
const char MOD_VERSION_STR[] = "0.1";

static const uint32_t VIEW_SET = 0xBC6810;     // thiscall(camera, const float* offset), ret 4
static const uint32_t SHAKE_CALL = 0xDFFF98;   // lea eax,[ebp-1Ch]; mov ecx,edi; push eax; call VIEW_SET
static const uint32_t SHAKE_RET = 0xDFFFA3;    // return address of that call

static volatile LONG g_percent = 100;          // 0..100
static char g_path[MAX_PATH];
static uintptr_t g_shakeRet;

using ViewSetFn = void(__thiscall*)(void* cam, const float* offset);
static ViewSetFn o_viewSet;

static void __fastcall h_viewSet(void* cam, void*, const float* offset)
{
    LONG pct = g_percent;
    if (pct != 100 && (uintptr_t)_ReturnAddress() == g_shakeRet) {
        float f = pct / 100.0f;
        float v[3] = {offset[0] * f, offset[1] * f, offset[2]};
        o_viewSet(cam, v);
        return;
    }
    o_viewSet(cam, offset);
}

static bool Hook()
{
    if (!CodeAt(VIEW_SET, "558bec83e4f883ec54")) return false;
    if (!CodeAt(SHAKE_CALL, "8d45e48bcf50e8")) return false;
    g_shakeRet = G(SHAKE_RET);
    bool ok = HookAt(VIEW_SET, h_viewSet, (void**)&o_viewSet);
    Log(ok ? "screen shake hook installed (strength %ld%%)" : "screen shake hook failed", g_percent);
    return true;
}

static DWORD WINAPI WaitThread(LPVOID)
{
    // the code wasn't ready at the game's first step: wait for it (up to a minute)
    for (int i = 0; i < 1200; i++) {
        if (Hook()) return 0;
        Sleep(50);
    }
    Log("game code not as expected; Screen Shake is off");
    return 0;
}

static void Save()
{
    char v[16];
    sprintf_s(v, "%ld", g_percent);
    WritePrivateProfileStringA("screenshake", "strength", v, g_path);
}

static void DrawPage()
{
    int pct = g_percent;
    if (ImGui::SliderInt("Screen shake strength", &pct, 0, 100, "%d%%", ImGuiSliderFlags_AlwaysClamp)) {
        g_percent = pct;
        Save();
    }
    if (ImGui::IsItemDeactivatedAfterEdit()) Log("screen shake strength %ld%%", g_percent);
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("How far the screen shakes: 100%% is the game as it is, 0%% no shake at all.\n"
                          "Ctrl+click to type a number.\n"
                          "The game's own Screen Shake option (Player Only / All Party Members)\n"
                          "still decides whose moves shake the screen.");
    if (g_percent != 100 && ImGui::SmallButton("Back to 100%")) {
        g_percent = 100;
        Save();
        Log("screen shake strength 100%%");
    }
    ImGui::TextDisabled("Only your own screen. Saved to mods\\ScreenShake\\screenshake.ini.");
}

void ModMain()
{
    sprintf_s(g_path, "%s\\screenshake.ini", ModDir());
    int pct = GetPrivateProfileIntA("screenshake", "strength", 100, g_path);
    g_percent = pct < 0 ? 0 : pct > 100 ? 100 : pct;
    AddMenuTab("Settings", DrawPage);
}

void ModGameReady()
{
    if (!Hook()) CreateThread(nullptr, 0, WaitThread, nullptr, 0, nullptr);
}
