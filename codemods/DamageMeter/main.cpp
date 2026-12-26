// Damage Meter (prototype): how much damage each party member has dealt, for the quest and for
// each boss fight, like an MMO damage meter, plus a scrolling copy of the game's damage messages.
// It only reads: nothing the game does is changed and nothing is sent, so one player can run it
// alone in any room.
//
// Where the numbers come from: the game's own battle log (pause menu > Log, "Player->Demonpillar
// 4Hit, 2 Critical!!! 145 damage!!!"). Every hit on an enemy goes through 0x9DF330, which adds
// one damage line to that log from a small record: {attacker actor, target actor, hit/critical
// counts, damage}. It is called from two places:
//  - 0x7A7A50, a hit worked out on this PC (this PC's player, its spells and pets);
//  - 0x7A7B90, an EmDamageInfo from another PC: the attacker is looked up by the network id the
//    message carries (+48h/+4Ch), the damage is the attacker's PC's own figure (+34h).
// So attribution is whatever the game's Log shows. The line itself is filled by 0x9DD1C0, which
// gets the two names the Log prints: a player's name as plain text, an enemy's as its label in
// sys_enemy.tb2 (looked up when the Log is drawn; enemynames.inc has the English names).
// A new quest: the stage scene (cSceneStage, constructor 0xDCD560) is made for it. The counts
// start over at the first hit after that, so the last quest's figures stay up in town. (The
// battle log object itself, cGameLogSystem, is made once when the game starts.)
//
// Poison: the game logs each tick too, from a stand-in attacker (cHitForceDamage) and with the
// 0x2000 mark in the record, on every PC (only the host works the ticks out; the others get them as
// EmDamageInfo, mark included). The tick doesn't say who set the poison, so we remember it: an enemy
// takes a new ailment in 0xC94530 (hit landed here) or 0xC94570 (hit from another PC), just before
// that same hit's damage line, which has the player. A tick goes to that player's total without
// counting as an attack; if we didn't see who set it, to a row of its own. (Burn has no ticks: it
// makes hits stronger, so it's in the figures already.)
//
// Not counted: HP lost outside hits, and enemies the game doesn't log (+654h bit 27 clear). The figures are the damage
// rolled, so a killing blow counts in full even past the enemy's last HP.
//
// Player names are shown in the menu only, never written to mod.log.
#include "../common/modbase.h"
#include <cstdio>
#include <cstring>
#include <intrin.h>
#include <string>
#include <vector>
#include <deque>
#include <algorithm>
#include "imgui.h"

const char MOD_NAME_STR[] = "Damage Meter";
const char MOD_VERSION_STR[] = "0.8";

// ---- game addresses (at the exe's preferred base) ----
static const uint32_t LOG_DAMAGE = 0x9DF330;   // thiscall(log, rec*): adds a damage line to the Log
static const uint32_t LINE_SET = 0x9DD1C0;     // thiscall(line, kind, atk name*, tgt name*, dmg, hits, crits, flag)
static const uint32_t STAGE_CTOR = 0xDCD560;   // cSceneStage constructor, thiscall(scene, 4 args)
static const uint32_t RET_LOCAL = 0x7A7B84;    // 0x9DF330 called from 0x7A7A50 (hit worked out here)
static const uint32_t RET_REMOTE = 0x7A7C26;   // ...from 0x7A7B90 (EmDamageInfo from another PC)
static const uint32_t KIND_CRIT = 0x109C8A0, KIND_FUMBLE = 0x109C88C;  // "LOG_DAMAGE_CRITICAL" / "_FUMBLE"
static const uint32_t MY_INDEX = 0x7A81A0;     // cdecl() -> this PC's player index (0..3)
static const uint32_t STATUS_CAST = 0x7B3150;  // thiscall(actor+39Ch's object) -> status
static const uint32_t STATUS_HP = 0x7B2040;    // thiscall(status) -> HP block (+80h HP, +84h max)
static const uint32_t AILMENT_LOCAL = 0xC94530;   // thiscall(actor+39Ch's object, ailment, time, power) -> al 1 = taken
static const uint32_t AILMENT_REMOTE = 0xC94570;  // thiscall(same, ailment, time, power) -> the same, from a message
static const int AILMENT_POISON = 3;              // 1 confusion, 2 burn, 3 poison, 4 paralysis, 5 frost
static const uint16_t REC_POISON = 0x2000;        // damage line's record +8: a poison tick
// cPlWork00..05 vtables (as in Rebalance): Empress, Warrior, Shinobi, Witch, Oracle, Bandit
static const uint32_t CLASS_VT[6] = {0x1112C5C, 0x110F9C4, 0x11085F4, 0x110BD58, 0x10DB36C, 0x10DD5C4};
static const char* const CLASS_NAMES[6] = {"Empress", "Warrior", "Shinobi", "Witch", "Oracle", "Bandit"};
// Actor fields
static const int OFS_TYPE = 0x18;    // 0 player, 1 enemy, 2 boss, 3 attack object, ...
static const int OFS_NETID = 0x4C8;  // network id lo/hi
static const int OFS_OWNER = 0x4E5;  // controlling player's index
// A Log name: +0 and +38h std::strings, +70h the hash of the text table the +38h label is in
// (0 = plain text).
static const int NAME_TEXT = 0x38, NAME_TABLE = 0x70;

struct EnemyName { const char* label; const char* name; };
static const EnemyName ENEMY_NAMES[] = {
#include "enemynames.inc"
};

static uint32_t IceHash(const char* s)
{
    uint32_t h = 0xCDE723A5;
    for (; *s; s++) h = (h + (uint32_t)(int)(signed char)*s) * 0x8D;
    return h;
}

// ---- small game helpers (all guarded: an actor can be half built or gone) ----
static int MyIndex()
{
    __try {
        return ((int(__cdecl*)())G(MY_INDEX))();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return -1;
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

// Class name from the game's RTTI (".?AVcBsWork0a@@" -> "cBsWork0a").
static void ClassName(uint8_t* a, char* out, size_t n)
{
    out[0] = 0;
    if (!a) return;  // (a guarded read of address 0 still shows as a CRASH line in the loader's log)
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

// An MSVC std::string's text (short strings are kept inside it).
static void ReadStdString(const uint8_t* s, char* out, size_t n)
{
    out[0] = 0;
    __try {
        uint32_t size = *(const uint32_t*)(s + 0x10), cap = *(const uint32_t*)(s + 0x14);
        const char* p = cap >= 16 ? *(const char* const*)s : (const char*)s;
        if (size > 4096) return;
        size_t i = 0;
        for (; i + 1 < n && i < size && p[i]; i++) out[i] = p[i];
        out[i] = 0;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        out[0] = 0;
    }
}

static uint32_t ReadU32(const uint8_t* p)
{
    __try {
        return *(const uint32_t*)p;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return 0;
    }
}

static uint32_t EnemyTable()
{
    static const uint32_t h = IceHash("sys_enemy.tb2");
    return h;
}

// The text a Log name shows: plain text, or an enemy label turned into its English name.
static void ReadLogName(const uint8_t* name, char* out, size_t n)
{
    out[0] = 0;
    if (!name) return;
    char text[64];
    ReadStdString(name + NAME_TEXT, text, sizeof text);
    if (!text[0]) ReadStdString(name, text, sizeof text);
    if (ReadU32(name + NAME_TABLE) == EnemyTable())
        for (const EnemyName& e : ENEMY_NAMES)
            if (!strcmp(e.label, text)) {
                strcpy_s(out, n, e.name);
                return;
            }
    // Plain text, or a label we have no name for. Player names come wrapped in the Log's markup
    // ("<name/main>...<name>") and in full-width letters (the Log's spaced-out look): take the
    // markup out and turn full-width ASCII into ordinary letters.
    size_t o = 0;
    for (const char* q = text; *q && o + 1 < n;) {
        unsigned char c = (unsigned char)*q;
        if (c == '<') {
            const char* e = strchr(q, '>');
            if (e) {
                q = e + 1;
                continue;
            }
        }
        unsigned char c1 = (unsigned char)q[1], c2 = c1 ? (unsigned char)q[2] : 0;
        if (c == 0xEF && (c1 == 0xBC || c1 == 0xBD) && c2 >= 0x80 && c2 <= 0xBF) {  // U+FF00..FF7F
            unsigned u = ((c & 0x0Fu) << 12) | ((c1 & 0x3Fu) << 6) | (c2 & 0x3Fu);  // code point
            if (u >= 0xFF01 && u <= 0xFF5E) {
                out[o++] = (char)(u - 0xFF01 + 0x21);
                q += 3;
                continue;
            }
        }
        if (c == 0xE3 && c1 == 0x80 && c2 == 0x80) {  // U+3000, full-width space
            out[o++] = ' ';
            q += 3;
            continue;
        }
        out[o++] = *q++;
    }
    out[o] = 0;
}

// The damage line's record, as 0x7A7A50 and 0x7A7B90 build it.
struct Hit { uint8_t* atk; uint8_t* tgt; int tgtType, atkType, owner, dmg, hits, crits; uint32_t lo, hi; void* ctrl; bool poison; };
static bool ReadHit(const uint8_t* rec, Hit* h)
{
    __try {
        h->atk = *(uint8_t* const*)rec;
        h->tgt = *(uint8_t* const*)(rec + 4);
        uint16_t f = *(const uint16_t*)(rec + 8);
        h->dmg = *(const int*)(rec + 0xC);
        h->hits = (f >> 1) & 0xF;
        h->crits = (f >> 9) & 0xF;
        h->poison = (f & REC_POISON) != 0;
        if (!h->tgt) return false;
        h->tgtType = *(int*)(h->tgt + OFS_TYPE);
        h->ctrl = *(void**)(h->tgt + 0x39C);
        h->lo = *(uint32_t*)(h->tgt + OFS_NETID);
        h->hi = *(uint32_t*)(h->tgt + OFS_NETID + 4);
        h->atkType = h->atk ? *(int*)(h->atk + OFS_TYPE) : -1;
        h->owner = h->atk ? *(int8_t*)(h->atk + OFS_OWNER) : -1;
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

// ---- what we keep ----
// One damage source: a player (by actor), or anything else that hit an enemy (by class name).
struct Source {
    char label[48];  // "P1 Witch" / "Other: cSomething" (logs use this)
    char name[40];   // the name the Log shows (menu only)
    int index;       // player index (+4E5h), -1 if not a player
    int64_t dmg;
    int attacks, hits, crits;
    int64_t poison;  // the part of dmg that came from poison ticks
};

struct Table {
    std::vector<Source> src;
    ULONGLONG first = 0, last = 0;  // first and last hit (GetTickCount64)
    int64_t total = 0;
};

struct Fight {
    uint8_t* boss;
    uint32_t lo, hi;
    char cls[40];
    char name[48];
    int hp, maxHp;
    int quest;  // g_questNo when it started
    bool over;
    Table t;
};

enum Kind { K_NORMAL, K_CRIT, K_FUMBLE };
struct Line {  // one damage message, as the Log shows it
    ULONGLONG at;
    char atk[40], tgt[48];
    int hits, crits, dmg;
    Kind kind;
    bool mine;
};

static CRITICAL_SECTION g_cs;
static Table g_quest;
static std::vector<Fight> g_fights;
static std::deque<Line> g_lines;
static const size_t MAX_LINES = 1000;
static ULONGLONG g_questStart;
static volatile bool g_newStage;  // a stage scene was made: start over at the next hit
static int g_questNo;
static uint64_t g_pathHits[3];           // local, remote, unknown caller (for testing)
static std::vector<std::string> g_seen;  // attacker kinds logged once (for testing)
// Names and kind from 0x9DD1C0, which 0x9DF330 calls while our hook of it runs (game thread).
static char g_pendAtk[40], g_pendTgt[48];
static Kind g_pendKind;
static bool g_pendSet;

static void SourceLabel(const Hit& h, char* out, size_t n, int* index)
{
    *index = -1;
    if (!h.atk) {
        strcpy_s(out, n, "Unknown (attacker gone)");
        return;
    }
    __try {
        uintptr_t vt = *(uintptr_t*)h.atk;
        for (int c = 0; c < 6; c++)
            if (vt == G(CLASS_VT[c])) {
                *index = h.owner;
                if (h.owner >= 0 && h.owner < 4) sprintf_s(out, n, "P%d %s", h.owner + 1, CLASS_NAMES[c]);
                else sprintf_s(out, n, "%s", CLASS_NAMES[c]);
                return;
            }
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    char cls[40];
    ClassName(h.atk, cls, sizeof cls);
    if (h.atkType == 0) {  // a player class the list doesn't know (an extra class from a content mod)
        *index = h.owner;
        sprintf_s(out, n, "P%d %s", h.owner + 1, cls[0] ? cls : "player");
    } else {
        sprintf_s(out, n, "Other: %s", cls[0] ? cls : "?");
    }
}

static void Add(Table& t, const Hit& h, const char* label, const char* name, int index, ULONGLONG now)
{
    Source* s = nullptr;
    for (Source& x : t.src)
        if (!strcmp(x.label, label) && x.index == index) {  // player number + class, or the attacker kind
            s = &x;
            break;
        }
    if (!s) {
        if (t.src.size() >= 32) return;
        Source n{};
        t.src.push_back(n);
        s = &t.src.back();
    }
    strcpy_s(s->label, label);  // the player number can settle after joining
    if (index >= 0 && name[0]) strcpy_s(s->name, name);
    s->index = index;
    s->dmg += h.dmg;
    if (h.poison) s->poison += h.dmg;
    else {
        s->attacks++;
        s->hits += h.hits ? h.hits : 1;
        s->crits += h.crits;
    }
    t.total += h.dmg;
    if (!t.first) t.first = now;
    t.last = now;
}

// The boss fight a hit belongs to. One record per boss per quest, not per actor:
//  - a boss that was just defeated still takes the hits that were on their way (the rest of a
//    multi-hit attack, spells in flight); those stay in its record (they made a new record each
//    before 0.7, so 5 bosses could show as 9);
//  - another actor with the same name in the same quest while that boss's fight is on (a new form,
//    parts that share the boss's name) joins it.
// Parts with names of their own (Atruum's arms, the Healing Arms) still get their own record.
static Fight* FightFor(const Hit& h, const char* name, ULONGLONG now)
{
    for (size_t i = g_fights.size(); i-- > 0;) {
        Fight& f = g_fights[i];
        if (f.quest != g_questNo) continue;
        bool same = f.boss == h.tgt && f.lo == h.lo && f.hi == h.hi;
        if (same && (!f.over || now - f.t.last < 10000)) return &f;
        // (only while it's being fought: two bosses of the same name in a boss rush stay apart even
        // when the first one's last hit came from another player and never showed 0 HP here)
        if (!f.over && name[0] && !strcmp(f.name, name) && now - f.t.last < 20000) return &f;
    }
    if (g_fights.size() >= 64) g_fights.erase(g_fights.begin());
    Fight f{};
    f.boss = h.tgt, f.lo = h.lo, f.hi = h.hi;
    f.quest = g_questNo;
    ClassName(h.tgt, f.cls, sizeof f.cls);
    strcpy_s(f.name, name[0] ? name : f.cls[0] ? f.cls : "?");
    ReadHp(h.tgt, &f.hp, &f.maxHp);
    g_fights.push_back(f);
    Log("fight %d: boss %s (%s), HP %d/%d (quest %d)", (int)g_fights.size(), f.name, f.cls[0] ? f.cls : "?", f.hp,
        f.maxHp, g_questNo);
    return &g_fights.back();
}

static void NewQuest()  // caller holds g_cs
{
    if (g_quest.total) Log("quest %d over: %lld damage in all", g_questNo, g_quest.total);
    g_quest = Table{};
    for (Fight& f : g_fights) f.over = true;
    g_lines.clear();
    g_questStart = GetTickCount64();
    g_questNo++;
}

// ---- who set the poison ----
struct Poisoner {
    void* ctrl;  // the poisoned enemy (its +39Ch object)
    char label[48], name[40];
    int index;
};
static std::vector<Poisoner> g_poison;  // game thread only, like the two below
static void* g_poisonedCtrl;            // an enemy that just took poison; its hit's damage line comes next
static ULONGLONG g_poisonedAt;

// Poisoned already, or about to be this frame? More poison hits then change nothing (0xCBDCC0 neither
// restarts nor adds to an ailment that's on), so the first player keeps the credit.
static bool PoisonOn(void* ctrl)
{
    __try {
        uint8_t* st = *(uint8_t**)((uint8_t*)ctrl + 0x74);
        return *(int*)(st + 0x44) == AILMENT_POISON || (st[0x49] >> AILMENT_POISON & 1);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

static void PoisonTaken(void* ctrl)
{
    for (size_t i = g_poison.size(); i-- > 0;)
        if (g_poison[i].ctrl == ctrl) g_poison.erase(g_poison.begin() + i);
    g_poisonedCtrl = ctrl;
    g_poisonedAt = GetTickCount64();
}

using AilmentFn = bool(__fastcall*)(void*, void*, int, int, int);
static AilmentFn o_ailmentLocal, o_ailmentRemote;
static bool __fastcall h_ailmentLocal(void* ctrl, void* edx, int kind, int time, int power)
{
    bool first = kind == AILMENT_POISON && !PoisonOn(ctrl);
    bool taken = o_ailmentLocal(ctrl, edx, kind, time, power);
    if (taken && first) PoisonTaken(ctrl);
    return taken;
}
static bool __fastcall h_ailmentRemote(void* ctrl, void* edx, int kind, int time, int power)
{
    bool first = kind == AILMENT_POISON && !PoisonOn(ctrl);
    bool taken = o_ailmentRemote(ctrl, edx, kind, time, power);
    if (taken && first) PoisonTaken(ctrl);
    return taken;
}

// ---- hooks ----
using LineSetFn = void*(__fastcall*)(void*, void*, const char*, void*, void*, int, int, int, int);
static LineSetFn o_lineSet;
static void* __fastcall h_lineSet(void* line, void* edx, const char* kind, void* atkName, void* tgtName, int dmg,
                                  int hits, int crits, int flag)
{
    ReadLogName((const uint8_t*)atkName, g_pendAtk, sizeof g_pendAtk);
    ReadLogName((const uint8_t*)tgtName, g_pendTgt, sizeof g_pendTgt);
    g_pendKind = (uintptr_t)kind == G(KIND_CRIT) ? K_CRIT : (uintptr_t)kind == G(KIND_FUMBLE) ? K_FUMBLE : K_NORMAL;
    g_pendSet = true;
    return o_lineSet(line, edx, kind, atkName, tgtName, dmg, hits, crits, flag);
}

using StageCtorFn = void*(__fastcall*)(void*, void*, int, int, int, int);
static StageCtorFn o_stageCtor;
static void* __fastcall h_stageCtor(void* scene, void* edx, int a, int b, int c, int d)
{
    g_newStage = true;
    Log("stage scene made: counts start over at the next hit");
    return o_stageCtor(scene, edx, a, b, c, d);
}

using LogDamageFn = void(__fastcall*)(void*, void*, void*);
static LogDamageFn o_logDamage;
static void __fastcall h_logDamage(void* log, void* edx, void* rec)
{
    uintptr_t ret = (uintptr_t)_ReturnAddress();
    Hit h;
    bool have = rec && ReadHit((const uint8_t*)rec, &h);
    g_pendSet = false;
    o_logDamage(log, edx, rec);  // fills g_pend* through h_lineSet
    if (!have || (h.tgtType != 1 && h.tgtType != 2) || h.dmg <= 0) return;
    uint32_t va = (uint32_t)(ret - G(0x400000) + 0x400000);
    int path = va == RET_LOCAL ? 0 : va == RET_REMOTE ? 1 : 2;
    char label[48];
    int index;
    SourceLabel(h, label, sizeof label, &index);
    const char* atkName = g_pendSet ? g_pendAtk : "";
    if (h.poison) {
        strcpy_s(label, "Poison");  // unless we know who set it
        index = -1;
        atkName = "";
        for (const Poisoner& p : g_poison)
            if (p.ctrl == h.ctrl) {
                strcpy_s(label, p.label);
                index = p.index;
                atkName = p.name;
            }
    } else {
        // the hit that set the poison: its line comes right after the enemy takes it
        if (g_poisonedCtrl && g_poisonedCtrl == h.ctrl && GetTickCount64() - g_poisonedAt <= 16 && index >= 0) {
            Poisoner p{};
            p.ctrl = h.ctrl;
            strcpy_s(p.label, label);
            strcpy_s(p.name, atkName);
            p.index = index;
            if (g_poison.size() >= 64) g_poison.erase(g_poison.begin());
            g_poison.push_back(p);
        }
        g_poisonedCtrl = nullptr;
    }
    static char lastName[40];
    if (atkName[0] && strcmp(atkName, lastName)) {  // letters the menu's font may lack (loader API 4)
        strcpy_s(lastName, atkName);
        UseText(atkName);
    }
    const char* tgtName = g_pendSet ? g_pendTgt : "";
    int hp = 0, max = 0;
    bool haveHp = h.tgtType == 2 && ReadHp(h.tgt, &hp, &max);
    ULONGLONG now = GetTickCount64();
    EnterCriticalSection(&g_cs);
    if (g_newStage) {
        g_newStage = false;
        NewQuest();
        Log("quest %d: first hit, counts started over", g_questNo);
    }
    if (!g_questStart) g_questStart = now;
    g_pathHits[path]++;
    // First sight of each kind of attacker, with the path, so a test shows how spells, pets and
    // other players are credited. (The class label only: no player names in the log.)
    char kind[80], cls[40];
    ClassName(h.atk, cls, sizeof cls);
    sprintf_s(kind, "%s|%d|%d", cls, h.atkType, path);
    if (g_seen.size() < 64 && std::find(g_seen.begin(), g_seen.end(), kind) == g_seen.end()) {
        g_seen.push_back(kind);
        Log("first hit by %s (actor type %d, player index %d, this PC %d) via %s -> \"%s\"", cls[0] ? cls : "?",
            h.atkType, h.owner, MyIndex(), path == 0 ? "local hit" : path == 1 ? "EmDamageInfo" : "another caller",
            label);
    }
    Add(g_quest, h, label, atkName, index, now);
    if (h.tgtType == 2) {
        Fight* f = FightFor(h, tgtName, now);
        Add(f->t, h, label, atkName, index, now);
        if (haveHp) {
            f->hp = hp, f->maxHp = max;
            if (hp <= 0 && !f->over) {
                f->over = true;
                Log("fight %d over: %s, %lld damage in %.1f s", (int)(f - g_fights.data()) + 1, f->name, f->t.total,
                    (f->t.last - f->t.first) / 1000.0);
            }
        }
    }
    Line l{};
    l.at = now;
    if (h.poison && index >= 0) sprintf_s(l.atk, "Poison (%.29s)", atkName[0] ? atkName : label);
    else strcpy_s(l.atk, atkName[0] ? atkName : label);
    strcpy_s(l.tgt, tgtName[0] ? tgtName : "?");
    l.hits = h.hits ? h.hits : 1, l.crits = h.crits, l.dmg = h.dmg;
    l.kind = g_pendSet ? g_pendKind : K_NORMAL;
    l.mine = h.poison ? index >= 0 && (index == MyIndex() || !InOnlineRoom()) : path == 0 && index >= 0;
    if (g_lines.size() >= MAX_LINES) g_lines.pop_front();
    g_lines.push_back(l);
    LeaveCriticalSection(&g_cs);
}

// ---- menu ----
static bool g_showOther = true;

// ---- on-screen window (loader API 4) ----
struct Overlay {
    bool on = true;
    float alpha = 0.55f;  // background opacity
    float scale = 1.0f;   // text size
    float x = -1, y = -1, w = 0, h = 0;  // -1: not placed yet
    bool dps = true, hits = true, crit = true;  // optional columns
};
static Overlay g_ov;
static bool g_ovPlace;     // put the window at g_ov's position next frame
static bool g_ovMoved;     // moved or resized since the last save
static bool g_ovMenuWas;
static bool g_ovHot;  // hovered (or its options open) last frame while the menu was open: draw it opaque

static void SettingsPath(char* out, size_t n) { sprintf_s(out, n, "%s\\settings.ini", ModDir()); }

static void LoadSettings()
{
    char path[MAX_PATH], b[32];
    SettingsPath(path, sizeof path);
    auto f = [&](const char* k, float d) {
        GetPrivateProfileStringA("overlay", k, "", b, sizeof b, path);
        return b[0] ? (float)atof(b) : d;
    };
    g_ov.on = GetPrivateProfileIntA("overlay", "show", 1, path) != 0;
    g_ov.alpha = (std::min)(1.0f, (std::max)(0.0f, f("opacity", g_ov.alpha)));
    g_ov.scale = (std::min)(2.5f, (std::max)(0.5f, f("text_size", g_ov.scale)));
    g_ov.x = f("x", -1), g_ov.y = f("y", -1), g_ov.w = f("width", 0), g_ov.h = f("height", 0);
    g_showOther = GetPrivateProfileIntA("meter", "show_other", 1, path) != 0;
    g_ov.dps = GetPrivateProfileIntA("overlay", "col_dps", 1, path) != 0;
    g_ov.hits = GetPrivateProfileIntA("overlay", "col_hits", 1, path) != 0;
    g_ov.crit = GetPrivateProfileIntA("overlay", "col_crit", 1, path) != 0;
    g_ovPlace = g_ov.x >= 0;
}

static void SaveSettings()
{
    char path[MAX_PATH], b[32];
    SettingsPath(path, sizeof path);
    WritePrivateProfileStringA("overlay", "show", g_ov.on ? "1" : "0", path);
    auto f = [&](const char* k, float v) {
        sprintf_s(b, "%.2f", v);
        WritePrivateProfileStringA("overlay", k, b, path);
    };
    f("opacity", g_ov.alpha);
    f("text_size", g_ov.scale);
    f("x", g_ov.x), f("y", g_ov.y), f("width", g_ov.w), f("height", g_ov.h);
    WritePrivateProfileStringA("meter", "show_other", g_showOther ? "1" : "0", path);
    WritePrivateProfileStringA("overlay", "col_dps", g_ov.dps ? "1" : "0", path);
    WritePrivateProfileStringA("overlay", "col_hits", g_ov.hits ? "1" : "0", path);
    WritePrivateProfileStringA("overlay", "col_crit", g_ov.crit ? "1" : "0", path);
}

// Each player's color (by player number), the same on the menu page and the on-screen window.
static const ImU32 SLOT_COLORS[4] = {IM_COL32(226, 84, 58, 255), IM_COL32(236, 160, 34, 255),
                                     IM_COL32(32, 172, 214, 255), IM_COL32(58, 168, 108, 255)};
static const ImU32 OTHER_COLOR = IM_COL32(120, 120, 130, 255);
static ImU32 SourceColor(const Source& s) { return s.index >= 0 && s.index < 4 ? SLOT_COLORS[s.index] : OTHER_COLOR; }

// A header row whose number columns are right-aligned like their numbers (TableHeadersRow
// puts every label on the left).
static void HeaderRow(int cols, int leftCols)
{
    ImGui::TableNextRow(ImGuiTableRowFlags_Headers);
    for (int c = 0; c < cols; c++) {
        if (!ImGui::TableSetColumnIndex(c)) continue;
        const char* name = ImGui::TableGetColumnName(c);
        ImGui::PushID(c);
        if (c < leftCols) {
            ImGui::TableHeader(name);
        } else {
            float w = ImGui::CalcTextSize(name).x, avail = ImGui::GetContentRegionAvail().x;
            if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
            ImGui::TableHeader(name);
        }
        ImGui::PopID();
    }
}

static void DrawTable(const char* id, const Table& t)
{
    double secs = t.first ? (std::max)(1.0, (t.last - t.first) / 1000.0) : 0;
    std::vector<Source> rows = t.src;
    std::sort(rows.begin(), rows.end(), [](const Source& a, const Source& b) { return a.dmg > b.dmg; });
    if (!ImGui::BeginTable(id, 6, ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp)) return;
    ImGui::TableSetupColumn("Who", ImGuiTableColumnFlags_WidthStretch, 3.0f);
    ImGui::TableSetupColumn("Damage", ImGuiTableColumnFlags_WidthStretch, 1.2f);
    ImGui::TableSetupColumn("Share", ImGuiTableColumnFlags_WidthStretch, 2.2f);
    ImGui::TableSetupColumn("DPS", ImGuiTableColumnFlags_WidthStretch, 0.9f);
    ImGui::TableSetupColumn("Hits/attack", ImGuiTableColumnFlags_WidthStretch, 1.3f);
    ImGui::TableSetupColumn("Crit rate", ImGuiTableColumnFlags_WidthStretch, 1.1f);
    ImGui::TableHeadersRow();
    int me = MyIndex();
    for (const Source& s : rows) {
        if (!g_showOther && s.index < 0) continue;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        const char* cls = s.label[0] == 'P' && s.label[1] >= '1' && s.label[1] <= '4' && s.label[2] == ' ' ? s.label + 3
                                                                                                          : s.label;
        bool you = s.index >= 0 && s.index == me && InOnlineRoom();
        if (s.name[0]) ImGui::Text("%s (%s)%s", s.name, cls, you ? " - you" : "");
        else ImGui::Text("%s%s", s.label, you ? " - you" : "");
        ImGui::TableNextColumn();
        ImGui::Text("%lld", s.dmg);
        if (s.poison && ImGui::IsItemHovered()) ImGui::SetTooltip("%lld of it from poison.", s.poison);
        ImGui::TableNextColumn();
        float share = t.total ? (float)((double)s.dmg / t.total) : 0.0f;
        char pct[16];
        sprintf_s(pct, "%.0f%%", share * 100);
        ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImGui::ColorConvertU32ToFloat4(SourceColor(s)));
        ImGui::ProgressBar(share, ImVec2(-FLT_MIN, 0), pct);
        ImGui::PopStyleColor();
        ImGui::TableNextColumn();
        ImGui::Text("%.0f", secs ? s.dmg / secs : 0.0);
        ImGui::TableNextColumn();
        ImGui::Text("%.2f", s.attacks ? (double)s.hits / s.attacks : 0.0);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip("%d attacks landed %d hits.\nOne attack can hit several times.", s.attacks, s.hits);
        ImGui::TableNextColumn();
        ImGui::Text("%.0f%%", s.hits ? 100.0 * s.crits / s.hits : 0.0);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("%d of %d hits were critical.", s.crits, s.hits);
    }
    ImGui::EndTable();
    ImGui::TextDisabled("%lld damage in %.0f s (first hit to last).", t.total, secs);
}

static void DrawLines(const std::deque<Line>& lines, ULONGLONG start)
{
    float h = ImGui::GetTextLineHeightWithSpacing() * 14;
    if (!ImGui::BeginChild("lines", ImVec2(0, h), true)) {
        ImGui::EndChild();
        return;
    }
    // Keep showing the newest line while the view is at the bottom; scrolled up, it stays put.
    bool atBottom = ImGui::GetScrollY() >= ImGui::GetScrollMaxY() - 1.0f;
    ImGuiListClipper clip;
    clip.Begin((int)lines.size());
    while (clip.Step())
        for (int i = clip.DisplayStart; i < clip.DisplayEnd; i++) {
            const Line& l = lines[i];
            double t = start && l.at >= start ? (l.at - start) / 1000.0 : 0;
            int m = (int)(t / 60);
            char what[48];
            if (l.kind == K_FUMBLE) strcpy_s(what, "Fumble!");
            else if (l.crits) sprintf_s(what, "%d Hit, %d Critical", l.hits, l.crits);
            else sprintf_s(what, "%d Hit", l.hits);
            ImVec4 col = l.kind == K_CRIT || l.crits ? ImVec4(1.0f, 0.85f, 0.3f, 1.0f)
                         : l.kind == K_FUMBLE        ? ImVec4(0.65f, 0.65f, 0.65f, 1.0f)
                                                     : ImGui::GetStyleColorVec4(ImGuiCol_Text);
            ImGui::TextDisabled("%2d:%04.1f", m, t - m * 60.0);
            ImGui::SameLine();
            ImGui::TextColored(col, "%s -> %s  %s  %d damage", l.atk, l.tgt, what, l.dmg);
        }
    if (atBottom) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();
}

// ---- the on-screen window ----
// Rows like the Relink damage meters: each player's name sits on a bar in their player color,
// as long as their share of the top damage; numbers to the right, share last. The header holds
// the boss and its HP (while one is fought) and the time; its buttons show only while the menu is
// open, because the window gets no clicks otherwise.

static void Num(char* out, size_t n, double v)
{
    if (v >= 1e6) sprintf_s(out, n, "%.2fm", v / 1e6);
    else if (v >= 1e4) sprintf_s(out, n, "%.1fk", v / 1e3);
    else sprintf_s(out, n, "%.0f", v);
}

static void RightText(const char* t)
{
    float w = ImGui::CalcTextSize(t).x, avail = ImGui::GetContentRegionAvail().x;
    if (avail > w) ImGui::SetCursorPosX(ImGui::GetCursorPosX() + avail - w);
    ImGui::TextUnformatted(t);
}

static void ResetPosition()
{
    ImGuiIO& io = ImGui::GetIO();
    g_ov.x = io.DisplaySize.x * 0.62f, g_ov.y = io.DisplaySize.y * 0.20f;
    g_ov.w = io.DisplaySize.x * 0.34f, g_ov.h = io.DisplaySize.y * 0.22f;
    g_ovPlace = true;
    SaveSettings();
}

static void ResetCounts()
{
    EnterCriticalSection(&g_cs);
    NewQuest();
    g_fights.clear();
    LeaveCriticalSection(&g_cs);
    Log("counts reset from the menu");
}

// The table as text, for pasting into a chat (names included: the player chose to copy it).
static void CopyTable(const Table& t, const char* title, double secs)
{
    std::vector<Source> rows = t.src;
    std::sort(rows.begin(), rows.end(), [](const Source& a, const Source& b) { return a.dmg > b.dmg; });
    std::string out;
    char b[200];
    sprintf_s(b, "Damage Meter - %s, %d:%02d\n", title, (int)secs / 60, (int)secs % 60);
    out += b;
    for (const Source& r : rows) {
        if (!g_showOther && r.index < 0) continue;
        sprintf_s(b, "%s: %lld (%.0f%%), %.0f DPS, %.2f hits/attack, %.0f%% crit\n", r.name[0] ? r.name : r.label,
                  r.dmg, t.total ? 100.0 * r.dmg / t.total : 0.0, secs ? r.dmg / secs : 0.0,
                  r.attacks ? (double)r.hits / r.attacks : 0.0, r.hits ? 100.0 * r.crits / r.hits : 0.0);
        out += b;
    }
    ImGui::SetClipboardText(out.c_str());
}

static void DrawOverlayOptions()
{
    bool ch = false;
    ImGui::TextDisabled("Damage Meter options");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    ImGui::SliderFloat("Opacity", &g_ov.alpha, 0.0f, 1.0f, "%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 10);
    ImGui::SliderFloat("Text size", &g_ov.scale, 0.5f, 2.5f, "%.2f");
    ch |= ImGui::IsItemDeactivatedAfterEdit();
    ImGui::Separator();
    ch |= ImGui::Checkbox("DPS", &g_ov.dps);
    ch |= ImGui::Checkbox("Hits per attack", &g_ov.hits);
    ch |= ImGui::Checkbox("Crit rate", &g_ov.crit);
    ch |= ImGui::Checkbox("Other sources", &g_showOther);
    ImGui::Separator();
    if (ImGui::Selectable("Reset position")) ResetPosition();
    if (ImGui::Selectable("Hide the window")) {
        g_ov.on = false;
        ch = true;
    }
    if (ch) SaveSettings();
}

static void DrawOverlay()
{
    if (!g_ov.on) return;
    bool menu = MenuOpen();
    if (g_ovMenuWas && !menu && g_ovMoved) {  // save where it was put when the menu closes
        SaveSettings();
        g_ovMoved = false;
    }
    g_ovMenuWas = menu;
    EnterCriticalSection(&g_cs);
    const Fight* cur = nullptr;
    for (size_t i = g_fights.size(); i-- > 0;)
        if (g_fights[i].quest == g_questNo && !g_fights[i].over) {
            cur = &g_fights[i];
            break;
        }
    Table t = cur ? cur->t : g_quest;
    char boss[64] = "";
    if (cur) {
        if (cur->maxHp > 0) sprintf_s(boss, "%s  HP %.0f%%", cur->name, 100.0 * (std::max)(0, cur->hp) / cur->maxHp);
        else strcpy_s(boss, cur->name);
    }
    LeaveCriticalSection(&g_cs);
    if (t.src.empty() && !menu) return;
    if (!menu) g_ovHot = false;

    ImGuiIO& io = ImGui::GetIO();
    if (g_ovPlace) {
        ImGui::SetNextWindowPos(ImVec2(g_ov.x, g_ov.y), ImGuiCond_Always);
        if (g_ov.w > 0 && g_ov.h > 0) ImGui::SetNextWindowSize(ImVec2(g_ov.w, g_ov.h), ImGuiCond_Always);
        g_ovPlace = false;
    } else {
        ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.62f, io.DisplaySize.y * 0.20f), ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x * 0.34f, io.DisplaySize.y * 0.22f), ImGuiCond_FirstUseEver);
    }
    float a = g_ovHot ? 1.0f : g_ov.alpha;  // opaque while being handled
    ImGui::SetNextWindowBgAlpha(a);
    ImVec4 border = ImGui::GetStyleColorVec4(ImGuiCol_Border), head = ImGui::GetStyleColorVec4(ImGuiCol_TableHeaderBg);
    border.w *= a, head.w *= a;
    ImGui::PushStyleColor(ImGuiCol_Border, border);
    ImGui::PushStyleColor(ImGuiCol_TableHeaderBg, head);
    ImGuiWindowFlags fl = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoNav |
                          ImGuiWindowFlags_NoFocusOnAppearing | ImGuiWindowFlags_NoScrollbar |
                          ImGuiWindowFlags_NoSavedSettings;
    if (!menu) fl |= ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize;
    bool shown = ImGui::Begin("Damage Meter##overlay", nullptr, fl);
    ImGui::PopStyleColor(2);
    if (!shown) {
        ImGui::End();
        return;
    }
    ImGui::SetWindowFontScale(g_ov.scale);
    ImVec2 pos = ImGui::GetWindowPos(), size = ImGui::GetWindowSize();
    if (menu && (pos.x != g_ov.x || pos.y != g_ov.y || size.x != g_ov.w || size.y != g_ov.h)) {
        g_ov.x = pos.x, g_ov.y = pos.y, g_ov.w = size.x, g_ov.h = size.y;
        g_ovMoved = true;
    }
    double secs = t.first ? (std::max)(1.0, (t.last - t.first) / 1000.0) : 0;

    // header: title, boss and HP, time, and (menu open) the buttons
    ImGui::TextUnformatted("Damage Meter");
    if (boss[0]) {
        ImGui::SameLine();
        ImGui::TextDisabled("  %s", boss);
    }
    char time[16];
    sprintf_s(time, "%02d:%02d", (int)secs / 60, (int)secs % 60);
    float right = ImGui::GetWindowContentRegionMax().x;
    float bw = menu ? ImGui::CalcTextSize("Options").x + ImGui::CalcTextSize("Reset").x + ImGui::CalcTextSize("Copy").x +
                          ImGui::GetStyle().FramePadding.x * 6 + ImGui::GetStyle().ItemSpacing.x * 3
                    : 0.0f;
    ImGui::SameLine(right - bw - ImGui::CalcTextSize(time).x - ImGui::GetStyle().ItemSpacing.x);
    ImGui::TextDisabled("%s", time);
    if (menu) {
        ImGui::SameLine();
        if (ImGui::SmallButton("Copy")) CopyTable(t, boss[0] ? boss : "quest", secs);
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Copy the table as text");
        ImGui::SameLine();
        if (ImGui::SmallButton("Reset")) ResetCounts();
        if (ImGui::IsItemHovered()) ImGui::SetTooltip("Start the counts over");
        ImGui::SameLine();
        if (ImGui::SmallButton("Options")) ImGui::OpenPopup("ovopts");
        if (ImGui::BeginPopup("ovopts")) {
            DrawOverlayOptions();
            ImGui::EndPopup();
        }
    }

    {
        if (menu && t.src.empty()) ImGui::TextDisabled("Drag to move, corner to resize.");
        std::vector<Source> rows;
        for (const Source& r : t.src)
            if (g_showOther || r.index >= 0) rows.push_back(r);
        std::sort(rows.begin(), rows.end(), [](const Source& x, const Source& y) { return x.dmg > y.dmg; });
        int cols = 3 + g_ov.dps + g_ov.hits + g_ov.crit;
        if (!rows.empty() && ImGui::BeginTable("ov", cols, ImGuiTableFlags_SizingStretchProp)) {
            ImGui::TableSetupColumn("Name", ImGuiTableColumnFlags_WidthStretch, 3.4f);
            ImGui::TableSetupColumn("DMG", ImGuiTableColumnFlags_WidthStretch, 1.1f);
            if (g_ov.dps) ImGui::TableSetupColumn("DPS", ImGuiTableColumnFlags_WidthStretch, 0.9f);
            if (g_ov.hits) ImGui::TableSetupColumn("Hits/atk", ImGuiTableColumnFlags_WidthStretch, 1.0f);
            if (g_ov.crit) ImGui::TableSetupColumn("Crit", ImGuiTableColumnFlags_WidthStretch, 0.8f);
            ImGui::TableSetupColumn("%", ImGuiTableColumnFlags_WidthStretch, 0.7f);
            HeaderRow(cols, 1);
            int64_t top = rows[0].dmg > 0 ? rows[0].dmg : 1;
            for (const Source& r : rows) {
                ImGui::TableNextRow();
                ImGui::TableNextColumn();
                // name on a bar in the player's color, as long as their share of the top damage
                char label[80];
                if (r.index >= 0 && r.index < 4) {
                    const char* cls = strchr(r.label, ' ');
                    if (r.name[0]) sprintf_s(label, "[%d] %s (%s)", r.index + 1, r.name, cls ? cls + 1 : "?");
                    else sprintf_s(label, "[%d] %s", r.index + 1, cls ? cls + 1 : r.label);
                } else {
                    strcpy_s(label, r.label);
                }
                ImDrawList* dl = ImGui::GetWindowDrawList();
                ImVec2 p = ImGui::GetCursorScreenPos();
                float w = ImGui::GetContentRegionAvail().x, h = ImGui::GetTextLineHeight();
                ImU32 col = SourceColor(r);
                dl->AddRectFilled(p, ImVec2(p.x + w * (float)((double)r.dmg / top), p.y + h), col);
                ImVec2 tp(p.x + ImGui::GetStyle().FramePadding.x * 0.5f, p.y);
                dl->PushClipRect(p, ImVec2(p.x + w, p.y + h), true);
                dl->AddText(ImVec2(tp.x + 1, tp.y + 1), IM_COL32(0, 0, 0, 220), label);  // shadow, readable on any bar
                dl->AddText(tp, IM_COL32(255, 255, 255, 255), label);
                dl->PopClipRect();
                ImGui::Dummy(ImVec2(w, h));
                char b[32];
                ImGui::TableNextColumn();
                Num(b, sizeof b, (double)r.dmg);
                RightText(b);
                if (g_ov.dps) {
                    ImGui::TableNextColumn();
                    Num(b, sizeof b, secs ? r.dmg / secs : 0.0);
                    RightText(b);
                }
                if (g_ov.hits) {
                    ImGui::TableNextColumn();
                    sprintf_s(b, "%.2f", r.attacks ? (double)r.hits / r.attacks : 0.0);
                    RightText(b);
                }
                if (g_ov.crit) {
                    ImGui::TableNextColumn();
                    sprintf_s(b, "%.0f%%", r.hits ? 100.0 * r.crits / r.hits : 0.0);
                    RightText(b);
                }
                ImGui::TableNextColumn();
                sprintf_s(b, "%.0f%%", t.total ? 100.0 * r.dmg / t.total : 0.0);
                RightText(b);
            }
            ImGui::EndTable();
        }
    }
    g_ovHot = menu && (ImGui::IsWindowHovered(ImGuiHoveredFlags_ChildWindows | ImGuiHoveredFlags_AllowWhenBlockedByPopup |
                                              ImGuiHoveredFlags_AllowWhenBlockedByActiveItem) ||
                       ImGui::IsPopupOpen("ovopts"));
    ImGui::End();
}

static void DrawOverlaySettings()
{
    if (!ImGui::CollapsingHeader("On-screen window")) return;
    if (!LoaderHasOverlays()) {
        ImGui::TextDisabled("Needs a newer mod loader (menu API 4).");
        return;
    }
    if (ImGui::Checkbox("Show the meter on screen", &g_ov.on)) SaveSettings();
    ImGui::SameLine();
    if (ImGui::Button("Reset position")) ResetPosition();
    ImGui::TextDisabled("While this menu is open: drag the window to move it, its corner to resize it, and its "
                        "Options button for opacity, text size and columns.");
}

static void DrawPage()
{
    ImGui::TextWrapped("Damage each party member has dealt, from the same hits the game's Log shows. "
                       "It changes nothing in the game. Counts start over at the first hit of each new quest.");
    if (ImGui::Checkbox("Show other sources (attacks the game doesn't credit to a player)", &g_showOther))
        SaveSettings();
    DrawOverlaySettings();
    EnterCriticalSection(&g_cs);
    Table quest = g_quest;
    std::vector<Fight> fights = g_fights;
    ULONGLONG start = g_questStart;
    uint64_t paths[3] = {g_pathHits[0], g_pathHits[1], g_pathHits[2]};
    int questNo = g_questNo;
    LeaveCriticalSection(&g_cs);
    if (ImGui::BeginTabBar("dm")) {
        if (ImGui::BeginTabItem("Meter")) {
            ImGui::Text("This quest");
            if (quest.src.empty()) ImGui::TextDisabled("No hits on enemies yet.");
            else DrawTable("quest", quest);
            for (size_t i = fights.size(); i-- > 0;) {
                const Fight& f = fights[i];
                if (f.quest != questNo) continue;  // a fight from an earlier quest
                ImGui::Separator();
                ImGui::Text("Boss: %s%s", f.name, f.hp <= 0 && f.t.total ? " (defeated)" : "");
                if (!f.over && f.maxHp > 0) ImGui::Text("HP here: %d / %d", f.hp, f.maxHp);
                char id[16];
                sprintf_s(id, "fight%d", (int)i);
                DrawTable(id, f.t);
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Damage log")) {
            EnterCriticalSection(&g_cs);
            std::deque<Line> lines = g_lines;  // only while this tab shows
            LeaveCriticalSection(&g_cs);
            if (lines.empty()) ImGui::TextDisabled("No hits on enemies yet this quest.");
            DrawLines(lines, start);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::Separator();
    if (ImGui::Button("Reset")) ResetCounts();
    ImGui::SameLine();
    ImGui::TextDisabled("Hits counted: %llu here, %llu from other PCs%s", paths[0], paths[1],
                        paths[2] ? " (and some from an unexpected caller: see mod.log)" : "");
}

// ---- start ----
static bool Hook()
{
    if (!CodeExecutable(LOG_DAMAGE) || !CodeAt(LOG_DAMAGE, "558bec6aff68") || !CodeAt(LOG_DAMAGE + 0x2E, "8bf9") ||
        !CodeAt(LINE_SET, "558bec6aff68") || !CodeAt(LINE_SET + 0x2E, "8bd9") || !CodeAt(STAGE_CTOR, "558bec6aff68") ||
        !CodeAt(STAGE_CTOR + 0x25, "8bf9"))
        return false;
    HookLock lock;
    bool ok = HookAt(LINE_SET, h_lineSet, (void**)&o_lineSet) && HookAt(STAGE_CTOR, h_stageCtor, (void**)&o_stageCtor) &&
              HookAt(LOG_DAMAGE, h_logDamage, (void**)&o_logDamage);
    Log(ok ? "battle Log hooks installed" : "hooks failed");
    if (ok && !(CodeAt(AILMENT_LOCAL, "558bec8b4508568b7174") && CodeAt(AILMENT_REMOTE, "558bec8b4974568b7508") &&
                HookAt(AILMENT_LOCAL, h_ailmentLocal, (void**)&o_ailmentLocal) &&
                HookAt(AILMENT_REMOTE, h_ailmentRemote, (void**)&o_ailmentRemote)))
        Log("can't tell who sets poison: it gets a row of its own");
    return true;
}

static DWORD WINAPI WaitThread(LPVOID)
{
    for (int i = 0; i < 1200; i++) {
        if (Hook()) return 0;
        Sleep(50);
    }
    Log("game code not as expected; Damage Meter is off");
    return 0;
}

void ModMain()
{
    InitializeCriticalSection(&g_cs);
    LoadSettings();
    AddMenuTab("Damage", DrawPage);
    AddOverlay(DrawOverlay);
}

void ModGameReady()
{
    if (!Hook()) CreateThread(nullptr, 0, WaitThread, nullptr, 0, nullptr);
}
