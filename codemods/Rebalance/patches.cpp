// In-memory version of the v0.7 exe patches (tools/patcher/dmfd_rebalance.py).
// Addresses are for the Steam build at its preferred base 0x400000; the exe is
// ASLR-enabled, so G() rebases them at run time.
#include "mod.h"
#include <cstring>
#include <cstdio>
#include <intrin.h>

static uintptr_t g_base;

// ---- locations (same as the Python patcher) ----
static const uint32_t ADD_HP = 0xCC1570;  // cActWork::AddHp(delta), vtable slot 33
static const uint32_t PLAYER_VTABLES[] = { 0x111334C, 0x1112C5C, 0x110F9C4, 0x11085F4, 0x110BD58, 0x10DB36C, 0x10DD5C4 };
static const uint32_t HIT_ADDHP_RET = 0xCC6A55;
static const uint32_t BONUS_ADDGOLD_RET = 0xC8E680;
static const uint32_t GET_GAME = 0x7C9770, GET_GAME_OBJ = 0x7B1770;
static const uint32_t DROP_TABLE = 0x136B9FC, DROP_POOL = 0x13E9E44;
static const int DROP_COUNT = 4973, DROP_SIZE = 0x68;

struct Site { uint32_t va; const char* orig; void* stub; };

// ---- runtime values used by the stubs ----
static uintptr_t g_addHp, g_hitAddHpRet, g_bonusRet;
volatile LONG g_lastSolo = -1;
volatile LONG g_soloWhy = -1;
static uint8_t g_rareOrig[DROP_COUNT];

// Same check the game uses for its party-size HP scaling: solo-mode flag, no
// online room, or a room with one player. When the game's state is unknown
// (hub town), we're solo unless we're in a Steam lobby.
static bool IsSolo()
{
    using GetGame = void*(__cdecl*)();
    using GetObj = uint8_t*(__fastcall*)(void* self, void* unused);
    bool solo = false;
    LONG why = SOLO_NO_GAME;
    if (void* g = ((GetGame)G(GET_GAME))()) {
        why = SOLO_NO_OBJ;
        if (uint8_t* o = ((GetObj)G(GET_GAME_OBJ))(g, nullptr)) {
            uint8_t* room = *(uint8_t**)(o + 0x3E8);
            if (o[0x1446]) why = SOLO_FLAG;
            else if (!room) why = SOLO_NO_ROOM;
            else if (!room[0x1A]) why = SOLO_ROOM_IDLE;
            else why = SOLO_ROOM + room[0x18];  // room with N players
            solo = why != SOLO_NO_OBJ && (why < SOLO_ROOM || why <= SOLO_ROOM + 1);
        }
    }
    if ((why == SOLO_NO_GAME || why == SOLO_NO_OBJ) && !NetGet().inRoom) {
        why = SOLO_NOT_ONLINE;
        solo = true;
    }
    g_soloWhy = why;
    g_lastSolo = solo;
    return solo;
}

bool ModIsSolo() { return IsSolo(); }

const char* SoloText(LONG why)
{
    static char buf[48];
    switch (why) {
    case -1: return "not checked yet";
    case SOLO_NO_GAME: case SOLO_NO_OBJ: return "co-op (game state unknown)";
    case SOLO_FLAG: return "solo (solo quest)";
    case SOLO_NO_ROOM: case SOLO_ROOM_IDLE: return "solo (offline)";
    case SOLO_NOT_ONLINE: return "solo (not in an online room)";
    }
    LONG n = why - SOLO_ROOM;
    sprintf_s(buf, "%s (online, %ld player%s)", n <= 1 ? "solo" : "co-op", n, n == 1 ? "" : "s");
    return buf;
}

static int Mul(int v, int32_t fix) { return (int)(((int64_t)v * fix) >> 16); }

static int __stdcall Scale(int kind, int v)
{
    return Mul(v, g_fix[IsSolo()][kind]);
}

static void __stdcall HpStub();

// ---- who hit whom ----
volatile int32_t g_classFix[2][2][CLS_COUNT];
volatile int32_t g_classTypeFix[2][DT_COUNT][CLS_COUNT];

// cPlWork00..05 (PLAYER_VTABLES[1..6]), or -1.
static int PlayerClass(const void* obj)
{
    if (!obj) return -1;
    uintptr_t vt = *(const uintptr_t*)obj;
    for (int c = 0; c < CLS_COUNT; c++)
        if (vt == G(PLAYER_VTABLES[c + 1])) return c;
    return -1;
}

// The hitting object is the player itself or one of its attack objects
// (cPshWork, actor type 3: slashes, shots, spells), which keeps its player at +668h.
static int AttackerClass(uint8_t* atk)
{
    __try {
        if (!atk) return -1;
        int c = PlayerClass(atk);
        if (c < 0 && *(int*)(atk + 0x18) == 3) c = PlayerClass(*(void**)(atk + 0x668));
        return c;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return -1; }
}

// ---- Witch spells ----
// Each of her spells is its own attack object; its C++ class (from RTTI) says which:
// cPshWork03 plain bolt, 07 Fire, 08 Ice, 06 Wind, PshWork0a::cNormal/cCondense/
// cHoming Thunder, 09 her familiar (the owl). Their attack entry is table + 36 * (5 * type + level),
// with type/level at +18C/+18A for the plain bolt and +180/+188 for the enchants
// (all read in the game's set-up code and seen in game logs, Nov 2026).
static const uint32_t WITCH_TABLES[WS_COUNT] = { 0x28B3B80, 0x281B4A8, 0x28F1F10, 0x28230E0, 0x2818A08, 0x28B3DA8 };
// Heal: cPshWork03 with +180h = 1 uses the table at 0x28B3DA8 (same layout); the
// amount it heals is a base (13 HP for a Lv44 Witch) times the float at entry +08h:
// Basic 2.0 / 5.0 / 5.5, Condense 1.0 per tick, Homing 2.0 at Lv1 (seen in game).
static const uint32_t HEAL_TABLE = 0x28B3DA8;
static float g_healOrig[15];  // the game's heal powers, before the Heal rows (0 = not read yet)
static volatile bool g_haveHealOrig;

// The full decorated RTTI name of an object's class, e.g. ".?AVcNormal@PshWork0a@@".
static const char* RttiName(const void* obj)
{
    const uint8_t* vt = *(const uint8_t* const*)obj;
    const uint8_t* col = *(const uint8_t* const*)(vt - 4);
    return (const char*)(*(const uint8_t* const*)(col + 12) + 8);
}

// WS_* or WS_OWL for a Witch attack object's class, -1 for anything else. Cached by vtable.
static int WitchSpellOf(const uint8_t* atk)
{
    static struct { uintptr_t vt; int spell; } cache[32];
    static volatile LONG used;
    uintptr_t vt = *(const uintptr_t*)atk;
    LONG n = used;
    for (LONG i = 0; i < n && i < 32; i++)
        if (cache[i].vt == vt) return cache[i].spell;
    const char* nm = RttiName(atk);
    int sp = -1;
    if (!strcmp(nm, ".?AVcPshWork03@@")) sp = WS_PLAIN;
    else if (!strcmp(nm, ".?AVcPshWork07@@")) sp = WS_FIRE;
    else if (!strcmp(nm, ".?AVcPshWork08@@")) sp = WS_ICE;
    else if (!strcmp(nm, ".?AVcPshWork06@@")) sp = WS_WIND;
    else if (strstr(nm, "@PshWork0a@@")) sp = WS_THUNDER;
    else if (!strcmp(nm, ".?AVcPshWork09@@")) sp = WS_OWL;
    if (n < 32) {  // only the game thread runs hits
        cache[n].vt = vt;
        cache[n].spell = sp;
        used = n + 1;
    }
    return sp;
}

// The game's 5 level slots -> Lv1 / Lv2 / Lv3. Slots 0-2 have the same numbers in every
// table; one / two Power Ups give slots 3 / 4 (seen for the plain bolt, Thunder and Ice;
// with the Fire contract one Power Up takes Fire straight to slot 4).
static int WitchLevel(int slot) { return slot >= 4 ? 2 : slot == 3 ? 1 : 0; }

static void WitchShot(const uint8_t* atk, int sp, int* mode, int* slot)
{
    if (sp == WS_PLAIN) {
        *mode = *(const uint16_t*)(atk + 0x18C);
        *slot = *(const uint16_t*)(atk + 0x18A);
    } else {
        *mode = *(const int*)(atk + 0x180);
        *slot = *(const uint16_t*)(atk + 0x188);
    }
    if (*mode < 0 || *mode >= WM_COUNT) *mode = 0;  // e.g. Ice's lingering frost (type 3) counts as Basic
    if (*slot < 0) *slot = 0;
    if (*slot > 4) *slot = 4;
}

float WitchGameMul(int sp, int mode, int level)
{
    if (!g_base || sp < 0 || sp >= WS_COUNT) return 0;
    static const int SLOT[WL_COUNT] = { 0, 3, 4 };
    __try {
        if (sp == WS_HEAL) return g_haveHealOrig ? g_healOrig[5 * mode + SLOT[level]] : 0;
        return *(const float*)(G(WITCH_TABLES[sp]) + 36 * (5 * mode + SLOT[level]) + 0x14);
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 0; }
}

#define SURGE_LOG 0  // 1 = test builds: log the Witch's Dragon Surge and what she pays in DP
#define WITCH_HIT_LOG 0  // 1 = test builds: log Witch hits, heals and Regen (capped)
#if WITCH_HIT_LOG
static void NoteWitch(uint8_t* player);
#endif

// The Witch tab's multiplier for a hit by one of her attack objects (16.16), or 1.0.
static int32_t WitchFix(uint8_t* atk, bool solo, int gameDmg, int dmgBefore)
{
    __try {
        if (!atk || PlayerClass(atk) >= 0) return 65536;  // her body never hits
        int sp = WitchSpellOf(atk);
        if (sp < 0) return 65536;
#if WITCH_HIT_LOG
        NoteWitch(*(uint8_t**)(atk + 0x668));
#endif
        int32_t fix;
        int mode = 0, slot = 0;
        if (sp == WS_OWL) fix = g_owlFix[solo];
        else {
            WitchShot(atk, sp, &mode, &slot);
            fix = g_witchFix[solo][sp][mode][WitchLevel(slot)];
        }
#if WITCH_HIT_LOG
        static volatile LONG lines;
        if (InterlockedIncrement(&lines) <= 600) {
            float mul = 0;
            if (uint8_t* at = *(uint8_t**)(atk + 0x36C))
                if (uint8_t* e = *(uint8_t**)(at + 0x60)) mul = *(float*)(e + 0x14);
            uint8_t* owner = *(uint8_t**)(atk + 0x668);
            Log("witch hit: %s %s slot %d (%s) | f180=%d w188=%u w18A=%u w18C=%u | contract %d | game mul %.3f | "
                "damage %d -> %d, Witch tab x%.2f",
                sp == WS_OWL ? "Familiar" : WS_NAMES[sp], sp == WS_OWL ? "-" : WM_NAMES[mode], slot,
                sp == WS_OWL ? "-" : WL_NAMES[WitchLevel(slot)], *(int*)(atk + 0x180), *(uint16_t*)(atk + 0x188),
                *(uint16_t*)(atk + 0x18A), *(uint16_t*)(atk + 0x18C), owner ? owner[0xF5F] : -1, mul, gameDmg,
                Mul(dmgBefore, fix), fix / 65536.0);
        }
#endif
        return fix;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return 65536; }
}

#if WITCH_HIT_LOG
// Test builds: a Witch attack object touching a player (her Heal orbs?).
static void LogWitchOnPlayer(uint8_t* atk, int dmg)
{
    static volatile LONG lines;
    __try {
        if (!atk || PlayerClass(atk) >= 0 || *(int*)(atk + 0x18) != 3) return;
        if (PlayerClass(*(uint8_t**)(atk + 0x668)) != 3) return;
        if (InterlockedIncrement(&lines) > 200) return;
        int kind = -1, attr = -99;
        float power = 0, mul = 0;
        if (uint8_t* at = *(uint8_t**)(atk + 0x36C))
            if (uint8_t* e = *(uint8_t**)(at + 0x60)) {
                kind = *(int*)e; power = *(float*)(e + 8); attr = *(int*)(e + 0x10); mul = *(float*)(e + 0x14);
            }
        Log("witch on player: %s f180=%d w188=%u w18A=%u w18C=%u | entry kind=%d power=%.2f attr=%d mul=%.3f | value %d",
            RttiName(atk), *(int*)(atk + 0x180), *(uint16_t*)(atk + 0x188), *(uint16_t*)(atk + 0x18A),
            *(uint16_t*)(atk + 0x18C), kind, power, attr, mul, dmg);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}
#endif

// DT_* for a hit, or -1 for fixed damage (flag 8 alone). The game's damage dispatcher (0xCC4560)
// marks the path it took in the hit result's flags at +34h: 1 physical, 2 magic, 4 Holy. Weapon
// effects that move attacks to another path (MAGIC_WEAPON, PHYSICS_MAGIC) are already in it.
static int DamageType(const uint8_t* result)
{
    uint32_t f = *(const uint32_t*)(result + 0x34);
    return f & 1 ? DT_PHYSICAL : f & 2 ? DT_MAGIC : f & 4 ? DT_HOLY : -1;
}

// Final hit damage, before the popup and the HP loss. Players take K_TAKEN and
// their class's taken; enemies and bosses take K_DEALT and the attacker's
// class's dealt, all of it and for the hit's damage type; then the game's "at least 1"
// clamp. callerEbp is the hit handler's frame, which holds the attacker at [ebp-60h].
static int __stdcall HitDamage(uint8_t* target, const uint8_t* result, uint8_t* callerEbp)
{
    int dmg = *(const int*)(result + 0x24);
    bool solo = IsSolo();
    int c = PlayerClass(target);
    if (c >= 0) {
#if WITCH_HIT_LOG
        LogWitchOnPlayer(*(uint8_t**)(callerEbp - 0x60), dmg);
#endif
        dmg = Mul(Mul(dmg, g_fix[solo][K_TAKEN]), g_classFix[solo][1][c]);
    }
    else {
        int type = *(int*)(target + 0x18);
        if (type == 1 || type == 2) {
            int gameDmg = dmg;
            dmg = Mul(dmg, g_fix[solo][K_DEALT]);
            uint8_t* atk = *(uint8_t**)(callerEbp - 0x60);
            c = AttackerClass(atk);
            if (c >= 0) {
                static volatile LONG logged[CLS_COUNT][DT_COUNT + 1];
                int before = dmg;
                int t = DamageType(result);
                int32_t typeFix = t < 0 ? 65536 : g_classTypeFix[solo][t][c];
                dmg = Mul(dmg, Mul(g_classFix[solo][0][c], typeFix));  // (one rounding: 0.8 x 1.25 is exactly 1)
                if (!InterlockedExchange(&logged[c][t < 0 ? DT_COUNT : t], 1))
                    Log("class balance: first %s %s hit this session, %d -> %d (x%.2f all, x%.2f %s)", CLASS_NAMES[c],
                        t < 0 ? "fixed-damage" : DT_NAMES[t], before, dmg, g_classFix[solo][0][c] / 65536.0,
                        typeFix / 65536.0, t < 0 ? "fixed" : DT_NAMES[t]);
            }
            if (c == 3) dmg = Mul(dmg, WitchFix(atk, solo, gameDmg, dmg));  // Witch (and classes on her moves)
        }
    }
    return dmg < 1 ? 1 : dmg;
}

// EXP breakdown on the results screen: both bonus lines scaled, base is what's
// left of the (already scaled) total. Returns what vanilla leaves in eax.
static int __stdcall ExpSplit(uint8_t* quest, uint8_t* res)
{
    int a = Scale(K_EXP, *(int*)(quest + 0x540C));
    int b = Scale(K_EXP, *(int*)(quest + 0x5410));
    *(int*)(res + 0x3020) = a;
    *(int*)(res + 0x3024) = b;
    *(int*)(res + 0x301C) = *(int*)(res + 0x3008) - a - b;
    return b;
}

// Enemy spawn: lower HP-per-VIT (0 = the game's default 25) and the flat HP add.
static int __stdcall SpawnHp(uint8_t* actor, int* flat, int perVit)
{
    int type = *(int*)(actor + 0x18);
    if (type != 1 && type != 2) return perVit;
    bool solo = IsSolo();
    int32_t m = g_fix[solo][type == 2 ? K_BOSS_HP : K_ENEMY_HP];
    if (m == 65536) return perVit;
    if (!perVit) perVit = 25;
    perVit = Mul(perVit, m);
    *flat = Mul(*flat, m);
    return perVit < 1 ? 1 : perVit;
}

// ---- stubs ----
// Player AddHp (vtable slot 33): scale HP loss that didn't come through the
// hit path (already scaled there), then continue into the real AddHp.
#if WITCH_HIT_LOG
// Test builds: every HP gain of a player, with the code that asked for it, to find
// where the Witch's Heal decides its amount.
static void __stdcall LogHeal(uint8_t* player, int delta, uintptr_t ret)
{
    static volatile LONG lines;
    if (InterlockedIncrement(&lines) > 300) return;
    int c = PlayerClass(player);
    Log("heal: %s +%d HP (from %#x)", c >= 0 ? CLASS_NAMES[c] : "?", delta, (unsigned)(ret - g_base + 0x400000));
}
#endif

#if WITCH_HIT_LOG
// Test builds: find the code that heals the Witch. A hardware watchpoint (debug
// register 0) on her HP (status +80h) traps every write on the game thread; when HP
// goes up, the writer's address and its two callers go into a small queue that the
// mod thread logs. Armed once she first hits something (that gives us her object
// and the game thread).
static volatile uint8_t* g_watchPlayer;
static volatile DWORD g_watchThread;
static volatile int* g_hpAddr;
static volatile LONG g_armed;
static int g_lastHp = -1;
struct HealEvent { int before, after; uintptr_t eip, ret1, ret2; };
static HealEvent g_heals[64];
static volatile LONG g_healHead, g_healTail;

static uintptr_t Pref(uintptr_t a) { return a ? a - g_base + 0x400000 : 0; }

static LONG CALLBACK WatchHandler(EXCEPTION_POINTERS* ep)
{
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    CONTEXT* c = ep->ContextRecord;
    if (!(c->Dr6 & 1)) return EXCEPTION_CONTINUE_SEARCH;
    c->Dr6 = 0;
    int hp = *g_hpAddr;
    if (g_lastHp >= 0 && hp > g_lastHp) {
        LONG h = g_healHead;
        if (h - g_healTail < 64) {
            HealEvent& e = g_heals[h & 63];
            e.before = g_lastHp;
            e.after = hp;
            e.eip = c->Eip;
            e.ret1 = e.ret2 = 0;
            __try {
                uintptr_t ebp = c->Ebp;
                e.ret1 = *(uintptr_t*)(ebp + 4);
                e.ret2 = *(uintptr_t*)(*(uintptr_t*)ebp + 4);
            } __except (EXCEPTION_EXECUTE_HANDLER) {}
            g_healHead = h + 1;
        }
    }
    g_lastHp = hp;
    return EXCEPTION_CONTINUE_EXECUTION;
}

// Called from the hit hook (game thread) with the Witch's player object. A new area
// makes a new player object, so the watched address is re-checked on every hit.
static volatile int* g_wantAddr;
static void NoteWitch(uint8_t* player)
{
    if (!player) return;
    using CastFn = void*(__fastcall*)(void*, void*);
    __try {
        void* a = ((CastFn)G(0x7B3150))(*(void**)(player + 0x39C), nullptr);
        uint8_t* st = a ? (uint8_t*)((CastFn)G(0x7B2040))(a, nullptr) : nullptr;
        if (!st || (int*)(st + 0x80) == g_wantAddr) return;
        g_watchThread = GetCurrentThreadId();
        g_wantAddr = (int*)(st + 0x80);
        g_watchPlayer = player;
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Mod thread: arm the watchpoint once, and log queued heals.
void HealWatchPoll()
{
    if (g_wantAddr && g_wantAddr != g_hpAddr) {
        if (!g_armed) {
            g_armed = 1;
            AddVectoredExceptionHandler(1, WatchHandler);
        }
        bool ok = false;
        HANDLE t = OpenThread(THREAD_GET_CONTEXT | THREAD_SET_CONTEXT | THREAD_SUSPEND_RESUME, FALSE, g_watchThread);
        if (t && SuspendThread(t) != (DWORD)-1) {
            g_hpAddr = g_wantAddr;
            g_lastHp = *g_hpAddr;
            CONTEXT c{};
            c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(t, &c)) {
                c.Dr0 = (DWORD)(uintptr_t)g_hpAddr;
                c.Dr7 = (c.Dr7 & ~0x000F0003u) | 1u | (1u << 16) | (3u << 18);  // L0, write, 4 bytes
                ok = SetThreadContext(t, &c) != 0;
            }
            ResumeThread(t);
        }
        if (t) CloseHandle(t);
        Log(ok ? "heal watch: watching the Witch's HP (%d)" : "heal watch: could not set the watchpoint (%d)", g_lastHp);
    }
    while (g_healTail != g_healHead) {
        HealEvent e = g_heals[g_healTail & 63];
        g_healTail++;
        Log("heal watch: HP %d -> %d (+%d) by code at %#x, called from %#x, from %#x", e.before, e.after,
            e.after - e.before, (unsigned)Pref(e.eip), (unsigned)Pref(e.ret1), (unsigned)Pref(e.ret2));
    }
}
#else
void HealWatchPoll() {}
#endif

#if WITCH_HIT_LOG
// Test builds: the game's healing-effect apply (0xCBBE10; thiscall on the HP status,
// HP at +80h, max +84h; [this+78h] = the effect, its record at +80h = { fixed, % of
// max HP }). Every heal goes through it (the HP watchpoint showed it), but it also
// runs for effects that heal nothing, so only calls that raise HP are logged, with
// the effect's record and any game objects it points to.
static const uint32_t APPLY_HEAL = 0xCBBE10;
using ApplyHealFn = void(__fastcall*)(uint8_t*, void*);
static ApplyHealFn o_applyHeal;

static const char* ObjName(uintptr_t p)
{
    __try {
        if (p < 0x10000 || (p & 3)) return nullptr;
        uintptr_t vt = *(uintptr_t*)p;
        if (vt < g_base || vt > g_base + 0x3000000) return nullptr;
        const char* nm = RttiName((void*)p);
        return nm[0] == '.' && nm[1] == '?' ? nm : nullptr;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return nullptr; }
}

static void __fastcall h_applyHeal(uint8_t* st, void* edx)
{
    int before = -1;
    int rec[48] = {};
    uint8_t* e = nullptr;
    __try {
        before = *(int*)(st + 0x80);
        e = *(uint8_t**)(st + 0x78);
        if (e) memcpy(rec, e + 0x80, sizeof rec);  // the game clears it while applying
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    o_applyHeal(st, edx);
    static volatile LONG lines;
    __try {
        int after = *(int*)(st + 0x80);
        if (after <= before || InterlockedIncrement(&lines) > 100) return;
        Log("heal: +%d (HP %d -> %d of %d)", after - before, before, after, *(int*)(st + 0x84));
        for (int i = 0; i < 48; i += 8)
            Log("heal:   rec+%02X: %08x %08x %08x %08x %08x %08x %08x %08x", i * 4, rec[i], rec[i + 1], rec[i + 2],
                rec[i + 3], rec[i + 4], rec[i + 5], rec[i + 6], rec[i + 7]);
        for (int i = 0; i < 48; i++)
            if (const char* nm = ObjName((uintptr_t)rec[i])) Log("heal:   rec+%02X -> %s", i * 4, nm);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

// Test builds: cAppend_Regene's "set power" (vtable +0Ch, 0xA8E320; thiscall,
// 3 args, power = per-mille of max HP per 2-second tick, kept at +38h). Logs the
// power and what the other two arguments point to, to see who cast the regen.
static const uint32_t REGEN_SET = 0xA8E320;
using RegenSetFn = void(__fastcall*)(uint8_t*, void*, int, uintptr_t, uintptr_t);
static RegenSetFn o_regenSet;
static void __fastcall h_regenSet(uint8_t* self, void* edx, int power, uintptr_t a2, uintptr_t a3)
{
    uintptr_t ret = (uintptr_t)_ReturnAddress();
    o_regenSet(self, edx, power, a2, a3);
    static volatile LONG lines;
    if (InterlockedIncrement(&lines) > 100) return;
    __try {
        const char* n2 = ObjName(a2);
        const char* n3 = ObjName(a3);
        int c2 = n2 ? PlayerClass((void*)a2) : -1, c3 = n3 ? PlayerClass((void*)a3) : -1;
        int o2 = -1, o3 = -1;
        if (n2 && c2 < 0 && *(int*)(a2 + 0x18) == 3) o2 = PlayerClass(*(void**)(a2 + 0x668));
        if (n3 && c3 < 0 && *(int*)(a3 + 0x18) == 3) o3 = PlayerClass(*(void**)(a3 + 0x668));
        const char* me = ObjName((uintptr_t)self);
        Log("regen: %s power %d (%d/1000 of max HP per tick) from %#x | arg2 %#x %s %s%s | arg3 %#x %s %s%s",
            me ? me : "?", (int16_t)power, *(int16_t*)(self + 0x38), (unsigned)Pref(ret),
            (unsigned)a2, n2 ? n2 : "", c2 >= 0 ? CLASS_NAMES[c2] : "", o2 >= 0 ? CLASS_NAMES[o2] : "",
            (unsigned)a3, n3 ? n3 : "", c3 >= 0 ? CLASS_NAMES[c3] : "", o3 >= 0 ? CLASS_NAMES[o3] : "");
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
}

void HealLogInit()
{
    Log(HookAt(APPLY_HEAL, h_applyHeal, (void**)&o_applyHeal) ? "heal log hook installed" : "heal log hook failed");
    Log(HookAt(REGEN_SET, h_regenSet, (void**)&o_regenSet) ? "regen log hook installed" : "regen log hook failed");
}
#else
void HealLogInit() {}
#endif

static __declspec(naked) void __stdcall HpStub()
{
    __asm {
#if WITCH_HIT_LOG
        mov eax, [esp + 4]
        test eax, eax
        jle nolog
        push ecx
        push dword ptr [esp + 4]    ; return address
        push eax
        push ecx
        call LogHeal
        pop ecx
    nolog:
#endif
        mov eax, [esp]
        cmp eax, g_hitAddHpRet
        je go
        mov eax, [esp + 4]
        test eax, eax
        jns go
        push ecx
        push eax
        push K_TAKEN
        call Scale
        pop ecx
        mov [esp + 4], eax
    go:
        jmp dword ptr [g_addHp]
    }
}

// Replaces the min-1 clamp at the end of the damage finalizer (ebx = hit result, [ebp-10h] = target).
static __declspec(naked) void DmgStub()
{
    __asm {
        push eax
        push ecx
        push edx
        push dword ptr [ebp]
        push ebx
        push dword ptr [ebp - 10h]
        call HitDamage
        mov [ebx + 24h], eax
        pop edx
        pop ecx
        pop eax
        ret
    }
}

// Replaces mov ecx,[edi+446Ch] (quest EXP total).
static __declspec(naked) void ExpTotalStub()
{
    __asm {
        push eax
        push edx
        push dword ptr [edi + 446Ch]
        push K_EXP
        call Scale
        mov ecx, eax
        pop edx
        pop eax
        ret
    }
}

// Replaces the EXP breakdown block (edi = quest, esi = results); the site adds 154h to edi after.
static __declspec(naked) void ExpSplitStub()
{
    __asm {
        push ecx
        push edx
        push esi
        push edi
        call ExpSplit
        pop edx
        pop ecx
        ret
    }
}

// Replaces mov eax,[ebp+8] ; add [ecx+4170h],eax (in-quest AddGold), skipping the clear bonus.
static __declspec(naked) void GoldStub()
{
    __asm {
        push ecx
        push edx
        mov eax, [ebp + 8]
        mov edx, [ebp + 4]
        cmp edx, g_bonusRet
        je skip
        push eax
        push K_GOLD
        call Scale
    skip:
        pop edx
        pop ecx
        add [ecx + 4170h], eax
        ret
    }
}

// Replaces mov [ebx+5408h],eax (quest clear gold bonus).
static __declspec(naked) void BonusStub()
{
    __asm {
        push ecx
        push edx
        push eax
        push K_GOLD
        call Scale
        pop edx
        pop ecx
        mov [ebx + 5408h], eax
        ret
    }
}

// Replaces push [ebp+2Ch] ; mov ecx,edi at the start of the spawn status setup
// (esi = actor, ebx = HP per VIT, [ebp+20h] = flat HP add).
static __declspec(naked) void SpawnStub()
{
    __asm {
        push eax
        push ecx
        push edx
        lea eax, [ebp + 20h]
        push ebx
        push eax
        push esi
        call SpawnHp
        mov ebx, eax
        pop edx
        pop ecx
        pop eax
        push dword ptr [esp]        ; return address, twice
        push eax
        mov eax, [ebp + 2Ch]
        mov [esp + 8], eax          ; lower copy becomes the replaced push
        pop eax
        mov ecx, edi
        ret
    }
}

// Every DP gain is multiplied by the player's "DP gain %" (+100Ch, 100 = normal): hits, the slow
// refill and pickups read it at the four sites below. The stubs hand back the Witch's scaled
// value and keep every other register (the game has floats in use there).
static int __stdcall DpGainC(uint8_t* pl)
{
    int pct = *(int*)(pl + 0x100C);
    int32_t fix = g_dpGainFix[ModIsSolo()];
    if (fix == 65536 || PlayerClass(pl) != 3) return pct;
    return (int)(((int64_t)pct * fix + 32768) >> 16);
}

#define GAIN_STUB(name, player, keep, result, after) \
    static __declspec(naked) void name() { \
        __asm push eax \
        __asm push keep \
        __asm sub esp, 128 \
        __asm movups [esp], xmm0 \
        __asm movups [esp + 16], xmm1 \
        __asm movups [esp + 32], xmm2 \
        __asm movups [esp + 48], xmm3 \
        __asm movups [esp + 64], xmm4 \
        __asm movups [esp + 80], xmm5 \
        __asm movups [esp + 96], xmm6 \
        __asm movups [esp + 112], xmm7 \
        __asm push player \
        __asm call DpGainC \
        __asm mov result, eax \
        __asm movups xmm0, [esp] \
        __asm movups xmm1, [esp + 16] \
        __asm movups xmm2, [esp + 32] \
        __asm movups xmm3, [esp + 48] \
        __asm movups xmm4, [esp + 64] \
        __asm movups xmm5, [esp + 80] \
        __asm movups xmm6, [esp + 96] \
        __asm movups xmm7, [esp + 112] \
        __asm add esp, 128 \
        __asm pop keep \
        __asm pop eax \
        __asm imul result, result, after \
        __asm ret \
    }
GAIN_STUB(GainRefillStub, edi, edx, ecx, 20000)  // imul ecx,[edi+100Ch],4E20h
GAIN_STUB(GainDamageStub, ebx, edx, ecx, 1)      // mov ecx,[ebx+100Ch]
GAIN_STUB(GainHitStub, edi, edx, ecx, 1)         // mov ecx,[edi+100Ch]
GAIN_STUB(GainFixedStub, ecx, ecx, edx, 50000)   // imul edx,[ecx+100Ch],0C350h

static const Site SITES[] = {
    { 0xD69839, "698f0c100000204e0000", (void*)GainRefillStub },
    { 0xD72957, "8b8b0c100000", (void*)GainDamageStub },
    { 0xD787CC, "8b8f0c100000", (void*)GainHitStub },
    { 0xD78870, "69910c10000050c30000", (void*)GainFixedStub },
    { 0xCC6941, "837b24017d07c7432401000000", (void*)DmgStub },
    { 0xC8FAB9, "8b8f6c440000", (void*)ExpTotalStub },
    { 0xC8FB53, "8b86083000002b87105400002b870c54000089861c3000008b870c540000"
                "8986203000008b871054000081c754010000898624300000", (void*)ExpSplitStub },
    { 0xC90880, "8b4508018170410000", (void*)GoldStub },
    { 0xC8E642, "898308540000", (void*)BonusStub },
    { 0xCC2F18, "ff752c8bcf", (void*)SpawnStub },
};

static int Unhex(const char* h, uint8_t* out)
{
    int n = 0;
    for (; h[0] && h[1]; h += 2) {
        auto nib = [](char c) { return c <= '9' ? c - '0' : (c | 0x20) - 'a' + 10; };
        out[n++] = (uint8_t)(nib(h[0]) << 4 | nib(h[1]));
    }
    return n;
}

static void Write(uintptr_t at, const void* src, size_t n)
{
    DWORD old;
    VirtualProtect((void*)at, n, PAGE_EXECUTE_READWRITE, &old);
    memcpy((void*)at, src, n);
    VirtualProtect((void*)at, n, old, &old);
    FlushInstructionCache(GetCurrentProcess(), (void*)at, n);
}

static const char* DropName(int i)
{
    return (const char*)G(DROP_POOL) + *(uint32_t*)(G(DROP_TABLE) + DROP_SIZE * i);
}

// Starts of the functions hooked with MinHook (unlocks), up to the
// first relocated operand. Steam's wrapper decrypts the code while our thread
// is already polling, so every one of these must be checked, not just SITES.
static const struct { uint32_t va; const char* orig; } HOOKED[] = {
    { 0xC92540, "558bec518b450883f8050f87" }, { 0xC92630, "558bec83ec088b814c440000" },
    { 0xABCAE0, "558bec6aff68" },
    { 0xCC6670, "558bec8b4d08" },  // Witch Regen strength
    { 0xD78610, "558bec568bf1" },  // DP spend (Dragon Surge)
    { 0xD78560, "558bec568bf1" },  // DP check (Dragon Surge)
    { 0xD23970, "558bec6aff68" },  // Dragon Surge move
    { 0xD1C250, "558bec51568bf1" },  // may Dragon Surge start?
#if WITCH_HIT_LOG
    { 0xCBBE10, "558bec83ec1c" },  // heal log (test builds)
    { 0xA8E320, "558bec668b4508" },  // regen log (test builds)
#endif
};

bool CodeReady()
{
    g_base = (uintptr_t)GetModuleHandleA(nullptr);
    uint8_t buf[64];
    for (auto& s : SITES) {
        int n = Unhex(s.orig, buf);
        if (memcmp((void*)G(s.va), buf, n)) return false;
    }
    for (auto& h : HOOKED) {
        int n = Unhex(h.orig, buf);
        // A jump here means another mod (the content mod) hooked it first;
        // MinHook chains onto it, so both hooks keep working.
        if (memcmp((void*)G(h.va), buf, n) && *(uint8_t*)G(h.va) != 0xE9) return false;
        // The wrapper also leaves the code writable-only until it's done; MinHook
        // refuses non-executable targets, so wait for the protection to come back.
        MEMORY_BASIC_INFORMATION mbi;
        if (!VirtualQuery((void*)G(h.va), &mbi, sizeof mbi) ||
            !(mbi.Protect & (PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
            return false;
    }
    return true;
}

bool PatchGame()
{
    // Verify everything first so a mismatch changes nothing.
    if (!CodeReady()) {
        Log("game code is not what the mod expects (still using a patched game.exe?); mod disabled");
        return false;
    }
    uint8_t buf[64];
    for (uint32_t vt : PLAYER_VTABLES)
        if (*(uintptr_t*)G(vt + 33 * 4) != G(ADD_HP)) {
            Log("player vtable %#x unexpected; mod disabled", vt);
            return false;
        }
    if (strcmp(DropName(0), "DROP_1_0_0_N9") || strcmp(DropName(DROP_COUNT - 1), "DROP_e_7_7_R255")) {
        Log("drop table check failed; mod disabled");
        return false;
    }

    g_addHp = G(ADD_HP);
    g_hitAddHpRet = G(HIT_ADDHP_RET);
    g_bonusRet = G(BONUS_ADDGOLD_RET);

    for (auto& s : SITES) {
        int n = Unhex(s.orig, buf);
        uint8_t code[64];
        memset(code, 0x90, n);
        code[0] = 0xE8;
        *(int32_t*)(code + 1) = (int32_t)((uintptr_t)s.stub - (G(s.va) + 5));
        if (s.va == 0xC8FB53)  // EXP split: keep add edi,154h after the call
            memcpy(code + 5, "\x81\xc7\x54\x01\x00\x00", 6);
        Write(G(s.va), code, n);
    }
    uintptr_t stub = (uintptr_t)HpStub;
    for (uint32_t vt : PLAYER_VTABLES)
        Write(G(vt + 33 * 4), &stub, 4);

    for (int i = 0; i < DROP_COUNT; i++) {
        uint8_t* e = (uint8_t*)G(DROP_TABLE) + DROP_SIZE * i;
        g_rareOrig[i] = e[4] == 1 ? e[5] : 0;
    }
    ApplyDrops(true);
    Log("patched %d code sites and %d player vtables", (int)(sizeof SITES / sizeof *SITES), (int)(sizeof PLAYER_VTABLES / 4));
    return true;
}

void ApplyDrops(bool solo)
{
    int32_t m = g_fix[solo][K_RARE];
    static int32_t lastM = -1;
    if (m == lastM) return;
    lastM = m;
    int changed = 0;
    DWORD old;
    uint8_t* t = (uint8_t*)G(DROP_TABLE);
    VirtualProtect(t, DROP_SIZE * DROP_COUNT, PAGE_READWRITE, &old);
    for (int i = 0; i < DROP_COUNT; i++) {
        if (!g_rareOrig[i]) continue;
        int v = (int)(((int64_t)g_rareOrig[i] * m + 32768) >> 16);
        int cap = g_rareOrig[i] > 100 ? g_rareOrig[i] : 100;  // never push a chance past 100 (or above its own value if it already is)
        uint8_t nv = (uint8_t)(v > cap ? cap : v);
        if (nv != g_rareOrig[i]) changed++;
        t[DROP_SIZE * i + 5] = nv;
    }
    VirtualProtect(t, DROP_SIZE * DROP_COUNT, old, &old);
    Log("rare drops for %s profile: %d tables changed", solo ? "solo" : "co-op", changed);
}

// The Heal rows go into the game's heal table (its entries' power floats), since a
// heal arrives at the player as a plain amount with no trace of where it came from.
// Only the Witch's Heal uses this table. The originals are kept so x1.0 restores them.
void ApplyHeals(bool solo)
{
    float* orig = g_healOrig;
    static int32_t last[15];
    if (!g_base) return;
    float* t[15];
    for (int i = 0; i < 15; i++) t[i] = (float*)(G(HEAL_TABLE) + 36 * i + 0x08);
    if (!g_haveHealOrig) {
        if (*t[0] <= 0) return;  // filled at start-up; not yet
        for (int i = 0; i < 15; i++) orig[i] = *t[i];
        g_haveHealOrig = true;
        for (int32_t& l : last) l = -1;
    }
    static const int LEVEL_OF_SLOT[5] = { 0, 0, 0, 1, 2 };
    int changed = 0;
    for (int i = 0; i < 15; i++) {
        int32_t fix = g_witchFix[solo][WS_HEAL][i / 5][LEVEL_OF_SLOT[i % 5]];
        if (fix == last[i]) continue;
        last[i] = fix;
        *t[i] = (float)(orig[i] * (fix / 65536.0));  // bss, already writable
        changed++;
    }
    if (changed) Log("heal table for %s profile: %d entries set", solo ? "solo" : "co-op", changed);
}

// Regen: a regen projectile (cPshWork03 with +180h = 2) hitting a player gives it a
// cAppend_Regene whose power comes from 0xCC6670(projectile): (bonus% + 100) x 30 / 100,
// i.e. 30 = 3% of max HP every 2 s (seen in game for both the Witch and the Oracle).
// Scaled here when the projectile is the Witch's, so the Oracle's Regen stays as it is.
static const uint32_t REGEN_POWER = 0xCC6670;
using RegenPowerFn = int(__stdcall*)(uint8_t*);
static RegenPowerFn o_regenPower;
static int __stdcall RegenPowerScaled(uint8_t* atk, int p)
{
    if (p <= 0) return p;
    __try {
        if (PlayerClass(*(void**)(atk + 0x668)) != 3) return p;  // Witch (and classes on her moves)
        int32_t fix = g_regenFix[ModIsSolo()];
        int v = (int)(((int64_t)p * fix + 32768) >> 16);
        if (v < 1) v = 1;
        if (v > 210) v = 210;  // the game's own cap
#if WITCH_HIT_LOG
        Log("regen: Witch Regen power %d -> %d", p, v);
#endif
        return v;
    } __except (EXCEPTION_EXECUTE_HANDLER) { return p; }
}

// The caller (0xCC6FA7..0xCC6FB8) computes Regen's duration first and keeps that
// float in xmm0 across this call; the game's function never touches xmm0, but C++
// code may. So the hook saves and restores xmm0 itself, or Regen ends at once.
static __declspec(naked) int __stdcall h_regenPower(uint8_t*)
{
    __asm {
        sub esp, 16
        movups [esp], xmm0
        push dword ptr [esp + 20]   // atk
        call dword ptr [o_regenPower]
        push eax                    // p
        push dword ptr [esp + 24]   // atk
        call RegenPowerScaled
        movups xmm0, [esp]
        add esp, 16
        ret 4
    }
}

// Dragon Surge (see the research notes, section 17): the Witch's byte +1068h = surging,
// +1069h = the prepared spell was chanted while surging (kept after casting). DP at
// player +70Ch, 100000 = 1 DP. The game pays DP through 0xD78610(amount, perTime) and asks
// through 0xD78560(amount, perTime) (thiscall on the player); Surge's drain asks and pays
// 1000 x frame time every frame from 0xD23E04 / 0xD23E1A; a cast while surging pays from
// 0xD21DD9; the drain stops when the ask from 0xD23E04 says no. coActionDragonInput
// (0xD23970) is the move that starts it (its state +18h is 0 on the first call), after
// 0xD1C250 allowed it (1 DP, no spell prepared, cooldown over). Pressing it again ends Surge.
// The wrappers keep xmm2-7: the game's functions leave them alone, so callers may rely on it.
static const uint32_t DP_SPEND = 0xD78610, DP_CHECK = 0xD78560, SURGE_MOVE = 0xD23970, SURGE_MAY = 0xD1C250;
using DpFn = int(__fastcall*)(uint8_t*, void*, int, int);
static DpFn o_dpSpend, o_dpCheck, o_surgeMove;
using SurgeMayFn = int(__fastcall*)(uint8_t*, void*);
static SurgeMayFn o_surgeMay;

// The return addresses that make a DP payment or question one of Surge's.
enum { AT_DRAIN_ASK = 0xD23E09, AT_DRAIN_PAY = 0xD23E1F, AT_CAST_PAY = 0xD21DDE };

static int SurgeAmount(uint32_t at, int amount)
{
    int32_t fix = at == AT_CAST_PAY ? g_surgeCastFix[ModIsSolo()]
                  : at == AT_DRAIN_PAY || at == AT_DRAIN_ASK ? g_surgeDrainFix[ModIsSolo()] : 65536;
    return fix == 65536 ? amount : (int)(((int64_t)amount * fix + 32768) >> 16);
}

#if SURGE_LOG
static double Dp(const uint8_t* pl) { return *(const int*)(pl + 0x70C) / 100000.0; }

static struct {
    uint8_t* pl;           // the Witch being watched
    bool on;               // drain running
    int frames;            // drain payments
    int drained;           // DP units taken by the drain
    int casts, castPaid;   // spells paid for during this Surge
    double startDp;
    ULONGLONG startTick;
} g_surge;

static void SurgeEnd(const char* why)
{
    if (!g_surge.on) return;
    g_surge.on = false;
    double secs = (GetTickCount64() - g_surge.startTick) / 1000.0;
    Log("surge: ended (%s) after %d drain frames, %.1f s | drain %.2f DP (%.0f units a frame, %.2f DP/s) | "
        "%d casts for %.2f DP | DP %.2f -> %.2f",
        why, g_surge.frames, secs, g_surge.drained / 100000.0,
        g_surge.frames ? (double)g_surge.drained / g_surge.frames : 0.0,
        secs > 0 ? g_surge.drained / 100000.0 / secs : 0.0, g_surge.casts, g_surge.castPaid / 100000.0,
        g_surge.startDp, g_surge.pl ? Dp(g_surge.pl) : 0.0);
}

#endif

static int __stdcall DpSpendC(uint8_t* pl, int amount, int perTime, uintptr_t ret)
{
    uint32_t at = (uint32_t)(ret - g_base + 0x400000);
    amount = SurgeAmount(at, amount);
#if !SURGE_LOG
    o_dpSpend(pl, nullptr, amount, perTime);
    return 0;
#else
    int before = -1;
    bool witch = false;
    __try {
        witch = PlayerClass(pl) == 3;
        if (witch) before = *(int*)(pl + 0x70C);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    o_dpSpend(pl, nullptr, amount, perTime);
    if (!witch) return 0;
    __try {
        int paid = before - *(int*)(pl + 0x70C);
        if (at == AT_DRAIN_PAY) {
            if (!g_surge.on || g_surge.pl != pl) {
                SurgeEnd("new drain");
                g_surge = {};
                g_surge.pl = pl;
                g_surge.on = true;
                g_surge.startDp = before / 100000.0;
                g_surge.startTick = GetTickCount64();
                Log("surge: drain started, DP %.2f, first payment %d units (asked %d x frame time)",
                    before / 100000.0, paid, amount);
            }
            g_surge.frames++;
            g_surge.drained += paid;
            return 0;
        }
        uint32_t f4c = *(uint32_t*)(pl + 0xF4C);
        const char* what = at == 0xD21DDE ? "cast while surging" : "other DP payment";
        if (at == 0xD21DDE && g_surge.on) { g_surge.casts++; g_surge.castPaid += paid; }
        static volatile LONG lines;
        if (InterlockedIncrement(&lines) > 300) return 0;
        Log("surge: %s from %#x: asked %d%s, paid %.2f DP (DP %.2f -> %.2f) | surging %d kept %d | "
            "contract %d | spell +1070h %d +1074h %d +1078h %d +107Ch %d | weapon %d | DP-save flags %d%d",
            what, at, amount, perTime ? " x frame time" : "", paid / 100000.0, before / 100000.0, Dp(pl),
            pl[0x1068], pl[0x1069], pl[0xF5F], *(int*)(pl + 0x1070), *(int*)(pl + 0x1074),
            *(int*)(pl + 0x1078), *(int*)(pl + 0x107C), pl[0xFFC], (f4c >> 20) & 1, (f4c >> 21) & 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
    return 0;
#endif
}

static int __stdcall DpCheckC(uint8_t* pl, int amount, int perTime, uintptr_t ret)
{
    uint32_t at = (uint32_t)(ret - g_base + 0x400000);
    int ok = o_dpCheck(pl, nullptr, SurgeAmount(at, amount), perTime) & 0xFF;
    if (at != AT_DRAIN_ASK) return ok;
    // With little or no drain the game's question is always answered yes: Surge must still end at
    // 0 DP, or spells would be free from then on. (+721h = the game's own "DP is free".)
    if (ok && !pl[0x721] && *(int*)(pl + 0x70C) <= 0) ok = 0;
#if SURGE_LOG
    if (!ok && g_surge.pl == pl) SurgeEnd("out of DP");
#endif
    return ok;
}

// Starting costs g_surgeStart on top of the 1 DP the game asks for, so there is DP left to surge on.
static int __fastcall h_surgeMay(uint8_t* pl, void* edx)
{
    int ok = o_surgeMay(pl, edx) & 0xFF;
    int cost = g_surgeStart[ModIsSolo()];
    return ok && cost > 0 ? o_dpCheck(pl, nullptr, 100000 + cost, 0) & 0xFF : ok;
}

static int __stdcall SurgeMoveC(uint8_t* pl, int a1, int a2, uintptr_t)
{
    // First call of the move: take the starting cost, on the player's own machine only (vtable
    // +1DCh, as the game does for the drain).
    int cost = g_surgeStart[ModIsSolo()];
    if (cost > 0 && a2 && *(int*)(a2 + 0x18) == 0) {
        using LocalFn = int(__fastcall*)(uint8_t*, void*);
        if ((*(LocalFn*)(*(uintptr_t*)pl + 0x1DC))(pl, nullptr) & 0xFF) o_dpSpend(pl, nullptr, cost, 0);
    }
#if SURGE_LOG
    __try {
        if (a2 && *(int*)(a2 + 0x18) == 0 && PlayerClass(pl) == 3) {
            SurgeEnd("Surge pressed again");
            uint32_t f4c = *(uint32_t*)(pl + 0xF4C);
            Log("surge: Dragon Surge pressed, DP %.2f | contract %d | weapon %d | DP-save flags %d%d",
                Dp(pl), pl[0xF5F], pl[0xFFC], (f4c >> 20) & 1, (f4c >> 21) & 1);
        }
    } __except (EXCEPTION_EXECUTE_HANDLER) {}
#endif
    return o_surgeMove(pl, nullptr, a1, a2);
}

// thiscall(player, a, b), ret 8 -> C(player, a, b, return address); eax kept from C.
#define DP_WRAPPER(name, cfn) \
    static __declspec(naked) void name() { \
        __asm sub esp, 96 \
        __asm movups [esp], xmm2 \
        __asm movups [esp + 16], xmm3 \
        __asm movups [esp + 32], xmm4 \
        __asm movups [esp + 48], xmm5 \
        __asm movups [esp + 64], xmm6 \
        __asm movups [esp + 80], xmm7 \
        __asm push dword ptr [esp + 96] \
        __asm push dword ptr [esp + 108] \
        __asm push dword ptr [esp + 108] \
        __asm push ecx \
        __asm call cfn \
        __asm movups xmm2, [esp] \
        __asm movups xmm3, [esp + 16] \
        __asm movups xmm4, [esp + 32] \
        __asm movups xmm5, [esp + 48] \
        __asm movups xmm6, [esp + 64] \
        __asm movups xmm7, [esp + 80] \
        __asm add esp, 96 \
        __asm ret 8 \
    }
DP_WRAPPER(h_dpSpend, DpSpendC)
DP_WRAPPER(h_dpCheck, DpCheckC)
DP_WRAPPER(h_surgeMove, SurgeMoveC)

bool WitchHooksInit()
{
    bool ok = HookAt(REGEN_POWER, h_regenPower, (void**)&o_regenPower);
    Log(ok ? "Witch Regen hook installed" : "Witch Regen hook failed");
    bool surge = HookAt(DP_SPEND, (void*)h_dpSpend, (void**)&o_dpSpend) &&
                 HookAt(DP_CHECK, (void*)h_dpCheck, (void**)&o_dpCheck) &&
                 HookAt(SURGE_MOVE, (void*)h_surgeMove, (void**)&o_surgeMove) &&
                 HookAt(SURGE_MAY, (void*)h_surgeMay, (void**)&o_surgeMay);
    Log(surge ? "Dragon Surge hooks installed" : "Dragon Surge hooks failed");
    ok = ok && surge;
    return ok;
}

