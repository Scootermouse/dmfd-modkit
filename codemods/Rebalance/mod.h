// Rebalance: damage / HP / EXP / gold / rare-drop multipliers, per-class damage, the
// host's settings shared online, and Oracle and Bandit unlocked from the start.
#pragma once
#include "../common/modbase.h"
#include <string>
#include <vector>

// ---- settings (settings.cpp, dmfd_mod.ini in the mod's folder) ----
enum Kind { K_TAKEN, K_DEALT, K_ENEMY_HP, K_BOSS_HP, K_EXP, K_GOLD, K_RARE, K_COUNT };

struct Profile { float m[K_COUNT]; };

// Per-class multipliers, on top of the profile's damage dealt/taken. Class
// index = the game's character type cPlWork00..05.
enum { CLS_COUNT = 6 };
// The damage path the game itself used for a hit (0xCC4560): weapons are Physical, spells and
// weapons with MAGIC_WEAPON Magic. dealtType is on top of dealt.
enum { DT_PHYSICAL, DT_MAGIC, DT_HOLY, DT_COUNT };
struct ClassBal { float dealt[CLS_COUNT], taken[CLS_COUNT], dealtType[DT_COUNT][CLS_COUNT]; };
extern const char* const DT_NAMES[DT_COUNT];  // Physical, Magic, Holy
extern const char* const DT_KEYS[DT_COUNT];   // ini names: <class>_dealt_<type>
ClassBal ClassVanilla();                      // all 1.0
extern const char* const CLASS_NAMES[CLS_COUNT];  // Empress, Warrior, Shinobi, Witch, Oracle, Bandit
extern const char* const CLASS_KEYS[CLS_COUNT];   // ini names

// Witch spells: a multiplier per spell, shot type and level (on top of the class's
// damage dealt). Spells = the plain bolt and the four enchants; types = Basic,
// Condense, Homing; levels = Lv1, Lv2, Lv3 (Power Ups). Plus her familiar (the owl).
// WS_HEAL scales how much her Heal spell heals (not damage).
enum { WS_PLAIN, WS_FIRE, WS_ICE, WS_THUNDER, WS_WIND, WS_HEAL, WS_COUNT, WS_OWL = WS_COUNT };
enum { WM_COUNT = 3, WL_COUNT = 3 };
struct WitchBal {
    float f[WS_COUNT][WM_COUNT][WL_COUNT];
    float owl;
    float regen;       // Regen's healing per tick
    float surgeStart;  // Dragon Surge: DP taken when it starts (the game takes none)
    float surgeDrain;  // ... x its DP drain
    float surgeCast;   // ... x the DP each spell costs during it
    float dpGain;      // x every DP gain
};
extern const char* const WS_NAMES[WS_COUNT];  // Plain, Fire, Ice, Thunder, Wind, Heal
extern const char* const WS_KEYS[WS_COUNT];
extern const char* const WM_NAMES[WM_COUNT];  // Basic, Condense, Homing
extern const char* const WM_KEYS[WM_COUNT];
extern const char* const WL_NAMES[WL_COUNT];  // Lv1, Lv2, Lv3
extern const char* const WL_KEYS[WL_COUNT];
WitchBal WitchVanilla();                       // all 1.0

struct Settings {
    char preset[32];           // a preset name or "Custom"
    Profile solo, coop;        // values in effect
    Profile customSolo, customCoop;  // what "Custom" uses (kept in the ini)
    Profile coopHost;          // our co-op values before syncing; combat ones are what we publish as host
    ClassBal classes;          // ours: used solo, and published when hosting
    ClassBal classesCoop;      // in effect in co-op: the host's, or all 1 when not synced
    WitchBal witch;            // ours: used solo, and published when hosting
    WitchBal witchCoop;        // in effect in co-op: the host's, or all 1 when not synced
    bool unlockClasses;        // Oracle and Bandit available from the start
};

extern const char* const KIND_KEYS[K_COUNT];   // ini names
extern const bool KIND_COMBAT[K_COUNT];        // vanilla in co-op for now
// Presets: the built-in ones (Vanilla, Light, Easy, Story), then preset files
// (mods\Rebalance\presets\*.ini and rebalance.ini in any switched-on mod's folder), then "Custom".
std::vector<std::string> PresetNames();
// A preset file's preset; from = where it came from (e.g. "mods\Foo\rebalance.ini").
bool PresetIsFile(const char* name, std::string* from = nullptr);
int SettingsRefreshPresets();  // read the preset files again (read once at start-up); how many there are

// Live multipliers as 16.16 fixed point, read by the hooks: [0] = co-op, [1] = solo.
extern volatile int32_t g_fix[2][K_COUNT];
extern volatile int32_t g_classFix[2][2][CLS_COUNT];  // [co-op/solo][dealt/taken][class], 16.16
extern volatile int32_t g_classTypeFix[2][DT_COUNT][CLS_COUNT];  // [co-op/solo][type][class] dealt, 16.16
extern volatile int32_t g_witchFix[2][WS_COUNT][WM_COUNT][WL_COUNT];  // [co-op/solo]..., 16.16
extern volatile int32_t g_owlFix[2];
extern volatile int32_t g_regenFix[2];
extern volatile int32_t g_surgeStart[2];  // DP units (100000 = 1 DP)
extern volatile int32_t g_surgeDrainFix[2], g_surgeCastFix[2], g_dpGainFix[2];
// The game's own per-hit multiplier for a Witch spell (from its tables), or 0 if unknown.
float WitchGameMul(int spell, int mode, int level);
extern volatile LONG g_dropsDirty;  // set when rare drop values may have changed

void SettingsInit(const char* dir);      // load or create dir\dmfd_mod.ini
bool SettingsPoll();                     // reload if the file changed; true if reloaded
Settings SettingsGet();
void SettingsResolve(Settings& s);       // fill solo/coop from preset or custom values
void SettingsSet(const Settings& s, bool save);  // apply live; optionally write the ini

// ---- patches ----
bool CodeReady();         // game code decrypted and unmodified at every hook site
bool PatchGame();         // verify and install all hooks; false (and nothing changed) on mismatch
void ApplyDrops(bool solo);
void ApplyHeals(bool solo);  // write the Heal rows into the game's heal table
void ApplyHeals(bool solo);  // write the Heal rows into the game's heal table
bool WitchHooksInit();   // Regen strength and Dragon Surge costs
void HealLogInit();      // (unused)
void HealWatchPoll();    // test builds: log what heals the Witch (mod thread)  // rewrite rare chances for the given profile
extern volatile LONG g_lastSolo;  // last solo state seen by a hook (-1 = none yet)
// Why IsSolo decided what it did; SOLO_ROOM + n = online room with n players.
enum { SOLO_NO_GAME, SOLO_NO_OBJ, SOLO_FLAG, SOLO_NO_ROOM, SOLO_ROOM_IDLE, SOLO_NOT_ONLINE, SOLO_ROOM };
extern volatile LONG g_soloWhy;
const char* SoloText(LONG why);  // e.g. "solo (offline)"
bool ModIsSolo();                // the game's own player-count check; call on the game thread

// ---- unlocks ----
bool UnlocksInit();  // hooks; needs MH_Initialize
extern volatile LONG g_unlockClasses;

// ---- online (net.cpp) ----
struct NetState {
    bool inRoom, hosting;
    int members;
    bool allModded;   // every member has the mod (same version)
    bool hostModded;  // the host published its values
    bool synced;      // both: co-op combat uses host values
    Profile host;     // the host's co-op combat values
    ClassBal hostClasses;
    WitchBal hostWitch;
};
void NetInit();
void NetPoll();      // background thread, a few times a second
NetState NetGet();

// ---- menu tabs (tabs.cpp) ----
void TabsInit();
