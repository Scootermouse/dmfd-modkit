// Stat Cap: players' stats can go up to 999 instead of 300.
//
// The game adds up base, equipment and buffs, then limits each stat to 1..300 in two places:
// cHitStatusPC (0xCBF500, players) and cHitStatusChara (0xCBF940, enemies and the rest). Only the
// players' one is changed: `cmp ecx,300; mov eax,300; cmovg ecx,eax` at 0xCBF5C9.
// 999 is fixed, not a setting: the whole room has to agree (online=same only compares the mod and
// its version), and the in-quest status display (0xCD0680) has three digits per stat.
// The formulas that read stats all limit their own result.
#include "../common/modbase.h"
#include <cstring>
#include "imgui.h"

const char MOD_NAME_STR[] = "Stat Cap";
const char MOD_VERSION_STR[] = "0.1";

static const uint32_t CLAMP = 0xCBF5C9;
static const uint32_t CMP_VALUE = CLAMP + 2, MOV_VALUE = CLAMP + 7;
static const uint32_t CAP = 999;
static bool g_on;

static bool Put(uint32_t va, uint32_t value)
{
    void* at = (void*)G(va);
    DWORD old;
    if (!VirtualProtect(at, 4, PAGE_EXECUTE_READWRITE, &old)) return false;
    memcpy(at, &value, 4);
    VirtualProtect(at, 4, old, &old);
    FlushInstructionCache(GetCurrentProcess(), at, 4);
    return true;
}

static bool Patch()
{
    if (!CodeAt(CLAMP, "81f92c010000b82c0100000f4fc8")) return false;
    // the compare first: between the two, a stat over 300 is only left as it is
    g_on = Put(CMP_VALUE, CAP) && Put(MOV_VALUE, CAP);
    Log(g_on ? "stat cap is now %u" : "stat cap could not be changed", CAP);
    return true;
}

static DWORD WINAPI WaitThread(LPVOID)
{
    // the code wasn't ready at the game's first step: wait for it (up to a minute)
    for (int i = 0; i < 1200; i++) {
        if (Patch()) return 0;
        Sleep(50);
    }
    Log("game code not as expected; Stat Cap is off");
    return 0;
}

static void DrawPage()
{
    if (g_on) ImGui::TextWrapped("Each of your stats can go up to %u (300 without this mod).", CAP);
    else ImGui::TextWrapped("Not active: the game's limit of 300 is unchanged. See mod.log.");
    ImGui::Spacing();
    ImGui::TextDisabled("Online, everyone in the room needs this mod.");
}

void ModMain()
{
    AddMenuTab("Stat Cap", DrawPage);
}

void ModGameReady()
{
    if (!Patch()) CreateThread(nullptr, 0, WaitThread, nullptr, 0, nullptr);
}
