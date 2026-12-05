// dmfd_mod.ini (in the mod's folder): a preset name, or "Custom" to use the [solo]/[coop] values.
#include "mod.h"
#include <cstdio>
#include <cstdlib>
#include <cmath>

volatile int32_t g_fix[2][K_COUNT];
volatile LONG g_dropsDirty;

const char* const KIND_KEYS[K_COUNT] = { "damage_taken", "damage_dealt", "enemy_hp", "boss_hp", "exp", "gold", "rare_drops" };
// Combat settings stay vanilla in co-op until they can be synced between players.
const bool KIND_COMBAT[K_COUNT] = { true, true, true, true, false, false, false };

//                                    taken  dealt  enemy  boss   exp    gold   rare
static const Profile PRESETS[] = {
    { 1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f,  1.0f },  // Vanilla
    { 0.8f,  1.0f,  0.9f,  0.85f, 1.25f, 1.25f, 1.5f },  // Light
    { 0.6f,  1.0f,  0.8f,  0.7f,  1.5f,  1.5f,  2.0f },  // Easy
    { 0.35f, 1.5f,  0.6f,  0.5f,  2.0f,  2.0f,  3.0f },  // Story
};
const char* const CLASS_NAMES[CLS_COUNT] = { "Empress", "Warrior", "Shinobi", "Witch", "Oracle", "Bandit" };
const char* const CLASS_KEYS[CLS_COUNT] = { "empress", "warrior", "shinobi", "witch", "oracle", "bandit" };

const char* const WS_NAMES[WS_COUNT] = { "Plain", "Fire", "Ice", "Thunder", "Wind", "Heal" };
const char* const WS_KEYS[WS_COUNT] = { "plain", "fire", "ice", "thunder", "wind", "heal" };
const char* const WM_NAMES[WM_COUNT] = { "Basic", "Condense", "Homing" };
const char* const WM_KEYS[WM_COUNT] = { "basic", "condense", "homing" };
const char* const WL_NAMES[WL_COUNT] = { "Lv1", "Lv2", "Lv3" };
const char* const WL_KEYS[WL_COUNT] = { "lv1", "lv2", "lv3" };
volatile int32_t g_witchFix[2][WS_COUNT][WM_COUNT][WL_COUNT];
volatile int32_t g_owlFix[2];
volatile int32_t g_regenFix[2];
volatile int32_t g_surgeStart[2];
volatile int32_t g_surgeDrainFix[2], g_surgeCastFix[2], g_dpGainFix[2];

WitchBal WitchVanilla()
{
    WitchBal w;
    for (auto& a : w.f) for (auto& b : a) for (float& v : b) v = 1.0f;
    w.owl = 1.0f;
    w.regen = 1.0f;
    w.surgeStart = 0.0f;
    w.surgeDrain = w.surgeCast = w.dpGain = 1.0f;
    return w;
}

static void WitchKey(char* out, int n, int sp, int m, int l)
{
    sprintf_s(out, n, "%s_%s_%s", WS_KEYS[sp], WM_KEYS[m], WL_KEYS[l]);
}

const char* const PRESET_NAMES[] = { "Vanilla", "Light", "Easy", "Story", "Custom" };
const int PRESET_COUNT = 5;

static CRITICAL_SECTION g_lock;
static Settings g_settings;
static char g_path[MAX_PATH];
static FILETIME g_mtime;

static const char DEFAULT_INI[] =
    "; Rebalance settings. 1.0 = vanilla. Everything starts vanilla;\n"
    "; change things here or in the in-game menu (its Balance and Classes tabs).\n"
    "; Changes apply while the game runs.\n"
    ";\n"
    "; preset = Vanilla, Light, Easy or Story (the same for everyone who picks it),\n"
    ";          or Custom to use the [solo] and [coop] values below.\n"
    "; [solo] applies when you're the only player in the quest, [coop] otherwise.\n"
    "; In co-op, damage and HP settings come from the host, and only when everyone in the\n"
    "; room has the mod (otherwise combat is vanilla). Your own [coop] combat values are\n"
    "; what you use when you host. EXP, gold and drops are always your own.\n"
    "; unlock_classes = 1: Oracle and Bandit are unlocked from the start (off by default;\n"
    ";   once the game saves, they stay unlocked in that save).\n"
    "[mod]\n"
    "preset=Vanilla\n"
    "unlock_classes=0\n"
    "config_version=3\n"
    "\n"
    "[solo]\n"
    "damage_taken=1.0   ; damage you take (healing unaffected; hits do at least 1)\n"
    "damage_dealt=1.0   ; damage enemies and bosses take from any source\n"
    "enemy_hp=1.0       ; regular enemy max HP\n"
    "boss_hp=1.0        ; boss max HP\n"
    "exp=1.0            ; EXP gained\n"
    "gold=1.0           ; gold gained during quests (shop sales unaffected)\n"
    "rare_drops=1.0     ; rare drop chance (capped at 100%)\n"
    "\n"
    "[coop]\n"
    "damage_taken=1.0\n"
    "damage_dealt=1.0\n"
    "enemy_hp=1.0\n"
    "boss_hp=1.0\n"
    "exp=1.0\n"
    "gold=1.0\n"
    "rare_drops=1.0\n"
    "\n"
    "; Per-class damage, on top of damage_dealt / damage_taken above (1.0 = no change),\n"
    "; e.g. witch_dealt=1.4. Used solo and when you host; in co-op the host's apply.\n"
    "[classes]\n"
    "\n"
    "; Witch spells, on top of witch_dealt: <spell>_<type>_<level>, e.g. thunder_homing_lv2=1.5.\n"
    "; spell = plain, fire, ice, thunder, wind, or heal (how much Heal heals);\n"
    "; type = basic, condense, homing; level = lv1, lv2, lv3. familiar = her familiar;\n"
    "; regen = how much her Regen heals per tick; dp_gain = how much DP she gains.\n"
    "; Dragon Surge: surge_start = DP taken when it starts (0 in the game), surge_drain and\n"
    "; surge_cast = multipliers for its DP drain and for the DP each spell costs during it.\n"
    "; Used solo and when you host; in co-op the host's apply.\n"
    "[witch]\n";

static void Trim(char* s)
{
    if (char* sc = strchr(s, ';')) *sc = 0;
    for (char* e = s + strlen(s); e > s && (e[-1] == ' ' || e[-1] == '\t'); ) *--e = 0;
}

static float ReadF(const char* sec, const char* key, float def)
{
    char buf[64];
    GetPrivateProfileStringA(sec, key, "", buf, sizeof buf, g_path);
    char* end;
    double v = strtod(buf, &end);
    if (end == buf || !std::isfinite(v)) return def;
    return (float)(v < 0 ? 0 : v > 100 ? 100 : v);
}

static bool FileTime(FILETIME* ft)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(g_path, GetFileExInfoStandard, &a)) return false;
    *ft = a.ftLastWriteTime;
    return true;
}

void SettingsResolve(Settings& s)
{
    int p = -1;
    for (int i = 0; i < PRESET_COUNT - 1; i++)
        if (!_stricmp(PRESET_NAMES[i], s.preset)) p = i;
    if (p >= 0) {
        strcpy_s(s.preset, PRESET_NAMES[p]);
        s.solo = s.coop = PRESETS[p];
    } else {
        strcpy_s(s.preset, "Custom");
        s.solo = s.customSolo;
        s.coop = s.customCoop;
    }
    // Combat in co-op must match on every machine: the host's values when the
    // whole room has the mod, vanilla otherwise.
    s.coopHost = s.coop;
    NetState net = NetGet();
    for (int k = 0; k < K_COUNT; k++)
        if (KIND_COMBAT[k]) s.coop.m[k] = net.synced ? net.host.m[k] : 1.0f;
    for (int c = 0; c < CLS_COUNT; c++) {
        s.classesCoop.dealt[c] = net.synced ? net.hostClasses.dealt[c] : 1.0f;
        s.classesCoop.taken[c] = net.synced ? net.hostClasses.taken[c] : 1.0f;
    }
    s.witchCoop = net.synced ? net.hostWitch : WitchVanilla();
}

static void LogSettings(const Settings& s)
{
    Log("settings: preset %s%s", s.preset, s.unlockClasses ? ", Oracle and Bandit unlocked" : "");
    for (int k = 0; k < K_COUNT; k++)
        Log("  %-13s solo %.2f  coop %.2f", KIND_KEYS[k], s.solo.m[k], s.coop.m[k]);
    for (int c = 0; c < CLS_COUNT; c++)
        if (s.classes.dealt[c] != 1.0f || s.classes.taken[c] != 1.0f || s.classesCoop.dealt[c] != 1.0f ||
            s.classesCoop.taken[c] != 1.0f)
            Log("  %-13s dealt %.2f taken %.2f  coop dealt %.2f taken %.2f", CLASS_NAMES[c], s.classes.dealt[c],
                s.classes.taken[c], s.classesCoop.dealt[c], s.classesCoop.taken[c]);
    for (int sp = 0; sp < WS_COUNT; sp++)
        for (int m = 0; m < WM_COUNT; m++)
            for (int l = 0; l < WL_COUNT; l++)
                if (s.witch.f[sp][m][l] != 1.0f || s.witchCoop.f[sp][m][l] != 1.0f)
                    Log("  witch %s %s %s: %.2f  coop %.2f", WS_NAMES[sp], WM_NAMES[m], WL_NAMES[l], s.witch.f[sp][m][l],
                        s.witchCoop.f[sp][m][l]);
    const WitchBal& a = s.witch; const WitchBal& b = s.witchCoop;
    if (a.surgeStart != 0.0f || a.surgeDrain != 1.0f || a.surgeCast != 1.0f || b.surgeStart != 0.0f ||
        b.surgeDrain != 1.0f || b.surgeCast != 1.0f)
        Log("  witch surge: start %.2f DP drain %.2f cast %.2f  coop %.2f DP %.2f %.2f", a.surgeStart, a.surgeDrain,
            a.surgeCast, b.surgeStart, b.surgeDrain, b.surgeCast);
    if (a.dpGain != 1.0f || b.dpGain != 1.0f) Log("  witch DP gain: %.2f  coop %.2f", a.dpGain, b.dpGain);
    if (s.witch.regen != 1.0f || s.witchCoop.regen != 1.0f) Log("  witch regen: %.2f  coop %.2f", s.witch.regen, s.witchCoop.regen);
    if (s.witch.owl != 1.0f || s.witchCoop.owl != 1.0f) Log("  witch familiar: %.2f  coop %.2f", s.witch.owl, s.witchCoop.owl);
}

static void WriteF(const char* sec, const char* key, float v)
{
    char buf[32];
    sprintf_s(buf, "%.2f", v);
    WritePrivateProfileStringA(sec, key, buf, g_path);
}

void SettingsSet(const Settings& in, bool save)
{
    Settings s = in;
    SettingsResolve(s);
    EnterCriticalSection(&g_lock);
    g_settings = s;
    for (int k = 0; k < K_COUNT; k++) {
        g_fix[0][k] = (int32_t)lround(s.coop.m[k] * 65536.0);
        g_fix[1][k] = (int32_t)lround(s.solo.m[k] * 65536.0);
    }
    for (int c = 0; c < CLS_COUNT; c++) {
        g_classFix[0][0][c] = (int32_t)lround(s.classesCoop.dealt[c] * 65536.0);
        g_classFix[0][1][c] = (int32_t)lround(s.classesCoop.taken[c] * 65536.0);
        g_classFix[1][0][c] = (int32_t)lround(s.classes.dealt[c] * 65536.0);
        g_classFix[1][1][c] = (int32_t)lround(s.classes.taken[c] * 65536.0);
    }
    for (int sp = 0; sp < WS_COUNT; sp++)
        for (int m = 0; m < WM_COUNT; m++)
            for (int l = 0; l < WL_COUNT; l++) {
                g_witchFix[0][sp][m][l] = (int32_t)lround(s.witchCoop.f[sp][m][l] * 65536.0);
                g_witchFix[1][sp][m][l] = (int32_t)lround(s.witch.f[sp][m][l] * 65536.0);
            }
    g_owlFix[0] = (int32_t)lround(s.witchCoop.owl * 65536.0);
    g_owlFix[1] = (int32_t)lround(s.witch.owl * 65536.0);
    g_regenFix[0] = (int32_t)lround(s.witchCoop.regen * 65536.0);
    g_regenFix[1] = (int32_t)lround(s.witch.regen * 65536.0);
    for (int solo = 0; solo < 2; solo++) {
        const WitchBal& w = solo ? s.witch : s.witchCoop;
        g_surgeStart[solo] = (int32_t)lround(w.surgeStart * 100000.0);
        g_surgeDrainFix[solo] = (int32_t)lround(w.surgeDrain * 65536.0);
        g_surgeCastFix[solo] = (int32_t)lround(w.surgeCast * 65536.0);
        g_dpGainFix[solo] = (int32_t)lround(w.dpGain * 65536.0);
    }
    g_dropsDirty = 1;
    g_unlockClasses = s.unlockClasses;
    if (save) {
        WritePrivateProfileStringA("mod", "preset", s.preset, g_path);
        WritePrivateProfileStringA("mod", "unlock_classes", s.unlockClasses ? "1" : "0", g_path);
        for (int k = 0; k < K_COUNT; k++) {
            WriteF("solo", KIND_KEYS[k], s.customSolo.m[k]);
            WriteF("coop", KIND_KEYS[k], s.customCoop.m[k]);
        }
        for (int c = 0; c < CLS_COUNT; c++) {
            char key[32];
            sprintf_s(key, "%s_dealt", CLASS_KEYS[c]);
            WriteF("classes", key, s.classes.dealt[c]);
            sprintf_s(key, "%s_taken", CLASS_KEYS[c]);
            WriteF("classes", key, s.classes.taken[c]);
        }
        for (int sp = 0; sp < WS_COUNT; sp++)
            for (int m = 0; m < WM_COUNT; m++)
                for (int l = 0; l < WL_COUNT; l++) {
                    char key[48];
                    WitchKey(key, sizeof key, sp, m, l);
                    WriteF("witch", key, s.witch.f[sp][m][l]);
                }
        WriteF("witch", "familiar", s.witch.owl);
        WriteF("witch", "regen", s.witch.regen);
        WriteF("witch", "surge_start", s.witch.surgeStart);
        WriteF("witch", "surge_drain", s.witch.surgeDrain);
        WriteF("witch", "surge_cast", s.witch.surgeCast);
        WriteF("witch", "dp_gain", s.witch.dpGain);
        WritePrivateProfileStringA(nullptr, nullptr, nullptr, g_path);  // flush the profile cache
        FileTime(&g_mtime);  // our own write, not an outside edit
    }
    LeaveCriticalSection(&g_lock);
    if (save) LogSettings(s);
}

Settings SettingsGet()
{
    EnterCriticalSection(&g_lock);
    Settings s = g_settings;
    LeaveCriticalSection(&g_lock);
    return s;
}

static void Load()
{
    Settings s{};
    GetPrivateProfileStringA("mod", "preset", "Vanilla", s.preset, sizeof s.preset, g_path);
    Trim(s.preset);
    s.unlockClasses = GetPrivateProfileIntA("mod", "unlock_classes", 0, g_path) != 0;
    for (int k = 0; k < K_COUNT; k++) {
        s.customSolo.m[k] = ReadF("solo", KIND_KEYS[k], 1.0f);
        s.customCoop.m[k] = ReadF("coop", KIND_KEYS[k], 1.0f);
    }
    for (int c = 0; c < CLS_COUNT; c++) {
        char key[32];
        sprintf_s(key, "%s_dealt", CLASS_KEYS[c]);
        s.classes.dealt[c] = ReadF("classes", key, 1.0f);
        sprintf_s(key, "%s_taken", CLASS_KEYS[c]);
        s.classes.taken[c] = ReadF("classes", key, 1.0f);
    }
    for (int sp = 0; sp < WS_COUNT; sp++)
        for (int m = 0; m < WM_COUNT; m++)
            for (int l = 0; l < WL_COUNT; l++) {
                char key[48];
                WitchKey(key, sizeof key, sp, m, l);
                s.witch.f[sp][m][l] = ReadF("witch", key, 1.0f);
            }
    s.witch.owl = ReadF("witch", "familiar", 1.0f);
    s.witch.regen = ReadF("witch", "regen", 1.0f);
    s.witch.surgeStart = ReadF("witch", "surge_start", 0.0f);
    s.witch.surgeDrain = ReadF("witch", "surge_drain", 1.0f);
    s.witch.surgeCast = ReadF("witch", "surge_cast", 1.0f);
    s.witch.dpGain = ReadF("witch", "dp_gain", 1.0f);
    bool known = !_stricmp(s.preset, "Custom");
    for (int i = 0; i < PRESET_COUNT; i++) known |= !_stricmp(PRESET_NAMES[i], s.preset);
    if (!known) Log("unknown preset '%s', using Custom values", s.preset);
    SettingsSet(s, false);
    LogSettings(SettingsGet());
}

void SettingsInit(const char* dir)
{
    InitializeCriticalSection(&g_lock);
    sprintf_s(g_path, "%s\\dmfd_mod.ini", dir);
    if (GetFileAttributesA(g_path) == INVALID_FILE_ATTRIBUTES) {
        // carried over once from the stand-alone Rebalance (dinput8.dll) in the game folder
        char old[MAX_PATH];
        sprintf_s(old, "%s\\dmfd_mod.ini", GameDir());
        if (GetFileAttributesA(old) != INVALID_FILE_ATTRIBUTES && CopyFileA(old, g_path, TRUE)) {
            Log("settings carried over from the game folder's dmfd_mod.ini");
        } else {
            FILE* f;
            if (!fopen_s(&f, g_path, "w")) {
                fputs(DEFAULT_INI, f);
                fclose(f);
                Log("wrote default %s", strrchr(g_path, '\\') ? strrchr(g_path, '\\') + 1 : g_path);
            }
        }
    }
    FileTime(&g_mtime);
    Load();
}

bool SettingsPoll()
{
    FILETIME ft;
    EnterCriticalSection(&g_lock);
    bool changed = FileTime(&ft) && CompareFileTime(&ft, &g_mtime);
    if (changed) g_mtime = ft;
    LeaveCriticalSection(&g_lock);
    if (!changed) return false;
    Sleep(100);  // let the editor finish writing
    Load();
    return true;
}
