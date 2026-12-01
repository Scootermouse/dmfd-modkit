// Empress Piety Down (called Holy Up until 0.16; its folder, DLL, ini and online key keep that name
// so updates replace it): the Empress's Holy shots (fireballs, Dragon Cannon barrage) mark enemies
// with stacks.
// Each stack lowers the enemy's PIE through the game's own stat-down effect (red PIE number and
// the blue PIE-down badge on the enemy panel) and raises the Holy damage it takes from everyone.
// The chance to add a stack grows with her PIE; barrage shots get a multiplier on it.
//
// How the game works out a hit (addresses at the exe's preferred base; docs/empress-piety-down.md):
// 0xCC4560 picks the damage path and calls one of three functions, all __thiscall on the
// target with 5 stack arguments (hit info, ?, 8 bytes, result) and ret 14h:
//   0xCC4620 physical, 0xCC4E20 magical, 0xCC55E0 Holy.
// Each adds its damage to result+24h. Her fireballs and barrage take the Holy path, so we hook
// that one: add stacks on her hits, and raise the damage of every Holy hit on a marked enemy.
//
// Online (0.16): every PC runs every player's hits, so in 0.14 each PC rolled its own dice with its
// own settings and the stacks differed per player (online test 2026-11-30). Now only the PC that
// plays the Empress rolls for her hits, and tells the others the way the game tells them about a
// hit (docs/holy-up-online.md): a message about that enemy through the game's own channel
// (0xD86190), like its EmDamageInfo. Every PC takes the highest count it hears for the enemy.
// Enemies are kept by their network id (+4C8h/+4CCh), which every PC agrees on. Everyone uses the
// host's settings, published as Steam room data (as Rebalance does).
#include "../common/modbase.h"
#include "MinHook.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>
#include "imgui.h"

const char MOD_NAME_STR[] = "Empress Piety Down";
const char MOD_VERSION_STR[] = "0.16";

static const uint32_t HOLY_PATH = 0xCC55E0;
static const uint32_t HIT_ATTACKER = 0x7B1810;  // thiscall on the hit info: the attacking object
static const uint32_t STATUS_CAST = 0x7B3150;   // thiscall on obj+39Ch: its status object, or null
static const uint32_t EMPRESS_VTABLE = 0x1112C5C;  // cPlWork00 (class 0 and classes that borrow her moves)
static const int ATTACK_OBJ_TYPE = 3;           // actor type at +18h of cPshWork (shots, slashes)
static const int BARRAGE_ENTRY = 1;            // attack entry of a barrage shot (entry 0 = fireball)
static const int PIE_WORD = 5;                 // stat words: STR AGI INT VIT LUC PIE
static const uint32_t GET_APP = 0x7C9770;      // cdecl() -> app
static const uint32_t ACTOR_MGR = 0xD83C00;    // thiscall(app) -> actor manager (network id map at +70h)
static const uint32_t ID_FIND = 0xA56E50;      // thiscall(map, node** out, uint32_t key[2]) -> out; ret 8
// The game's messages about an actor (docs/holy-up-online.md):
static const uint32_t MSG_SEND = 0xD86190;     // thiscall(app, id lo, id hi, int counter, data, size); ret 14h
static const uint32_t MSG_PULL = 0xD86E80;     // thiscall(app, msg** out, id lo, id hi): next waiting for that actor; ret 0Ch
static const uint32_t MSG_UNLINK = 0x7B6B50;   // thiscall(msg): take it out of the actor's queue
static const uint32_t MY_INDEX = 0x7A81A0;     // cdecl() -> this PC's player index (0..3)
// Our message type, in the place of the game's type hashes. Any value no game type uses.
static const uint32_t HOLYUP_TYPE = 0x48A7C1E5;
static const uint32_t HOLYUP_MAGIC = 0x31505548;  // "HUP1"

// ---- settings (holyup.ini in the mod's folder) ----
struct Settings {
    float chancePerPie = 0.5f;   // % chance per point of PIE for a fireball hit
    float barrageMult = 2.0f;    // barrage shots: chance times this
    float bonusPerStack = 4.0f;  // % more Holy damage taken per stack
    int maxStacks = 10;
    float seconds = 30.0f;       // a stack's life; each new stack refreshes all of them
    int lowerPie = 1;            // Piety Down: lower the marked enemy's own PIE by this per stack (0 = off)
};
static Settings g_set;          // this player's own (the menu edits these)
static Settings g_host;         // the host's, while in a room where everyone has this version
static volatile LONG g_synced;  // in such a room: use g_host and share stacks
static char g_path[MAX_PATH];

static Settings Active() { return g_synced ? g_host : g_set; }

static float ReadF(const char* key, float def)
{
    char buf[32], d[32];
    sprintf_s(d, "%g", def);
    GetPrivateProfileStringA("holyup", key, d, buf, sizeof buf, g_path);
    float v = (float)atof(buf);
    return std::isfinite(v) ? v : def;
}

static void WriteF(const char* key, float v)
{
    char buf[32];
    sprintf_s(buf, "%g", v);
    WritePrivateProfileStringA("holyup", key, buf, g_path);
}

static void LoadSettings()
{
    Settings d;
    g_set.chancePerPie = ReadF("chance_per_pie", d.chancePerPie);
    g_set.barrageMult = ReadF("barrage_chance_mult", d.barrageMult);
    g_set.bonusPerStack = ReadF("bonus_per_stack", d.bonusPerStack);
    g_set.maxStacks = GetPrivateProfileIntA("holyup", "max_stacks", d.maxStacks, g_path);
    g_set.seconds = ReadF("seconds", d.seconds);
    g_set.lowerPie = GetPrivateProfileIntA("holyup", "pie_down_per_stack", d.lowerPie, g_path);
}

static void SaveSettings()
{
    char buf[16];
    WriteF("chance_per_pie", g_set.chancePerPie);
    WriteF("barrage_chance_mult", g_set.barrageMult);
    WriteF("bonus_per_stack", g_set.bonusPerStack);
    sprintf_s(buf, "%d", g_set.maxStacks);
    WritePrivateProfileStringA("holyup", "max_stacks", buf, g_path);
    WriteF("seconds", g_set.seconds);
    sprintf_s(buf, "%d", g_set.lowerPie);
    WritePrivateProfileStringA("holyup", "pie_down_per_stack", buf, g_path);
}

// ---- stacks per enemy, by network id ----
struct Mark { uint32_t id[2]; bool used; int stacks; uint32_t until; void* status; };
static Mark g_marks[64];
static CRITICAL_SECTION g_cs;
static volatile LONG g_lastStacks, g_lastPie = -1, g_stacksAdded, g_holyBoosted, g_stacksHeard, g_stacksSent;

static uint32_t LifeFrames() { return (uint32_t)(Active().seconds * 60.0f); }

static bool SameId(const uint32_t a[2], const uint32_t b[2]) { return a[0] == b[0] && a[1] == b[1]; }

static Mark* FindMark(const uint32_t id[2], bool make)  // caller holds g_cs
{
    uint32_t now = Frame();
    Mark* freeSlot = nullptr;
    for (Mark& m : g_marks) {
        if (m.used && (int32_t)(m.until - now) <= 0) m.used = false;  // expired
        if (m.used && SameId(m.id, id)) return &m;
        if (!m.used && !freeSlot) freeSlot = &m;
    }
    if (!make) return nullptr;
    if (!freeSlot) {  // full: reuse the one that runs out first
        freeSlot = &g_marks[0];
        for (Mark& m : g_marks) if ((int32_t)(m.until - freeSlot->until) < 0) freeSlot = &m;
    }
    freeSlot->id[0] = id[0];
    freeSlot->id[1] = id[1];
    freeSlot->used = true;
    freeSlot->stacks = 0;
    freeSlot->status = nullptr;
    return freeSlot;
}

static void NetId(const uint8_t* actor, uint32_t id[2])
{
    id[0] = *(const uint32_t*)(actor + 0x4C8);
    id[1] = *(const uint32_t*)(actor + 0x4CC);
}

static int StacksOn(const uint32_t id[2])
{
    EnterCriticalSection(&g_cs);
    Mark* m = FindMark(id, false);
    int n = m ? m->stacks : 0;
    LeaveCriticalSection(&g_cs);
    return n;
}

// ---- reading the game's objects ----
static uint8_t* Attacker(void* hit)
{
    using Fn = uint8_t*(__fastcall*)(void*, void*);
    return ((Fn)G(HIT_ATTACKER))(hit, nullptr);
}

static uint8_t* StatusOf(uint8_t* obj)
{
    using Cast = uint8_t*(__fastcall*)(void*, void*);
    return ((Cast)G(STATUS_CAST))(*(void**)(obj + 0x39C), nullptr);
}

// The player behind an attacking object: the player itself, or the owner of its shot/slash.
static uint8_t* OwnerPlayer(uint8_t* atk)
{
    if (!atk) return nullptr;
    if (*(uintptr_t*)atk == G(EMPRESS_VTABLE)) return atk;
    if (*(int*)(atk + 0x18) == ATTACK_OBJ_TYPE) {
        uint8_t* p = *(uint8_t**)(atk + 0x668);
        if (p && *(uintptr_t*)p == G(EMPRESS_VTABLE)) return p;
    }
    return nullptr;
}

// Controlled on this PC (vtable +1DCh, the game's own test before it sends a player's notes; for
// enemies it compares the owner byte +4E5h with this PC's player index).
static bool IsLocal(uint8_t* actor)
{
    using Fn = bool(__fastcall*)(void*, void*);
    return (*(Fn*)(*(uintptr_t*)actor + 0x1DC))(actor, nullptr);
}

static int MyIndex() { return ((int(__cdecl*)())G(MY_INDEX))(); }

static int PieOf(uint8_t* player)
{
    uint8_t* st = StatusOf(player);
    if (!st) return 0;
    using Get = const int16_t*(__fastcall*)(void*, void*);
    const int16_t* w = (*(Get*)(*(uintptr_t*)st + 0x24))(st, nullptr);
    return w ? w[PIE_WORD] : 0;
}

static bool IsEnemy(uint8_t* target)
{
    int type = *(int*)(target + 0x18);
    return type == 1 || type == 2;
}

// The actor with this network id, or null when it's gone.
static uint8_t* ActorById(const uint32_t id[2])
{
    uint8_t* app = ((uint8_t*(__cdecl*)())G(GET_APP))();
    if (!app) return nullptr;
    uint8_t* mgr = ((uint8_t*(__fastcall*)(void*, void*))G(ACTOR_MGR))(app, nullptr);
    if (!mgr) return nullptr;
    uint8_t* map = mgr + 0x70;
    uint8_t* node = nullptr;
    uint32_t key[2] = {id[0], id[1]};
    uint8_t** it = ((uint8_t**(__fastcall*)(void*, void*, uint8_t**, uint32_t*))G(ID_FIND))(map, nullptr, &node, key);
    if (!it || !*it || *it == *(uint8_t**)map) return nullptr;
    return *(uint8_t**)(*it + 0x18);
}

// The attack's entry in its object's attack table: index from hit+38h through the attacker's
// vtable +68h, table at attacker+36Ch (+60h entries of 36 bytes, +68h count).
static int AttackIndex(void* hit, uint8_t* atk)
{
    void* key = *(void**)((uint8_t*)hit + 0x38);
    if (!atk || !key) return -1;
    using Idx = uint32_t(__fastcall*)(void*, void*, void*);
    uint32_t i = (*(Idx*)(*(uintptr_t*)atk + 0x68))(atk, nullptr, key);
    uint8_t* tbl = *(uint8_t**)(atk + 0x36C);
    if (!tbl || i >= *(uint32_t*)(tbl + 0x68)) return -1;
    return (int)i;
}

static uint32_t g_rng = 0x1234567u;
static float Roll()  // 0..100
{
    g_rng = g_rng * 1664525u + 1013904223u + GetTickCount();
    return (g_rng >> 8) * (100.0f / 16777216.0f);
}

// Logging for the online tests: the first lines of each kind, then counts only.
static volatile LONG g_logHits, g_logSent, g_logHeard;
static const LONG LOG_LINES = 40;

// ---- the message: through the game's channel, about the enemy ----
// Layout as the game's own (header filled by the send: id lo, id hi, type, counter word, flag
// byte), then ours. Sent a frame after the stack, so that it carries the enemy's ownership counter
// (+4DCh) after the game's own EmDamageInfo for the same hit has moved it on.
#pragma pack(push, 1)
struct HolyUpMsg {
    uint32_t idLo, idHi, type;
    uint16_t counter;
    uint8_t reliable, pad;
    uint32_t magic;
    int32_t stacks;
    int32_t sender;  // player index of the PC that rolled it (log)
    uint32_t pad2;
};
#pragma pack(pop)
static_assert(sizeof(HolyUpMsg) == 0x20, "message size");

struct Outgoing { uint32_t id[2]; int stacks; uint32_t frame; };
static Outgoing g_out[32];
static int g_nOut;

static void QueueSend(const uint32_t id[2], int stacks)  // caller holds g_cs
{
    for (int i = 0; i < g_nOut; i++)
        if (SameId(g_out[i].id, id)) {  // newer count for the same enemy replaces it
            g_out[i].stacks = stacks;
            return;
        }
    if (g_nOut < 32) g_out[g_nOut++] = Outgoing{{id[0], id[1]}, stacks, Frame()};
}

// Game thread, once a frame.
static void SendQueued()
{
    Outgoing out[32];
    int n = 0;
    uint32_t now = Frame();
    EnterCriticalSection(&g_cs);
    int keep = 0;
    for (int i = 0; i < g_nOut; i++) {
        if (now != g_out[i].frame) out[n++] = g_out[i];
        else g_out[keep++] = g_out[i];
    }
    g_nOut = keep;
    LeaveCriticalSection(&g_cs);
    if (!n) return;
    uint8_t* app = ((uint8_t*(__cdecl*)())G(GET_APP))();
    if (!app) return;
    int me = MyIndex();
    for (int i = 0; i < n; i++) {
        uint8_t* enemy = ActorById(out[i].id);
        if (!enemy) continue;  // gone already
        HolyUpMsg m{};
        m.idLo = 0xFFFFFFFF;
        m.idHi = 0xFFFFFFFF;
        m.type = HOLYUP_TYPE;
        m.reliable = 1;
        m.magic = HOLYUP_MAGIC;
        m.stacks = out[i].stacks;
        m.sender = me;
        uint16_t counter = *(uint16_t*)(enemy + 0x4DC);
        using SendFn = void(__fastcall*)(void*, void*, uint32_t, uint32_t, int, void*, int);
        ((SendFn)G(MSG_SEND))(app, nullptr, out[i].id[0], out[i].id[1], counter, &m, sizeof m);
        InterlockedIncrement(&g_stacksSent);
        if (InterlockedIncrement(&g_logSent) <= LOG_LINES)
            Log("sent: enemy %08X:%08X now %d stack(s) (counter %u, owner %d, me %d)", out[i].id[0], out[i].id[1],
                out[i].stacks, counter, (int)*(int8_t*)(enemy + 0x4E5), me);
    }
}

// Another PC's Empress gave this enemy `stacks`: take the highest and refresh the timer.
static void Heard(const uint32_t id[2], int stacks, int sender)
{
    EnterCriticalSection(&g_cs);
    Mark* m = FindMark(id, true);
    int cap = Active().maxStacks;
    if (stacks > cap) stacks = cap;
    int before = m->stacks;
    if (stacks > m->stacks) m->stacks = stacks;
    m->until = Frame() + LifeFrames();
    g_lastStacks = m->stacks;
    int after = m->stacks;
    LeaveCriticalSection(&g_cs);
    InterlockedIncrement(&g_stacksHeard);
    if (InterlockedIncrement(&g_logHeard) <= LOG_LINES)
        Log("heard: enemy %08X:%08X has %d stack(s) from player %d (here %d -> %d)", id[0], id[1], stacks, sender,
            before, after);
}

// The game asks for the next message waiting for an actor. Ours are taken out here, before any
// actor's receiver sees them (each enemy class has its own receiver; not all pass unknown types on).
using PullFn = void**(__fastcall*)(void* app, void* edx, void** out, uint32_t idLo, uint32_t idHi);
static PullFn o_pull;
static void** __fastcall h_pull(void* app, void* edx, void** out, uint32_t idLo, uint32_t idHi)
{
    for (int guard = 0; guard < 64; guard++) {
        void** r = o_pull(app, edx, out, idLo, idHi);
        uint8_t* msg = (uint8_t*)*out;
        if (!msg) return r;
        const HolyUpMsg* data = nullptr;
        __try {
            uint8_t* holder = *(uint8_t**)(msg + 0x28);
            const HolyUpMsg* d = holder ? *(const HolyUpMsg**)(holder + 4) : nullptr;
            if (d && d->type == HOLYUP_TYPE && d->magic == HOLYUP_MAGIC) data = d;
        } __except (EXCEPTION_EXECUTE_HANDLER) {}
        if (!data) return r;
        uint32_t id[2] = {idLo, idHi};
        int stacks = data->stacks, sender = data->sender;
        __try {
            // Take it out of the queue and drop our reference, as the game's handlers do.
            ((void(__fastcall*)(void*, void*))G(MSG_UNLINK))(msg, nullptr);
            *out = nullptr;
            if (--*(int*)(msg + 0x1C) == 0) {
                ((void(__fastcall*)(void*, void*))G(0x7B27D0))(msg + 0x10, nullptr);
                void* base = msg + 0xC;
                using Del = void(__fastcall*)(void*, void*, int);
                (*(Del*)*(uintptr_t*)base)(base, nullptr, 1);
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            Log("couldn't take a Piety Down message out of the queue");
            return r;
        }
        if (g_synced && stacks > 0 && stacks < 1000) Heard(id, stacks, sender);
    }
    return out;
}

static void MaybeStack(uint8_t* target, uint8_t* player, float mult)
{
    Settings s = Active();
    int pie = PieOf(player);
    g_lastPie = pie;
    if (Roll() >= pie * s.chancePerPie * mult) return;
    uint32_t id[2];
    NetId(target, id);
    uint8_t* st = StatusOf(target);
    EnterCriticalSection(&g_cs);
    Mark* m = FindMark(id, true);
    if (m->stacks < s.maxStacks) m->stacks++;
    m->until = Frame() + LifeFrames();
    m->status = st;  // Piety Down finds the enemy by its status object
    g_lastStacks = m->stacks;
    if (g_synced) QueueSend(id, m->stacks);
    LeaveCriticalSection(&g_cs);
    InterlockedIncrement(&g_stacksAdded);
}

// ---- Steam room: the host's settings, and who has this version (as Rebalance does it) ----
enum { MM_JOIN = 14, MM_LEAVE = 15, MM_NUM_MEMBERS = 17, MM_MEMBER_BY_INDEX = 18, MM_GET_DATA = 19,
       MM_SET_DATA = 20, MM_GET_MEMBER_DATA = 24, MM_SET_MEMBER_DATA = 25, MM_OWNER = 35 };  // ISteamMatchmaking009
enum { USER_GET_STEAMID = 2 };  // ISteamUser020
typedef unsigned long long u64;
using SetDataFn = bool(__fastcall*)(void*, void*, u64, const char*, const char*);
using GetDataFn = const char*(__fastcall*)(void*, void*, u64, const char*);
using GetMemberDataFn = const char*(__fastcall*)(void*, void*, u64, u64, const char*);
using SetMemberDataFn = void(__fastcall*)(void*, void*, u64, const char*, const char*);
using JoinFn = u64(__fastcall*)(void*, void*, u64);
using LeaveFn = void(__fastcall*)(void*, void*, u64);
using NumMembersFn = int(__fastcall*)(void*, void*, u64);
using SteamIdAtFn = u64*(__fastcall*)(void*, void*, u64*, u64, int);
using SteamIdFn = u64*(__fastcall*)(void*, void*, u64*);
using OwnerFn = u64*(__fastcall*)(void*, void*, u64*, u64);

static const int NET_VERSION = 2;  // 2: stacks through the game's messages (0.16)
static const char NET_KEY[] = "holyup";
static void* g_mm;
static void* g_user;
static SetDataFn o_setData;
static JoinFn o_join;
static LeaveFn o_leave;
static volatile u64 g_lobby;  // the room we're in (0 = none); learned from the game's own calls

static void** VT(void* iface) { return *(void***)iface; }

static void SetLobby(u64 lobby)
{
    if (g_lobby != lobby) {
        g_lobby = lobby;
        g_synced = 0;
    }
}

// Only a room's owner can set room data, so the game doing it means we're hosting this room.
static bool __fastcall h_setData(void* mm, void* edx, u64 lobby, const char* key, const char* value)
{
    if (key && strcmp(key, NET_KEY) && g_lobby != lobby) SetLobby(lobby);
    return o_setData(mm, edx, lobby, key, value);
}

static u64 __fastcall h_join(void* mm, void* edx, u64 lobby)
{
    SetLobby(lobby);
    return o_join(mm, edx, lobby);
}

static void __fastcall h_leave(void* mm, void* edx, u64 lobby)
{
    if (lobby == g_lobby) SetLobby(0);
    o_leave(mm, edx, lobby);
}

static bool HookSlot(void* iface, int slot, void* fn, void** orig, const char* name)
{
    void* target = VT(iface)[slot];
    MH_STATUS st = MH_CreateHook(target, fn, orig);
    if (st == MH_OK) st = MH_EnableHook(target);
    if (st != MH_OK) Log("net: hook %s failed: %s", name, MH_StatusToString(st));
    return st == MH_OK;
}

static bool FindInterfaces()
{
    HMODULE sa = GetModuleHandleA("steam_api.dll");
    if (!sa) return false;
    using GetUserFn = int(__cdecl*)();
    using FindFn = void*(__cdecl*)(int, const char*);
    auto getUser = (GetUserFn)GetProcAddress(sa, "SteamAPI_GetHSteamUser");
    auto find = (FindFn)GetProcAddress(sa, "SteamInternal_FindOrCreateUserInterface");
    if (!getUser || !find) return false;
    int user = getUser();
    if (!user) return false;
    g_mm = find(user, "SteamMatchMaking009");
    g_user = find(user, "SteamUser020");
    return g_mm && g_user;
}

static void SettingsPayload(const Settings& s, char* out, int n)
{
    snprintf(out, n, "%d|%.3f|%.3f|%.3f|%d|%.3f|%d", NET_VERSION, s.chancePerPie, s.barrageMult, s.bonusPerStack,
             s.maxStacks, s.seconds, s.lowerPie);
}

static bool ParseSettings(const char* p, Settings& s)
{
    float f[6];
    char* end;
    if (!p || strtol(p, &end, 10) != NET_VERSION) return false;
    for (float& v : f) {
        if (*end != '|') return false;
        p = end + 1;
        v = strtof(p, &end);
        if (end == p || !std::isfinite(v)) return false;
    }
    s.chancePerPie = f[0];
    s.barrageMult = f[1];
    s.bonusPerStack = f[2];
    s.maxStacks = (int)f[3];
    s.seconds = f[4];
    s.lowerPie = (int)f[5];
    return s.maxStacks > 0 && s.seconds > 0;
}

// Background thread, a few times a second.
static void NetPoll()
{
    static bool hooked, failed;
    if (failed) return;
    if (!hooked) {
        if (!FindInterfaces()) return;
        HookLock lock;  // the loader and Rebalance hook the same functions
        hooked = HookSlot(g_mm, MM_SET_DATA, h_setData, (void**)&o_setData, "set data") &
                 HookSlot(g_mm, MM_JOIN, h_join, (void**)&o_join, "join") &
                 HookSlot(g_mm, MM_LEAVE, h_leave, (void**)&o_leave, "leave");
        failed = !hooked;
        Log(hooked ? "net: Steam room hooks installed" : "net: Steam room hooks failed; online, each PC keeps its own stacks");
        return;
    }
    u64 lobby = g_lobby;
    if (!lobby || !InOnlineRoom()) {
        if (g_synced) { g_synced = 0; Log("net: left the room; own settings and stacks"); }
        return;
    }
    void** mm = VT(g_mm);
    u64 me = 0, owner = 0;
    ((SteamIdFn)VT(g_user)[USER_GET_STEAMID])(g_user, nullptr, &me);
    ((OwnerFn)mm[MM_OWNER])(g_mm, nullptr, &owner, lobby);
    auto getData = (GetDataFn)mm[MM_GET_DATA];
    auto memberData = (GetMemberDataFn)mm[MM_GET_MEMBER_DATA];
    char ver[16];
    sprintf_s(ver, "%d", NET_VERSION);

    if (owner && owner == me) {  // host: keep our settings published
        char p[128];
        SettingsPayload(g_set, p, sizeof p);
        const char* cur = getData(g_mm, nullptr, lobby, NET_KEY);
        if (!cur || strcmp(cur, p)) o_setData(g_mm, nullptr, lobby, NET_KEY, p);
    }
    const char* mine = memberData(g_mm, nullptr, lobby, me, NET_KEY);
    if (!mine || strcmp(mine, ver)) ((SetMemberDataFn)mm[MM_SET_MEMBER_DATA])(g_mm, nullptr, lobby, NET_KEY, ver);

    // Everyone here with this version, and the host's settings readable: share.
    Settings host;
    bool all = ParseSettings(getData(g_mm, nullptr, lobby, NET_KEY), host);
    int n = ((NumMembersFn)mm[MM_NUM_MEMBERS])(g_mm, nullptr, lobby);
    for (int i = 0; i < n && all; i++) {
        u64 id = 0;
        ((SteamIdAtFn)mm[MM_MEMBER_BY_INDEX])(g_mm, nullptr, &id, lobby, i);
        if (!id || id == me) continue;
        const char* v = memberData(g_mm, nullptr, lobby, id, NET_KEY);
        if (!v || strcmp(v, ver)) all = false;
    }
    if (all) g_host = host;
    if ((LONG)all != g_synced) {
        g_synced = all;
        if (all)
            Log("net: everyone has Empress Piety Down %s; host's settings: %.2f%% per PIE, barrage x%.1f, +%.1f%% per stack, %d stacks, %.0f s, PIE -%d per stack",
                MOD_VERSION_STR, host.chancePerPie, host.barrageMult, host.bonusPerStack, host.maxStacks, host.seconds, host.lowerPie);
        else
            Log("net: not everyone in the room shares Piety Down stacks yet; each PC keeps its own");
    }
}

static DWORD WINAPI NetThread(LPVOID)
{
    for (;;) {
        __try { NetPoll(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
        Sleep(200);
    }
    return 0;
}

// ---- Piety Down, through the game's own stat-down effects ----
// An actor's status object (cHitControlChara) gathers its effects every frame into a work area at
// [status+78h]+80h (update, vtable +14h). Then its refresh (vtable +10h, 0xCBBE10) turns that
// area into the final stats, copies the effect flags to the stats object (what the enemy panel
// shows: red numbers, badges) and clears the area. The HUD's badge list (0xCBC0C0) reads the area
// in between. Work area layout (from cAppend_StatusDnFix's apply, 0xA8E580):
//   +14h..+1Eh  int16 fixed stat-down per stat, STR AGI INT VIT LUC PIE (largest one wins)
//   +9Ch        flags: fixed stat-down of stat i = bit (7 + i); PIE = 0x1000
//   +124h       float frames left per flag bit; the badge flashes under 180
// So after the update and before the refresh we add "PIE fixed down by stacks x lowerPie" for
// marked enemies; the game does the rest, and when the stacks run out we stop adding it.
static const uint32_t STATUS_REFRESH = 0xCBBE10, STATUS_UPDATE = 0xCBC620;
static const uint32_t PIE_DOWN_FLAG = 0x1000, PIE_DOWN_BIT = 12;

// Once a frame (game thread): send what was stacked last frame, and find the status objects of
// marks heard from other PCs (they carry only a network id).
static void PerFrame()
{
    static uint32_t last;
    uint32_t now = Frame();
    if (now == last) return;
    last = now;
    SendQueued();
    EnterCriticalSection(&g_cs);
    for (Mark& m : g_marks)
        if (m.used && !m.status && (int32_t)(m.until - now) > 0)
            if (uint8_t* a = ActorById(m.id)) m.status = StatusOf(a);
    LeaveCriticalSection(&g_cs);
}

static void AddPietyDown(void* status)
{
    int lowerPie = Active().lowerPie;
    if (lowerPie <= 0) return;
    int amount = 0;
    float frames = 0;
    EnterCriticalSection(&g_cs);
    uint32_t now = Frame();
    for (Mark& m : g_marks) {
        if (m.used && m.status == status && m.stacks > 0 && (int32_t)(m.until - now) > 0) {
            amount = m.stacks * lowerPie;
            frames = (float)(m.until - now);
            break;
        }
    }
    LeaveCriticalSection(&g_cs);
    if (amount <= 0) return;
    uint8_t* work = *(uint8_t**)((uint8_t*)status + 0x78) + 0x80;
    int16_t* pieDown = (int16_t*)(work + 0x1E);
    if (*pieDown < amount) *pieDown = (int16_t)amount;
    *(uint32_t*)(work + 0x9C) |= PIE_DOWN_FLAG;
    float* t = (float*)(work + 0x124) + PIE_DOWN_BIT;
    if (*t < frames) *t = frames;
}

using RefreshFn = void(__fastcall*)(void* status, void* edx);
static RefreshFn o_refresh;
static void __fastcall h_refresh(void* status, void* edx)
{
    __try { AddPietyDown(status); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    o_refresh(status, edx);
}

using UpdateFn = void(__fastcall*)(void* status, void* edx, void* arg, float dt);
static UpdateFn o_update;
static void __fastcall h_update(void* status, void* edx, void* arg, float dt)
{
    o_update(status, edx, arg, dt);
    __try { PerFrame(); } __except (EXCEPTION_EXECUTE_HANDLER) {}
    __try { AddPietyDown(status); } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// ---- the Holy damage path ----
using PathFn = void(__fastcall*)(void* target, void* edx, void* hit, void* a2, uint32_t a3, uint32_t a4, uint8_t* res);
static PathFn o_holy;

static void __fastcall h_holy(void* target, void* edx, void* hit, void* a2, uint32_t a3, uint32_t a4, uint8_t* res)
{
    int before = *(int*)(res + 0x24);
    o_holy(target, edx, hit, a2, a3, a4, res);
    __try {
        uint8_t* t = (uint8_t*)target;
        int dealt = *(int*)(res + 0x24) - before;
        if (!IsEnemy(t) || dealt <= 0) return;
        uint32_t id[2];
        NetId(t, id);
        int stacks = StacksOn(id);
        if (stacks) {  // anyone's Holy hit on a marked enemy
            *(int*)(res + 0x24) = before + (int)(dealt * (1.0f + stacks * Active().bonusPerStack / 100.0f) + 0.5f);
            InterlockedIncrement(&g_holyBoosted);
        }
        uint8_t* atk = Attacker(hit);
        uint8_t* player = OwnerPlayer(atk);
        if (!player) return;
        // Her shot (attack entry 0 = fireball, 1 = barrage). In a shared room only her own PC
        // rolls; the others hear the result.
        bool herPc = IsLocal(player);
        if (g_synced && InterlockedIncrement(&g_logHits) <= LOG_LINES)
            Log("hit: Empress %s, enemy %08X:%08X owner %d (here: %s), me %d, %d stack(s), damage %d",
                herPc ? "played here" : "played elsewhere", id[0], id[1], (int)*(int8_t*)(t + 0x4E5),
                IsLocal(t) ? "yes" : "no", MyIndex(), stacks, *(int*)(res + 0x24) - before);
        if (!g_synced || herPc)
            MaybeStack(t, player, AttackIndex(hit, atk) == BARRAGE_ENTRY ? Active().barrageMult : 1.0f);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

static bool Hook()
{
    if (!CodeExecutable(HOLY_PATH) || !CodeAt(HOLY_PATH, "558bec6aff68") || !CodeAt(STATUS_REFRESH, "558bec83ec1c")
        || !CodeAt(STATUS_UPDATE, "558becf30f10550c") || !CodeAt(MSG_PULL, "558bec83e4f883ec08")
        || !CodeAt(MSG_SEND, "558bec6aff68"))
        return false;
    HookLock lock;
    bool ok = HookAt(HOLY_PATH, h_holy, (void**)&o_holy) && HookAt(STATUS_REFRESH, h_refresh, (void**)&o_refresh)
        && HookAt(STATUS_UPDATE, h_update, (void**)&o_update) && HookAt(MSG_PULL, h_pull, (void**)&o_pull);
    Log(ok ? "Holy damage, status and message hooks installed" : "hooks failed");
    return true;
}

static DWORD WINAPI WaitThread(LPVOID)
{
    for (int i = 0; i < 1200; i++) {
        if (Hook()) return 0;
        Sleep(50);
    }
    Log("game code not as expected; Empress Piety Down is off");
    return 0;
}

// ---- menu ----
static void DrawPage()
{
    bool changed = false;
    ImGui::TextWrapped("Empress's Holy shots (fireballs, Dragon Cannon) can mark enemies with stacks. "
                       "Each stack lowers the enemy's PIE (fewer halved Holy hits) and raises the Holy "
                       "damage it takes, from the whole party. Set either effect to 0 to switch it off.");
    if (g_synced)
        ImGui::TextDisabled("Online: the host's settings are in use and stacks are shared.");
    ImGui::Separator();
    ImGui::TextDisabled("Getting stacks");
    changed |= ImGui::SliderFloat("Chance per PIE point (%)", &g_set.chancePerPie, 0.0f, 5.0f, "%.2f");
    changed |= ImGui::SliderFloat("Barrage chance multiplier", &g_set.barrageMult, 0.0f, 5.0f, "%.1fx");
    changed |= ImGui::SliderInt("Most stacks", &g_set.maxStacks, 1, 30);
    changed |= ImGui::SliderFloat("Seconds a stack lasts", &g_set.seconds, 5.0f, 120.0f, "%.0f");
    ImGui::TextDisabled("Per stack");
    changed |= ImGui::SliderInt("Piety Down: enemy PIE lowered by", &g_set.lowerPie, 0, 10);
    changed |= ImGui::SliderFloat("Holy damage taken (%)", &g_set.bonusPerStack, 0.0f, 20.0f, "+%.1f");
    if (changed) SaveSettings();
    ImGui::Separator();
    LONG pie = g_lastPie;
    if (pie >= 0)
        ImGui::Text("Your PIE (last hit): %ld, fireball chance %.0f%%", pie, pie * Active().chancePerPie);
    else
        ImGui::TextDisabled("Hit an enemy with a fireball to see your chance.");
    ImGui::Text("Last marked enemy: %ld stack(s). Stacks added: %ld (sent %ld), heard from others: %ld.",
                (long)g_lastStacks, (long)g_stacksAdded, (long)g_stacksSent, (long)g_stacksHeard);
    ImGui::Text("Holy hits raised: %ld.", (long)g_holyBoosted);
    ImGui::TextDisabled("Saved to mods\\HolyUp\\holyup.ini.");
}

void ModMain()
{
    InitializeCriticalSection(&g_cs);
    sprintf_s(g_path, "%s\\holyup.ini", ModDir());
    LoadSettings();
    g_host = g_set;
    Log("settings: %.2f%% per PIE, barrage x%.1f, +%.1f%% per stack, %d stacks, %.0f s, PIE -%d per stack",
        g_set.chancePerPie, g_set.barrageMult, g_set.bonusPerStack, g_set.maxStacks, g_set.seconds, g_set.lowerPie);
    AddMenuTab("Settings", DrawPage);
}

void ModGameReady()
{
    if (!Hook()) CreateThread(nullptr, 0, WaitThread, nullptr, 0, nullptr);
    CreateThread(nullptr, 0, NetThread, nullptr, 0, nullptr);
}
