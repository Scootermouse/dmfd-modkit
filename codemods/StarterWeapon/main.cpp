// Starter Weapon: pick which of a class's two weapon types a new character starts with.
//
// - The choice is made in the mod menu (starterweapon.ini) before creating the character. When the
//   creation is confirmed (0xC921E0) the weapon in the new character's first slot is swapped.
//   Existing characters are never touched.
// - The game has level 1 weapons of every type, but daggers up to level 15, greatswords up to 5 and
//   crystals up to 20 are locked to Bandit/Oracle. Their equip masks get Empress, Warrior and Witch
//   added, so the choice can be worn, upgraded and bought until the shared ones begin.
// - The first boss's chest (quest 1 chest 0) holds a weapon of every type and drops one the class can
//   use. At levels up to 19 it now follows the weapon type in the character's hand.
#include "../common/modbase.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unordered_map>
#include "imgui.h"

const char MOD_NAME_STR[] = "Starter Weapon";
const char MOD_VERSION_STR[] = "0.1";

static const uint32_t CREATE = 0xC921E0;     // thiscall(game, class, color, voice, name): a new character is confirmed
static const uint32_t CHAR_SETUP = 0xC8F4B0; // thiscall(game, class): its record; +34h = offset of the setup block
static const uint32_t DROP_PICK = 0xBD6320;  // edx roll; stack: ?, class, record**; the caller cleans up: item label hash
static const uint32_t DROP_LABEL = 0xBD69F0; // fastcall(record**, slot): the slot's item label
static const uint32_t APP = 0x7C9770, GAME = 0xD83C00;
static const uint32_t ITEM_HEADER = 0x140A234, ITEM_RECORDS = 0x140A23C, ITEM_STRINGS = 0x140A240, DROP_STRINGS = 0x140A380;

struct Class { int id; const char* name; const char* key; const char* label[2]; const char* type[2]; };
static const Class CLASSES[] = {
    {0, "Empress", "empress", {"SWORD0000_", "DAGGER0000_"}, {"Sword", "Dagger"}},
    {1, "Warrior", "warrior", {"AXE0000_", "TH_SWORD0000_"}, {"Axe", "Greatsword"}},
    {3, "Witch", "witch", {"BOOK0000_", "CRYSTAL0000_"}, {"Book", "Crystal"}},
    {5, "Bandit", "bandit", {"DAGGER0000_", "SYURIKEN0000_"}, {"Dagger", "Shuriken"}},
};
// labels <prefix>0000_ .. <prefix><last>_ also for this class
static const struct { const char* prefix; int last; int cls; } UNLOCK[] = {
    {"DAGGER", 0x0F, 0}, {"TH_SWORD", 0x07, 1}, {"CRYSTAL", 0x13, 3},
};

static volatile LONG g_choice[_countof(CLASSES)];
static char g_path[MAX_PATH];
static bool g_on;

static uint32_t Hash(const char* s)
{
    uint32_t h = 0xCDE723A5;
    for (; *s; s++) h = (h + (uint32_t)(int)(signed char)*s) * 0x8D;
    return h;
}

// ---- items ----
struct Item { uint32_t type; uint16_t mask; };
static std::unordered_map<uint32_t, Item> g_items;
static const uint8_t* g_done;  // the records already unlocked (the loader may move them to add items)

static void Unlock()
{
    uint8_t* header = *(uint8_t**)G(ITEM_HEADER), *recs = *(uint8_t**)G(ITEM_RECORDS);
    const char* pool = *(const char**)G(ITEM_STRINGS);
    if (!header || !recs || !pool || recs == g_done) return;
    uint32_t count = *(uint32_t*)header, size = *(uint32_t*)(header + 4);
    if (size != 0x88 || count < 1000 || count > 20000) return;
    int opened = 0;
    std::unordered_map<uint32_t, Item> items;
    for (uint32_t i = 1; i < count; i++) {
        uint8_t* r = recs + i * size;
        const char* label = pool + *(uint32_t*)r;
        uint16_t& mask = *(uint16_t*)(r + 0x48);
        for (auto& u : UNLOCK) {
            size_t n = strlen(u.prefix);
            if (strncmp(label, u.prefix, n) || strlen(label) != n + 5 || label[n + 4] != '_') continue;
            char* end;
            long k = strtol(label + n, &end, 16);
            if (end != label + n + 4 || k > u.last || mask & 1 << u.cls) continue;
            mask |= 1 << u.cls;
            opened++;
        }
        items[Hash(label)] = {r[4], mask};
    }
    g_items.swap(items);
    g_done = recs;
    Log("%d low-level weapons opened to another class", opened);
}

static int TypeOf(uint32_t hash)
{
    auto it = g_items.find(hash);
    return it == g_items.end() ? -1 : (int)it->second.type;
}

// ---- characters ----
static uint32_t* MainWeapon(void* game, int cls)  // label hash of the first weapon slot
{
    uint8_t* rec = ((uint8_t*(__thiscall*)(void*, int))G(CHAR_SETUP))(game, cls);
    return rec ? (uint32_t*)(rec + *(uint32_t*)(rec + 0x34) + 0x14) : nullptr;
}

using CreateFn = void(__thiscall*)(void*, uint32_t, uint32_t, uint32_t, const char*);
static CreateFn o_create;

static void __fastcall h_create(void* game, void*, uint32_t cls, uint32_t color, uint32_t voice, const char* name)
{
    o_create(game, cls, color, voice, name);
    for (int i = 0; i < _countof(CLASSES); i++) {
        const Class& c = CLASSES[i];
        if ((uint32_t)c.id != cls) continue;
        uint32_t* w = MainWeapon(game, c.id);
        if (!w || *w != Hash(c.label[0])) Log("new %s: not holding the usual starting weapon, left alone", c.name);
        else {
            if (g_choice[i]) *w = Hash(c.label[1]);
            Log("new %s starts with: %s", c.name, c.type[g_choice[i] ? 1 : 0]);
        }
    }
}

// ---- the first boss's chest ----
static uint32_t __cdecl Follow(uint32_t picked, int cls, uint8_t** table)
{
    const Class* c = nullptr;
    for (auto& k : CLASSES) if (k.id == cls) c = &k;
    if (!c || !table || !*table || TypeOf(picked) < 0) return picked;
    const char* label = *(const char**)G(DROP_STRINGS) + *(uint32_t*)*table;
    if (strncmp(label, "DROP_1_0_0_", 11) || atoi(label + 12) > 19) return picked;  // ..._N9, _N19, _R9, _R19
    void* app = ((void*(__cdecl*)())G(APP))();
    void* game = app ? ((void*(__thiscall*)(void*))G(GAME))(app) : nullptr;
    uint32_t* held = game ? MainWeapon(game, cls) : nullptr;
    if (!held) return picked;
    int want = TypeOf(*held), got = TypeOf(picked), a = TypeOf(Hash(c->label[0])), b = TypeOf(Hash(c->label[1]));
    if (want == got || want < 0 || (want != a && want != b) || (got != a && got != b)) return picked;
    for (int i = 0; i < 16; i++) {
        if (!*(uint16_t*)(*table + 8 + i * 2)) continue;
        uint32_t h = Hash(((const char*(__fastcall*)(uint8_t**, int))G(DROP_LABEL))(table, i));
        auto it = g_items.find(h);
        if (it == g_items.end() || (int)it->second.type != want || !(it->second.mask & 1 << cls)) continue;
        Log("first boss's weapon follows the %s's own: %s", c->name, c->type[want == b ? 1 : 0]);
        return h;
    }
    return picked;
}

static void* o_pick;
__declspec(naked) static void h_pick()
{
    __asm {
        push ebp
        mov ebp, esp
        push [ebp + 16]
        push [ebp + 12]
        push [ebp + 8]
        call dword ptr [o_pick]
        add esp, 12
        push [ebp + 16]
        push [ebp + 12]
        push eax
        call Follow
        add esp, 12
        pop ebp
        ret
    }
}

// ---- start ----
static bool Hook()
{
    if (!CodeAt(CREATE, "558bec568b7508578bf983fe06") || !CodeAt(CHAR_SETUP, "558bec837d08068b814c440000") ||
        !CodeAt(DROP_PICK, "558bec6aff68") || !CodeAt(DROP_LABEL, "83fa0f0f87")) return false;
    g_on = HookAt(CREATE, (void*)h_create, (void**)&o_create) && HookAt(DROP_PICK, (void*)h_pick, &o_pick);
    Log(g_on ? "ready" : "hooks failed");
    return true;
}

static DWORD WINAPI WaitThread(LPVOID)
{
    // the code wasn't ready at the game's first step: wait for it (up to a minute)
    for (int i = 0; i < 1200; i++) {
        if (Hook()) return 0;
        Sleep(50);
    }
    Log("game code not as expected; Starter Weapon is off");
    return 0;
}

static void OnFrame(void*, void*) { if (g_on) Unlock(); }

static void DrawPage()
{
    if (!g_on) { ImGui::TextWrapped("Not active. See mod.log."); return; }
    ImGui::TextWrapped("The weapon a new character starts with. Choose before you create the character; "
                       "characters you already have don't change.");
    ImGui::Spacing();
    for (int i = 0; i < _countof(CLASSES); i++) {
        const Class& c = CLASSES[i];
        int v = g_choice[i];
        ImGui::PushID(i);
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted(c.name);
        float em = ImGui::GetFontSize();
        ImGui::SameLine(em * 6);
        bool changed = ImGui::RadioButton(c.type[0], &v, 0);
        ImGui::SameLine(em * 12);
        changed |= ImGui::RadioButton(c.type[1], &v, 1);
        ImGui::PopID();
        if (!changed) continue;
        g_choice[i] = v;
        WritePrivateProfileStringA("starterweapon", c.key, v ? "1" : "0", g_path);
        Log("choice for a new %s: %s", c.name, c.type[v]);
    }
    ImGui::Spacing();
    ImGui::TextDisabled("Shinobi and Oracle already start with both of their weapons.");
    ImGui::TextDisabled("Saved to mods\\StarterWeapon\\starterweapon.ini.");
}

void ModMain()
{
    sprintf_s(g_path, "%s\\starterweapon.ini", ModDir());
    for (int i = 0; i < _countof(CLASSES); i++)
        g_choice[i] = GetPrivateProfileIntA("starterweapon", CLASSES[i].key, 0, g_path) == 1;
    AddMenuTab("Starter Weapon", DrawPage);
}

void ModGameReady()
{
    if (!AddFrameDraw(OnFrame, nullptr)) { Log("the mod loader is too old; Starter Weapon is off"); return; }
    if (!Hook()) CreateThread(nullptr, 0, WaitThread, nullptr, 0, nullptr);
}
