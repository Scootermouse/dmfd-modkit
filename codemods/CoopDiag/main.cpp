// Co-op Diagnostics: records how enemies and bosses stay in sync online, so co-op problems
// (boss HP differing between players, snapping, frame drops) can be measured instead of guessed.
// It only reads: nothing the game does is changed, so one player can run it alone.
//
// What it records (docs/coop-sync-research.md has the background):
//  - every network message sent and received, by type, per second; stale messages (an older
//    ownership counter than the enemy's) and messages that had to wait a frame;
//  - for bosses: every HP change with the path that made it (a hit worked out on this PC, a hit
//    another PC sent as EmDamageInfo, or something else), owner changes, the owner lock, and the
//    HP a boss still showed if another PC's message killed it;
//  - for ordinary enemies: the same, as counts;
//  - frame times (average, worst, hitches).
// It never records player names, Steam ids or folder paths; network ids are only logged as a short
// hash (the same on every PC, so two players' logs can be matched). Lines go to mod.log; "Save
// report" in the menu writes a summary there and to its own file. Counts start over on joining a room.
#include "../common/modbase.h"
#include <cstdio>
#include <cstdarg>
#include <cstring>
#include <intrin.h>
#include <string>
#include <vector>
#include <unordered_map>
#include <algorithm>
#include "imgui.h"

const char MOD_NAME_STR[] = "Co-op Diagnostics";
const char MOD_VERSION_STR[] = "0.3";

// ---- game addresses (at the exe's preferred base) ----
static const uint32_t GET_APP = 0x7C9770;      // cdecl() -> app
static const uint32_t ACTOR_MGR = 0xD83C00;    // thiscall(app) -> actor manager (network id map at +70h)
static const uint32_t ID_FIND = 0xA56E50;      // thiscall(map, node** out, uint32_t key[2]) -> out
static const uint32_t MSG_SEND = 0xD86190;     // thiscall(app, id lo, id hi, int counter, data, size)
static const uint32_t MSG_PULL = 0xD86E80;     // thiscall(app, msg** out, id lo, id hi): next waiting for that actor
static const uint32_t MY_INDEX = 0x7A81A0;     // cdecl() -> this PC's player index (0..3)
static const uint32_t ADD_HP = 0xCC1570;       // thiscall(actor, int delta): cActWork::AddHp, vtable +84h
static const uint32_t STATUS_CAST = 0x7B3150;  // thiscall(actor+39Ch's object) -> status
static const uint32_t STATUS_HP = 0x7B2040;    // thiscall(status) -> HP block (+80h HP, +84h max)
// Return addresses of the two AddHp calls that apply hits:
static const uint32_t RET_LOCAL_HIT = 0xCC6A55;  // hit worked out on this PC (0xCC6970)
static const uint32_t RET_MSG_HIT = 0xBF4F7D;    // EmDamageInfo from another PC (0xBF4F40)
// Actor fields
static const int OFS_TYPE = 0x18;      // 1 enemy, 2 boss
static const int OFS_NETID = 0x4C8;    // network id lo/hi
static const int OFS_COUNTER = 0x4DC;  // ownership counter (16-bit)
static const int OFS_OWNER = 0x4E5;    // owner's player index
static const int OFS_LOCK = 0x4E9;     // owner lock
static const int OFS_MODE = 0x180;     // boss spawn mode (the lock is set when it isn't 0 or 5)

static const uint32_t T_DAMAGE = 0x6E890596, T_DEAD = 0x6E737845;

// Network ids go into logs only as this 16-bit hash.
static unsigned ShortId(uint32_t lo, uint32_t hi)
{
    uint32_t h = (lo * 2654435761u) ^ (hi * 2246822519u);
    h ^= h >> 15;
    h *= 3266489917u;
    return (h ^ (h >> 16)) & 0xFFFF;
}

struct Name { uint32_t hash; const char* name; };
static const Name NAMES[] = {
#include "msgnames.inc"
    {0x48A7C1E5, "EmpressPietyDown (mod)"},
};

static const char* TypeName(uint32_t t)
{
    for (const Name& n : NAMES)
        if (n.hash == t) return n.name;
    return nullptr;
}

static std::string TypeLabel(uint32_t t)
{
    const char* n = TypeName(t);
    if (n) return n;
    char b[16];
    sprintf_s(b, "%08X", t);
    return b;
}

// ---- small game helpers (all guarded: the actor can be half built or gone) ----
static uint8_t* App() { return ((uint8_t*(__cdecl*)())G(GET_APP))(); }
static int MyIndex()
{
    __try {
        return ((int(__cdecl*)())G(MY_INDEX))();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

static uint8_t* ActorById(uint32_t lo, uint32_t hi)
{
    __try {
        uint8_t* app = App();
        if (!app) return nullptr;
        uint8_t* mgr = ((uint8_t*(__fastcall*)(void*, void*))G(ACTOR_MGR))(app, nullptr);
        if (!mgr) return nullptr;
        uint8_t* map = mgr + 0x70;
        uint8_t* node = nullptr;
        uint32_t key[2] = {lo, hi};
        uint8_t** it = ((uint8_t**(__fastcall*)(void*, void*, uint8_t**, uint32_t*))G(ID_FIND))(map, nullptr, &node, key);
        if (!it || !*it || *it == *(uint8_t**)map) return nullptr;
        return *(uint8_t**)(*it + 0x18);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return nullptr;
    }
}

static int ActorType(uint8_t* a)
{
    __try {
        return a ? *(int*)(a + OFS_TYPE) : 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static bool ReadHp(uint8_t* a, int* hp, int* max)
{
    __try {
        void* o = *(void**)(a + 0x39C);
        if (!o) return false;
        void* st = ((void*(__fastcall*)(void*, void*))G(STATUS_CAST))(o, nullptr);
        if (!st) return false;
        uint8_t* h = ((uint8_t*(__fastcall*)(void*, void*))G(STATUS_HP))(st, nullptr);
        if (!h) return false;
        *hp = *(int*)(h + 0x80);
        *max = *(int*)(h + 0x84);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

struct Sync { int owner, lock, counter, mode; uint32_t lo, hi; };
static bool ReadSync(uint8_t* a, Sync* s)
{
    __try {
        s->owner = *(int8_t*)(a + OFS_OWNER);
        s->lock = *(uint8_t*)(a + OFS_LOCK);
        s->counter = *(uint16_t*)(a + OFS_COUNTER);
        s->mode = *(int*)(a + OFS_MODE);
        s->lo = *(uint32_t*)(a + OFS_NETID);
        s->hi = *(uint32_t*)(a + OFS_NETID + 4);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// Class name from the game's RTTI (".?AVcBsWork0a@@" -> "cBsWork0a").
static void ClassName(uint8_t* a, char* out, size_t n)
{
    out[0] = 0;
    __try {
        uintptr_t vt = *(uintptr_t*)a;
        uintptr_t col = *(uintptr_t*)(vt - 4);
        uintptr_t td = *(uintptr_t*)(col + 12);
        const char* s = (const char*)(td + 8);
        if (s[0] != '.' || s[1] != '?' || s[2] != 'A') return;
        s += 4;
        size_t i = 0;
        for (; i + 1 < n && s[i] && s[i] != '@'; i++) out[i] = s[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

// A message's data: header (id lo, id hi, type, counter word, flag byte), then the payload.
struct MsgView { uint32_t lo, hi, type; uint16_t counter; uint32_t sig; int damage; };
static bool ReadMsg(uint8_t* msg, MsgView* v)
{
    __try {
        uint8_t* holder = *(uint8_t**)(msg + 0x28);
        if (!holder) return false;
        uint8_t* d = *(uint8_t**)(holder + 4);
        if (!d) return false;
        v->lo = *(uint32_t*)d;
        v->hi = *(uint32_t*)(d + 4);
        v->type = *(uint32_t*)(d + 8);
        v->counter = *(uint16_t*)(d + 0xC);
        v->damage = v->type == T_DAMAGE ? *(int*)(d + 0x34) : 0;
        // fingerprint, to tell a message handed over again (it waited a frame) from a new one at
        // the same address
        uint32_t h = 2166136261u ^ (uint32_t)(uintptr_t)d;
        for (int i = 0; i < 0x20; i++) h = (h ^ d[i]) * 16777619u;
        v->sig = h;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static bool ReadSent(const void* data, int size, uint32_t* type)
{
    __try {
        if (!data || size < 12) return false;
        *type = *(const uint32_t*)((const uint8_t*)data + 8);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- what we keep ----
enum Path { P_LOCAL, P_MSG, P_OTHER, P_N };
static const char* PATH_NAME[P_N] = {"local hit", "EmDamageInfo", "other"};
static const char* PATH_KEY[P_N] = {"local", "message", "other"};

struct TypeCount { uint64_t sent = 0, got = 0, bytes = 0, stale = 0; };

struct Boss {
    uint32_t lo, hi;
    uint8_t* actor;
    char cls[40];
    int maxHp, hp, owner, lock, counter, mode;
    int hits[P_N];
    int64_t dmg[P_N];
    int heals, ownerChanges;
    int diedByMsgHp;  // HP shown here when another PC's message killed it (-1: didn't happen)
    bool dead;
    bool saidDead;  // this PC's death message was logged (the game can send it twice)
    ULONGLONG lastSeen;
};

struct Window {  // one stats period
    uint64_t sent = 0, got = 0, bytesSent = 0, stale = 0, waits = 0;
    uint64_t frames = 0;
    double frameMs = 0, worstMs = 0;
};

struct Totals {
    std::unordered_map<uint32_t, TypeCount> types;
    uint64_t sent = 0, got = 0, bytesSent = 0, stale = 0, waits = 0;
    double peakSentPerSec = 0, peakGotPerSec = 0;
    uint64_t frames = 0;
    double frameMs = 0, worstMs = 0;
    uint64_t hitch50 = 0, hitch100 = 0, hitch250 = 0;
    int enemyHits[P_N] = {};
    int64_t enemyDmg[P_N] = {};
    int enemyOwnerChanges = 0, enemyDiedByMsgAlive = 0, enemyDeadMsgs = 0;
    std::vector<uint32_t> otherRet;  // AddHp callers outside the two hit paths (first few)
    std::vector<Boss> bosses;
    ULONGLONG start = 0;
    int me = -1;
};

static CRITICAL_SECTION g_cs;
static Totals g_t;      // since the mod loaded (or the last reset)
static Window g_w;      // current period
static ULONGLONG g_wStart, g_lastBossLine;
static double g_lastRateSent, g_lastRateGot, g_lastFrameMs, g_lastWorstMs;
static bool g_online, g_wasOnline;
static ULONGLONG g_joinedAt;  // when this PC entered the room; the player number is logged once it settles
static int g_loggedIndex = -1;
// The message each actor was handed last. The game leaves a message queued when the actor isn't
// ready for it and hands it over again next frame; any other pull in between means it was taken.
struct Pulled { void* msg; uint32_t sig; };
static std::unordered_map<uint64_t, Pulled> g_lastPull;
static ULONGLONG g_lastTick;
struct EnemyOwner { int owner, counter; };
static std::unordered_map<uint64_t, EnemyOwner> g_enemyOwner;
static int g_bossLines, g_enemyLines;
static const int MAX_BOSS_LINES = 6000, MAX_ENEMY_LINES = 60;
static const ULONGLONG PERIOD_MS = 5000, BOSS_STATUS_MS = 10000;

static double Secs(ULONGLONG ms) { return ms / 1000.0; }

// Ids and addresses are both reused (next stage, next try), so a record needs both, and a dead
// boss that shows HP again after a while is a new one.
static Boss* FindBoss(uint8_t* a, const Sync& s)
{
    for (size_t i = g_t.bosses.size(); i-- > 0;) {
        Boss& b = g_t.bosses[i];
        if (b.actor != a || b.lo != s.lo || b.hi != s.hi) continue;
        int hp, max;
        if (b.dead && GetTickCount64() - b.lastSeen > 15000 && ReadHp(a, &hp, &max) && hp > 0) return nullptr;
        return &b;
    }
    return nullptr;
}

static int BossNo(const Boss* b) { return (int)(b - g_t.bosses.data()) + 1; }

// Boss lines, up to a limit per session (a long fight with four players is thousands of hits).
static bool BossLine()
{
    if (++g_bossLines <= MAX_BOSS_LINES) return true;
    if (g_bossLines == MAX_BOSS_LINES + 1) Log("boss: line limit reached; counts go on");
    return false;
}

// A boss actor we just saw: its record, made on first sight. Caller holds g_cs.
static Boss* TouchBoss(uint8_t* a)
{
    Sync s;
    if (!ReadSync(a, &s)) return nullptr;
    Boss* b = FindBoss(a, s);
    if (!b) {
        if (g_t.bosses.size() >= 256) return nullptr;
        Boss nb{};
        nb.lo = s.lo, nb.hi = s.hi, nb.actor = a;
        ClassName(a, nb.cls, sizeof nb.cls);
        ReadHp(a, &nb.hp, &nb.maxHp);
        nb.owner = s.owner, nb.lock = s.lock, nb.counter = s.counter, nb.mode = s.mode;
        nb.diedByMsgHp = -1;
        g_t.bosses.push_back(nb);
        b = &g_t.bosses.back();
        Log("boss #%d appeared: %s id %04X, HP %d/%d, owner %d, lock %d, counter %d, spawn mode %d (me %d)",
            BossNo(b), b->cls[0] ? b->cls : "?", ShortId(s.lo, s.hi), b->hp, b->maxHp, s.owner, s.lock, s.counter, s.mode,
            MyIndex());
    }
    b->actor = a;
    b->lastSeen = GetTickCount64();
    if (s.owner != b->owner || s.lock != b->lock) {
        b->ownerChanges += s.owner != b->owner;
        if (BossLine())
            Log("boss #%d owner %d -> %d, lock %d -> %d, counter %d -> %d", BossNo(b), b->owner, s.owner, b->lock,
                s.lock, b->counter, s.counter);
        b->owner = s.owner, b->lock = s.lock;
    }
    b->counter = s.counter;
    return b;
}

static void TouchEnemyOwner(uint8_t* a)
{
    Sync s;
    if (!ReadSync(a, &s)) return;
    if ((s.lo & s.hi) == 0xFFFFFFFF) return;  // no network id
    uint64_t key = ((uint64_t)s.hi << 32) | s.lo;
    auto it = g_enemyOwner.find(key);
    if (it == g_enemyOwner.end()) {
        if (g_enemyOwner.size() > 4096) g_enemyOwner.clear();
        g_enemyOwner[key] = EnemyOwner{s.owner, s.counter};
        return;
    }
    if (it->second.owner != s.owner) {
        g_t.enemyOwnerChanges++;
        if (++g_enemyLines <= MAX_ENEMY_LINES)
            Log("enemy %04X owner %d -> %d (counter %d, lock %d)", ShortId(s.lo, s.hi), it->second.owner, s.owner,
                s.counter, s.lock);
    }
    it->second = EnemyOwner{s.owner, s.counter};
}

// ---- periodic lines (game thread, from any hook) ----
static void Summary(std::string& text, std::string& json);
static void LogSummary(bool withData);
static void ResetCounts();

static void Tick()  // caller holds g_cs
{
    ULONGLONG now = GetTickCount64();
    if (now - g_lastTick < 100) return;  // called for every actor, every frame
    g_lastTick = now;
    if (!g_wStart) g_wStart = now;
    bool online = InOnlineRoom();
    if (online != g_wasOnline) {
        g_wasOnline = online;
        if (online) {
            ResetCounts();  // each room is its own record
            g_wStart = now;
            g_joinedAt = now;
            g_loggedIndex = -1;
            Log("online room: joined; counts start over");
        } else {
            Log("online room: left; summary:");
            LogSummary(false);
        }
    }
    g_online = online;
    // The game gives this PC its player number a moment after it joins (it reads 0 until then).
    if (online && now - g_joinedAt >= 3000) {
        int me = MyIndex();
        if (me != g_loggedIndex) {
            g_loggedIndex = me;
            Log("online room: this PC is player %d", me);
        }
    }
    if (now - g_wStart < PERIOD_MS) return;
    double secs = Secs(now - g_wStart);
    g_lastRateSent = g_w.sent / secs;
    g_lastRateGot = g_w.got / secs;
    g_lastFrameMs = g_w.frames ? g_w.frameMs / g_w.frames : 0;
    g_lastWorstMs = g_w.worstMs;
    g_t.peakSentPerSec = (std::max)(g_t.peakSentPerSec, g_lastRateSent);
    g_t.peakGotPerSec = (std::max)(g_t.peakGotPerSec, g_lastRateGot);
    if (g_w.sent || g_w.got)
        Log("net%s: %.1f msg/s out (%.0f bytes/s), %.1f in, %llu stale, %llu waited; frames %.1f ms avg, %.0f worst",
            online ? "" : " (solo, nothing leaves this PC)", g_lastRateSent, g_w.bytesSent / secs, g_lastRateGot, g_w.stale, g_w.waits, g_lastFrameMs, g_lastWorstMs);
    g_w = Window{};
    g_wStart = now;
    if (now - g_lastBossLine >= BOSS_STATUS_MS) {
        g_lastBossLine = now;
        for (size_t i = 0, n = g_t.bosses.size(); i < n; i++) {  // TouchBoss can add records
            if (g_t.bosses[i].dead || now - g_t.bosses[i].lastSeen > 60000) continue;
            uint8_t* a = ActorById(g_t.bosses[i].lo, g_t.bosses[i].hi);
            if (!a || a != g_t.bosses[i].actor) continue;
            int hp, max;
            if (!ReadHp(a, &hp, &max)) continue;
            Boss* b = TouchBoss(a);
            if (!b) continue;
            b->hp = hp, b->maxHp = max;
            if (BossLine())
                Log("boss #%d status: HP %d/%d, owner %d, lock %d, counter %d", BossNo(b), hp, max, b->owner, b->lock,
                    b->counter);
        }
    }
}

// ---- hooks ----
using SendFn = void(__fastcall*)(void*, void*, uint32_t, uint32_t, int, void*, int);
static SendFn o_send;
static void __fastcall h_send(void* app, void* edx, uint32_t lo, uint32_t hi, int counter, void* data, int size)
{
    uint32_t type;
    if (ReadSent(data, size, &type)) {
        EnterCriticalSection(&g_cs);
        TypeCount& c = g_t.types[type];
        c.sent++;
        c.bytes += size;
        g_t.sent++, g_t.bytesSent += size;
        g_w.sent++, g_w.bytesSent += size;
        if (type == T_DEAD || type == T_DAMAGE) {
            uint8_t* a = ActorById(lo, hi);
            if (ActorType(a) == 2) {
                Boss* b = TouchBoss(a);
                int hp, max;
                if (b && type == T_DEAD && !b->saidDead && ReadHp(a, &hp, &max) && (b->saidDead = true) && BossLine())
                    Log("boss #%d: this PC says it died (HP here %d/%d)", BossNo(b), hp, max);
            }
        }
        Tick();
        LeaveCriticalSection(&g_cs);
    }
    o_send(app, edx, lo, hi, counter, data, size);
}

using PullFn = void**(__fastcall*)(void*, void*, void**, uint32_t, uint32_t);
static PullFn o_pull;
static void** __fastcall h_pull(void* app, void* edx, void** out, uint32_t lo, uint32_t hi)
{
    void** r = o_pull(app, edx, out, lo, hi);
    uint8_t* msg = out ? (uint8_t*)*out : nullptr;
    MsgView v;
    uint64_t key = ((uint64_t)hi << 32) | lo;
    if (!msg || !ReadMsg(msg, &v)) {
        EnterCriticalSection(&g_cs);
        if (!g_lastPull.empty()) g_lastPull.erase(key);
        Tick();
        LeaveCriticalSection(&g_cs);
        return r;
    }
    EnterCriticalSection(&g_cs);
    auto it = g_lastPull.find(key);
    if (it != g_lastPull.end() && it->second.msg == msg && it->second.sig == v.sig) {
        g_t.waits++, g_w.waits++;  // the same message again: its actor wasn't ready for it last frame
    } else {
        if (g_lastPull.size() > 8192) g_lastPull.clear();
        g_lastPull[key] = Pulled{msg, v.sig};
        TypeCount& c = g_t.types[v.type];
        c.got++;
        g_t.got++, g_w.got++;
        uint8_t* a = ActorById(lo, hi);
        int type = ActorType(a);
        if (type == 1 || type == 2) {
            Sync s;
            if (ReadSync(a, &s) && (int16_t)(v.counter - (uint16_t)s.counter) < 0) {
                c.stale++, g_t.stale++, g_w.stale++;
            }
            int hp = 0, max = 0;
            bool haveHp = ReadHp(a, &hp, &max);
            if (type == 2) {
                Boss* b = TouchBoss(a);
                if (b && v.type == T_DEAD && haveHp) {
                    bool first = !b->dead;  // the game can send the death twice: log the first
                    if (hp > 0 && first) b->diedByMsgHp = hp;
                    b->dead = true;
                    if (first && BossLine())
                        Log("boss #%d: another PC says it died; HP here was %d/%d%s", BossNo(b), hp, max,
                            hp > 0 ? " (HP left: drift, or a hit still on its way)" : "");
                }
            } else {
                TouchEnemyOwner(a);
                if (v.type == T_DEAD && haveHp) {
                    g_t.enemyDeadMsgs++;
                    if (hp > 0) {
                        g_t.enemyDiedByMsgAlive++;
                        if (++g_enemyLines <= MAX_ENEMY_LINES)
                            Log("enemy %04X: another PC says it died; HP here was %d/%d", ShortId(lo, hi), hp, max);
                    }
                }
            }
        }
    }
    Tick();
    LeaveCriticalSection(&g_cs);
    return r;
}

using AddHpFn = int(__fastcall*)(void*, void*, int);
static AddHpFn o_addHp;
static int __fastcall h_addHp(void* actor, void* edx, int delta)
{
    uintptr_t ret = (uintptr_t)_ReturnAddress();
    uint8_t* a = (uint8_t*)actor;
    int type = ActorType(a);
    if (type != 1 && type != 2) return o_addHp(actor, edx, delta);
    int before = 0, max = 0, after = 0;
    bool have = ReadHp(a, &before, &max);
    if (type == 2) {  // before the hit, so a new boss is logged with its full HP
        EnterCriticalSection(&g_cs);
        TouchBoss(a);
        LeaveCriticalSection(&g_cs);
    }
    int r = o_addHp(actor, edx, delta);
    if (!have || !ReadHp(a, &after, &max)) return r;
    uint32_t va = (uint32_t)(ret - G(0x400000) + 0x400000);
    Path p = va == RET_LOCAL_HIT ? P_LOCAL : va == RET_MSG_HIT ? P_MSG : P_OTHER;
    EnterCriticalSection(&g_cs);
    if (p == P_OTHER && delta < 0 && g_t.otherRet.size() < 12 &&
        std::find(g_t.otherRet.begin(), g_t.otherRet.end(), va) == g_t.otherRet.end()) {
        g_t.otherRet.push_back(va);
        Log("HP lowered from another place: %#x (%s, %d)", va, type == 2 ? "boss" : "enemy", delta);
    }
    if (type == 2) {
        Boss* b = TouchBoss(a);
        if (b) {
            if (delta < 0) b->hits[p]++, b->dmg[p] += before - after;
            else if (delta > 0) b->heals++;
            b->hp = after, b->maxHp = max;
            if (after <= 0 && before > 0) b->dead = true;
            if (delta && BossLine())
                Log("boss #%d HP %d -> %d (%+d) %s | owner %d, counter %d", BossNo(b), before, after, after - before,
                    delta > 0 ? "heal" : PATH_NAME[p], b->owner, b->counter);
        }
    } else if (delta < 0) {
        g_t.enemyHits[p]++, g_t.enemyDmg[p] += before - after;
        TouchEnemyOwner(a);
    }
    Tick();
    LeaveCriticalSection(&g_cs);
    return r;
}

// Frame times (render thread).
static void FrameDraw(void*, void*)
{
    static LARGE_INTEGER f, last;
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    if (!f.QuadPart) QueryPerformanceFrequency(&f);
    if (last.QuadPart) {
        double ms = (now.QuadPart - last.QuadPart) * 1000.0 / f.QuadPart;
        EnterCriticalSection(&g_cs);
        g_w.frames++, g_w.frameMs += ms;
        if (ms > g_w.worstMs) g_w.worstMs = ms;
        g_t.frames++, g_t.frameMs += ms;
        if (ms > g_t.worstMs) g_t.worstMs = ms;
        if (ms > 50) g_t.hitch50++;
        if (ms > 100) g_t.hitch100++;
        if (ms > 250) g_t.hitch250++;
        LeaveCriticalSection(&g_cs);
    }
    last = now;
}

// ---- summary and report ----
static void Add(std::string& s, const char* fmt, ...)
{
    char b[512];
    va_list a;
    va_start(a, fmt);
    vsnprintf(b, sizeof b, fmt, a);
    va_end(a);
    b[sizeof b - 1] = 0;
    s += b;
}

static void Summary(std::string& t, std::string& j)  // caller holds g_cs
{
    ULONGLONG now = GetTickCount64();
    double secs = (std::max)(1.0, Secs(now - g_t.start));
    Add(t, "Co-op Diagnostics %s: %.0f min recorded, this PC is player %d%s\n", MOD_VERSION_STR, secs / 60,
        MyIndex(), g_online ? ", in an online room" : ", not in an online room right now");
    Add(t, "Messages: %llu sent (%.1f/s, peak %.1f/s, %llu bytes), %llu received (%.1f/s, peak %.1f/s)\n",
        g_t.sent, g_t.sent / secs, g_t.peakSentPerSec, g_t.bytesSent, g_t.got, g_t.got / secs, g_t.peakGotPerSec);
    Add(t, "  stale (older counter than the enemy's): %llu; handed over again after waiting: %llu\n", g_t.stale,
        g_t.waits);
    double avg = g_t.frames ? g_t.frameMs / g_t.frames : 0;
    Add(t, "Frames: %llu, %.1f ms average, worst %.0f ms; over 50 ms: %llu, over 100: %llu, over 250: %llu\n",
        g_t.frames, avg, g_t.worstMs, g_t.hitch50, g_t.hitch100, g_t.hitch250);
    Add(t, "Enemies: hits by path:");
    for (int p = 0; p < P_N; p++) Add(t, " %s %d (%lld HP)", PATH_NAME[p], g_t.enemyHits[p], g_t.enemyDmg[p]);
    Add(t, "\n  owner changes %d; deaths told by another PC %d, of which %d still had HP here\n",
        g_t.enemyOwnerChanges, g_t.enemyDeadMsgs, g_t.enemyDiedByMsgAlive);
    for (const Boss& b : g_t.bosses) {
        Add(t, "Boss #%d %s: HP %d/%d%s, owner %d, lock %d, spawn mode %d, owner changes %d\n  hits:", BossNo(&b),
            b.cls[0] ? b.cls : "?", b.hp, b.maxHp, b.dead ? " (died here)" : "", b.owner, b.lock, b.mode,
            b.ownerChanges);
        for (int p = 0; p < P_N; p++) Add(t, " %s %d (%lld HP)", PATH_NAME[p], b.hits[p], b.dmg[p]);
        Add(t, "; heals %d", b.heals);
        if (b.diedByMsgHp >= 0) Add(t, "; another PC killed it while it had %d HP here", b.diedByMsgHp);
        t += "\n";
    }
    if (!g_t.otherRet.empty()) {
        t += "Other places that lowered HP:";
        for (uint32_t va : g_t.otherRet) Add(t, " %#x", va);
        t += "\n";
    }
    std::vector<std::pair<uint32_t, TypeCount>> types(g_t.types.begin(), g_t.types.end());
    std::sort(types.begin(), types.end(), [](const auto& x, const auto& y) {
        return x.second.sent + x.second.got > y.second.sent + y.second.got;
    });
    t += "Message types (sent / received / stale):\n";
    for (size_t i = 0; i < types.size() && i < 25; i++)
        Add(t, "  %-36s %8llu %8llu %6llu\n", TypeLabel(types[i].first).c_str(), types[i].second.sent,
            types[i].second.got, types[i].second.stale);
    if (types.size() > 25) Add(t, "  (%zu more types in the data block)\n", types.size() - 25);

    // The same, for scripts: one JSON object.
    Add(j, "{\"mod\":\"CoopDiag\",\"version\":\"%s\",\"seconds\":%.0f,\"me\":%d,\"online\":%s,", MOD_VERSION_STR, secs,
        MyIndex(), g_online ? "true" : "false");
    Add(j, "\"sent\":%llu,\"bytesSent\":%llu,\"received\":%llu,\"stale\":%llu,\"waited\":%llu,", g_t.sent,
        g_t.bytesSent, g_t.got, g_t.stale, g_t.waits);
    Add(j, "\"peakSentPerSec\":%.1f,\"peakReceivedPerSec\":%.1f,", g_t.peakSentPerSec, g_t.peakGotPerSec);
    Add(j, "\"frames\":{\"count\":%llu,\"avgMs\":%.2f,\"worstMs\":%.1f,\"over50\":%llu,\"over100\":%llu,\"over250\":%llu},",
        g_t.frames, avg, g_t.worstMs, g_t.hitch50, g_t.hitch100, g_t.hitch250);
    j += "\"enemies\":{";
    for (int p = 0; p < P_N; p++)
        Add(j, "\"%sHits\":%d,\"%sHp\":%lld,", PATH_KEY[p], g_t.enemyHits[p], PATH_KEY[p], g_t.enemyDmg[p]);
    Add(j, "\"ownerChanges\":%d,\"deathMessages\":%d,\"deathMessagesWithHpLeft\":%d},", g_t.enemyOwnerChanges,
        g_t.enemyDeadMsgs, g_t.enemyDiedByMsgAlive);
    j += "\"bosses\":[";
    for (size_t i = 0; i < g_t.bosses.size(); i++) {
        const Boss& b = g_t.bosses[i];
        Add(j, "%s{\"class\":\"%s\",\"id\":\"%04X\",\"hp\":%d,\"maxHp\":%d,\"diedHere\":%s,\"owner\":%d,\"lock\":%d,"
               "\"spawnMode\":%d,\"ownerChanges\":%d,\"heals\":%d,\"killedElsewhereWithHp\":%d,",
            i ? "," : "", b.cls, ShortId(b.lo, b.hi), b.hp, b.maxHp, b.dead ? "true" : "false", b.owner, b.lock, b.mode,
            b.ownerChanges, b.heals, b.diedByMsgHp);
        for (int p = 0; p < P_N; p++)
            Add(j, "\"%sHits\":%d,\"%sHp\":%lld%s", PATH_KEY[p], b.hits[p], PATH_KEY[p], b.dmg[p], p + 1 < P_N ? "," : "");
        j += "}";
    }
    j += "],\"otherHpPlaces\":[";
    for (size_t i = 0; i < g_t.otherRet.size(); i++) Add(j, "%s\"%#x\"", i ? "," : "", g_t.otherRet[i]);
    j += "],\"types\":{";
    for (size_t i = 0; i < types.size(); i++)
        Add(j, "%s\"%s\":[%llu,%llu,%llu]", i ? "," : "", TypeLabel(types[i].first).c_str(), types[i].second.sent,
            types[i].second.got, types[i].second.stale);
    j += "}}";
}

// The summary as log lines; with the data block too, cut into pieces (a log line holds 2047
// characters). Joining the pieces in order gives the JSON back. Caller holds g_cs.
static void LogSummary(bool withData)
{
    std::string text, json;
    Summary(text, json);
    for (size_t p = 0; p < text.size();) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        Log("  %s", text.substr(p, e - p).c_str());
        p = e + 1;
    }
    if (!withData) return;
    const size_t PIECE = 1500;
    size_t n = (json.size() + PIECE - 1) / PIECE;
    for (size_t i = 0; i < n; i++)
        Log("data %zu/%zu: %s", i + 1, n, json.substr(i * PIECE, PIECE).c_str());
}

static char g_lastReport[64];

static void SaveReport()
{
    std::string text, json;
    EnterCriticalSection(&g_cs);
    Summary(text, json);
    Log("report:");
    LogSummary(true);
    LeaveCriticalSection(&g_cs);
    char path[MAX_PATH], name[64] = "";
    for (int n = 1; n < 1000; n++) {
        sprintf_s(name, "report %d.txt", n);
        sprintf_s(path, "%s\\%s", ModDir(), name);
        if (GetFileAttributesA(path) == INVALID_FILE_ATTRIBUTES) break;
    }
    FILE* f = nullptr;
    if (fopen_s(&f, path, "wb") || !f) {
        Log("report: could not write %s", name);
        strcpy_s(g_lastReport, "could not write the report");
        return;
    }
    fputs(text.c_str(), f);
    fputs("\n---- data (for scripts) ----\n", f);
    fputs(json.c_str(), f);
    fputs("\n", f);
    fclose(f);
    Log("report: saved %s", name);
    sprintf_s(g_lastReport, "Saved mods\\CoopDiag\\%s", name);
}

static void ResetCounts()  // caller holds g_cs
{
    g_t = Totals{};
    g_t.start = GetTickCount64();
    g_w = Window{};
    g_wStart = 0;
    g_lastPull.clear();
    g_enemyOwner.clear();
    g_bossLines = g_enemyLines = 0;
}

// ---- menu ----
static void DrawPage()
{
    ImGui::TextWrapped("Records how enemies and bosses stay in sync online: messages, boss HP and owners, and "
                       "frame times. It changes nothing in the game. Play online as usual; if something goes "
                       "wrong (a boss's HP differs, it snaps around, the game stutters), press Save report.");
    ImGui::Separator();
    EnterCriticalSection(&g_cs);
    bool online = g_online;
    double sent = g_lastRateSent, got = g_lastRateGot, fms = g_lastFrameMs, worst = g_lastWorstMs;
    uint64_t stale = g_t.stale, waits = g_t.waits;
    struct Row { int no; char cls[40]; int hp, max, owner, lock, changes; bool dead; };
    std::vector<Row> rows;
    ULONGLONG now = GetTickCount64();
    for (const Boss& b : g_t.bosses)
        if (now - b.lastSeen < 60000) {
            Row r{BossNo(&b), "", b.hp, b.maxHp, b.owner, b.lock, b.ownerChanges, b.dead};
            strcpy_s(r.cls, b.cls);
            rows.push_back(r);
        }
    LeaveCriticalSection(&g_cs);
    ImGui::Text("Online room: %s.  Last 5 s: %.1f messages/s out, %.1f in.", online ? "yes" : "no", sent, got);
    ImGui::Text("Frames: %.1f ms average, worst %.0f ms.  Stale messages so far: %llu, waited: %llu.", fms, worst,
                stale, waits);
    if (rows.empty()) ImGui::TextDisabled("No boss seen in the last minute.");
    for (const Row& r : rows)
        ImGui::Text("Boss #%d %s: HP %d/%d%s, owner player %d%s, owner changes %d", r.no, r.cls[0] ? r.cls : "?",
                    r.hp, r.max, r.dead ? " (dead)" : "", r.owner, r.lock ? " (locked)" : "", r.changes);
    ImGui::Separator();
    if (ImGui::Button("Save report")) SaveReport();
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Writes a summary to mods\\CoopDiag\\report N.txt and to the log.\n"
                          "It holds no names, Steam ids or folder paths.");
    ImGui::SameLine();
    if (ImGui::Button("Reset counts")) {
        EnterCriticalSection(&g_cs);
        ResetCounts();
        LeaveCriticalSection(&g_cs);
        Log("counts reset from the menu");
    }
    if (g_lastReport[0]) ImGui::TextDisabled("%s", g_lastReport);
    ImGui::TextDisabled("To share: the report file, and mod.log next to it (before starting the game again).");
}

// ---- start ----
static bool Hook()
{
    if (!CodeExecutable(ADD_HP) || !CodeAt(MSG_SEND, "558bec6aff68") || !CodeAt(MSG_PULL, "558bec83e4f883ec08") ||
        !CodeAt(ADD_HP, "558bec8b899c030000"))
        return false;
    HookLock lock;
    bool ok = HookAt(MSG_SEND, h_send, (void**)&o_send) && HookAt(MSG_PULL, h_pull, (void**)&o_pull) &&
              HookAt(ADD_HP, h_addHp, (void**)&o_addHp);
    Log(ok ? "message and HP hooks installed" : "hooks failed");
    if (!AddFrameDraw(FrameDraw, nullptr)) Log("frame times: the loader is too old (needs menu API 3)");
    return true;
}

static DWORD WINAPI WaitThread(LPVOID)
{
    for (int i = 0; i < 1200; i++) {
        if (Hook()) return 0;
        Sleep(50);
    }
    Log("game code not as expected; Co-op Diagnostics is off");
    return 0;
}

void ModMain()
{
    InitializeCriticalSection(&g_cs);
    g_t.start = GetTickCount64();
    AddMenuTab("Diagnostics", DrawPage);
}

void ModGameReady()
{
    if (!Hook()) CreateThread(nullptr, 0, WaitThread, nullptr, 0, nullptr);
}
