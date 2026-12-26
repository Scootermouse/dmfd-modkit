// dmfd_mod.ini (in the mod's folder): a preset name, or "Custom" to use the [solo]/[coop] values.
// Preset files (presets\*.ini, rebalance.ini in switched-on mods) add to the built-in presets.
#include "mod.h"
#include <cstdio>
#include <cstdlib>
#include <cmath>
#include <algorithm>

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

const char* const DT_NAMES[DT_COUNT] = { "Physical", "Magic", "Holy" };
const char* const DT_KEYS[DT_COUNT] = { "physical", "magic", "holy" };

ClassBal ClassVanilla()
{
    ClassBal b;
    for (float& v : b.dealt) v = 1.0f;
    for (float& v : b.taken) v = 1.0f;
    for (auto& t : b.dealtType) for (float& v : t) v = 1.0f;
    return b;
}

static void TypeKey(char* out, int n, int c, int t)
{
    sprintf_s(out, n, "%s_dealt_%s", CLASS_KEYS[c], DT_KEYS[t]);
}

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

static const char* const BUILTIN_NAMES[] = { "Vanilla", "Light", "Easy", "Story" };
static const int BUILTIN_COUNT = 4;

// A preset file: the same sections and keys as dmfd_mod.ini, plus [preset] name=.
struct FilePreset {
    char name[32];
    std::string from;  // shown to the player, e.g. mods\Foo\rebalance.ini
    Profile solo, coop;
    ClassBal classes;
    WitchBal witch;
};

static CRITICAL_SECTION g_lock;
static Settings g_settings;
static char g_path[MAX_PATH];
static FILETIME g_mtime;
static std::vector<FilePreset> g_files;  // under g_lock
static std::string g_filesSig;           // the preset files and their times, to notice changes

static const char DEFAULT_INI[] =
    "; Rebalance settings. 1.0 = vanilla. Everything starts vanilla;\n"
    "; change things here or in the in-game menu (its Balance and Classes tabs).\n"
    "; Changes apply while the game runs.\n"
    ";\n"
    "; preset = Vanilla, Light, Easy or Story (the same for everyone who picks it),\n"
    ";          or Custom to use the [solo] and [coop] values below,\n"
    ";          or the name of a preset file (see below).\n"
    "; Preset files: any .ini in mods\\Rebalance\\presets, and rebalance.ini in the folder of\n"
    ";   any switched-on mod. They use the sections and keys of this file, plus\n"
    ";   [preset] name=... (else the mod's name or the file name). A key they leave out is\n"
    ";   1.0. Picking one in the menu copies all its values (Balance, Classes, Witch) here;\n"
    ";   changing any of them afterwards turns the preset into Custom. If the file goes\n"
    ";   away, Rebalance keeps its last values as Custom.\n"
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
    "; <class>_dealt_physical, _dealt_magic and _dealt_holy: only that kind of damage, on top\n"
    "; of <class>_dealt, e.g. empress_dealt_holy=1.25.\n"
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

// A number from an ini. who = null for dmfd_mod.ini (out-of-range values are clamped, as
// before); a preset file's name otherwise: bad values are left at def and logged.
static float ReadF(const char* path, const char* sec, const char* key, float def, const char* who = nullptr)
{
    char buf[64];
    GetPrivateProfileStringA(sec, key, "", buf, sizeof buf, path);
    Trim(buf);
    if (!*buf) return def;
    char* end;
    double v = strtod(buf, &end);
    if (!who) {
        if (end == buf || !std::isfinite(v)) return def;
        return (float)(v < 0 ? 0 : v > 100 ? 100 : v);
    }
    if (end == buf || *end || !std::isfinite(v) || v < 0 || v > 100) {
        Log("preset %s: [%s] %s=%s is not a number from 0 to 100; ignored", who, sec, key, buf);
        return def;
    }
    return (float)v;
}

// Everything a preset carries. Left-out keys are the game's own values.
struct Values { Profile solo, coop; ClassBal classes; WitchBal witch; };

static void ReadValues(const char* path, Values& v, const char* who)
{
    for (int k = 0; k < K_COUNT; k++) {
        v.solo.m[k] = ReadF(path, "solo", KIND_KEYS[k], 1.0f, who);
        v.coop.m[k] = ReadF(path, "coop", KIND_KEYS[k], 1.0f, who);
    }
    for (int c = 0; c < CLS_COUNT; c++) {
        char key[32];
        sprintf_s(key, "%s_dealt", CLASS_KEYS[c]);
        v.classes.dealt[c] = ReadF(path, "classes", key, 1.0f, who);
        sprintf_s(key, "%s_taken", CLASS_KEYS[c]);
        v.classes.taken[c] = ReadF(path, "classes", key, 1.0f, who);
        for (int t = 0; t < DT_COUNT; t++) {
            TypeKey(key, sizeof key, c, t);
            v.classes.dealtType[t][c] = ReadF(path, "classes", key, 1.0f, who);
        }
    }
    for (int sp = 0; sp < WS_COUNT; sp++)
        for (int m = 0; m < WM_COUNT; m++)
            for (int l = 0; l < WL_COUNT; l++) {
                char key[48];
                WitchKey(key, sizeof key, sp, m, l);
                v.witch.f[sp][m][l] = ReadF(path, "witch", key, 1.0f, who);
            }
    v.witch.owl = ReadF(path, "witch", "familiar", 1.0f, who);
    v.witch.regen = ReadF(path, "witch", "regen", 1.0f, who);
    v.witch.surgeStart = ReadF(path, "witch", "surge_start", 0.0f, who);
    v.witch.surgeDrain = ReadF(path, "witch", "surge_drain", 1.0f, who);
    v.witch.surgeCast = ReadF(path, "witch", "surge_cast", 1.0f, who);
    v.witch.dpGain = ReadF(path, "witch", "dp_gain", 1.0f, who);
}

static bool KnownKey(const char* sec, const char* key)
{
    if (!_stricmp(sec, "preset")) return !_stricmp(key, "name");
    if (!_stricmp(sec, "solo") || !_stricmp(sec, "coop")) {
        for (const char* k : KIND_KEYS) if (!_stricmp(k, key)) return true;
        return false;
    }
    char buf[48];
    if (!_stricmp(sec, "classes")) {
        for (int c = 0; c < CLS_COUNT; c++) {
            sprintf_s(buf, "%s_dealt", CLASS_KEYS[c]);
            if (!_stricmp(buf, key)) return true;
            sprintf_s(buf, "%s_taken", CLASS_KEYS[c]);
            if (!_stricmp(buf, key)) return true;
            for (int t = 0; t < DT_COUNT; t++) {
                TypeKey(buf, sizeof buf, c, t);
                if (!_stricmp(buf, key)) return true;
            }
        }
        return false;
    }
    if (!_stricmp(sec, "witch")) {
        static const char* const more[] = { "familiar", "regen", "surge_start", "surge_drain", "surge_cast", "dp_gain" };
        for (const char* k : more) if (!_stricmp(k, key)) return true;
        for (int sp = 0; sp < WS_COUNT; sp++)
            for (int m = 0; m < WM_COUNT; m++)
                for (int l = 0; l < WL_COUNT; l++) {
                    WitchKey(buf, sizeof buf, sp, m, l);
                    if (!_stricmp(buf, key)) return true;
                }
        return false;
    }
    return true;  // [mod] or anything else: not ours to judge
}

// Log keys a preset file has that Rebalance doesn't know (typos, usually).
static void CheckKeys(const char* path, const char* who)
{
    static const char* const secs[] = { "preset", "solo", "coop", "classes", "witch" };
    for (const char* sec : secs) {
        char keys[8192];
        DWORD n = GetPrivateProfileStringA(sec, nullptr, "", keys, sizeof keys, path);
        for (const char* k = keys; k < keys + n && *k; k += strlen(k) + 1)
            if (!KnownKey(sec, k)) Log("preset %s: [%s] %s is not a Rebalance setting; ignored", who, sec, k);
    }
}

static bool IsBuiltinOrCustom(const char* name)
{
    if (!_stricmp(name, "Custom")) return true;
    for (const char* b : BUILTIN_NAMES) if (!_stricmp(b, name)) return true;
    return false;
}

// One candidate preset file: its path, what to show the player, and the fallback name.
struct Candidate { std::string path, shown, fallback; };

static void AddIfFile(std::vector<Candidate>& out, std::string& sig, const std::string& path, const std::string& shown,
                      const std::string& fallback)
{
    WIN32_FILE_ATTRIBUTE_DATA a;
    if (!GetFileAttributesExA(path.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY))
        return;
    char t[64];
    sprintf_s(t, " %lu %lu %lu\n", a.ftLastWriteTime.dwHighDateTime, a.ftLastWriteTime.dwLowDateTime, a.nFileSizeLow);
    sig += path + t;
    out.push_back({ path, shown, fallback });
}

// Every preset file there is right now. Cheap: names and file times only.
static std::vector<Candidate> FindPresetFiles(std::string& sig)
{
    std::vector<Candidate> out;
    std::string mods = std::string(GameDir()) + "\\mods";
    WIN32_FIND_DATAA fd;
    // mods\Rebalance\presets\*.ini
    std::string own = std::string(ModDir()) + "\\presets";
    HANDLE h = FindFirstFileA((own + "\\*.ini").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            std::string file = fd.cFileName, base = file.substr(0, file.size() - 4);
            const char* modName = strrchr(ModDir(), '\\') ? strrchr(ModDir(), '\\') + 1 : ModDir();
            AddIfFile(out, sig, own + "\\" + file, std::string("mods\\") + modName + "\\presets\\" + file, base);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    // rebalance.ini in every switched-on mod's folder (data or code mod)
    h = FindFirstFileA((mods + "\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fd.cFileName[0] == '.') continue;
            std::string dir = mods + "\\" + fd.cFileName, ini = dir + "\\mod.ini";
            if (GetFileAttributesA(ini.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
            if (GetPrivateProfileIntA("mod", "enabled", 1, ini.c_str()) == 0) continue;
            char name[64];
            GetPrivateProfileStringA("mod", "name", fd.cFileName, name, sizeof name, ini.c_str());
            Trim(name);
            AddIfFile(out, sig, dir + "\\rebalance.ini", std::string("mods\\") + fd.cFileName + "\\rebalance.ini",
                      *name ? name : fd.cFileName);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    return out;
}

// Look for preset files; read them if anything changed. true if the list changed.
static bool ScanPresets()
{
    std::string sig;
    std::vector<Candidate> found = FindPresetFiles(sig);
    EnterCriticalSection(&g_lock);
    bool same = sig == g_filesSig;
    LeaveCriticalSection(&g_lock);
    if (same) return false;

    std::vector<FilePreset> files;
    for (const Candidate& c : found) {
        FilePreset p{};
        char name[64];
        GetPrivateProfileStringA("preset", "name", "", name, sizeof name, c.path.c_str());
        Trim(name);
        strncpy_s(p.name, *name ? name : c.fallback.c_str(), _TRUNCATE);
        p.from = c.shown;
        if (IsBuiltinOrCustom(p.name)) {
            Log("preset file %s: the name '%s' is taken by a built-in preset; skipped", c.shown.c_str(), p.name);
            continue;
        }
        bool dup = false;
        for (const FilePreset& q : files) dup |= !_stricmp(q.name, p.name);
        if (dup) {
            Log("preset file %s: another preset file is already called '%s'; skipped", c.shown.c_str(), p.name);
            continue;
        }
        Values v;
        ReadValues(c.path.c_str(), v, c.shown.c_str());
        CheckKeys(c.path.c_str(), c.shown.c_str());
        p.solo = v.solo;
        p.coop = v.coop;
        p.classes = v.classes;
        p.witch = v.witch;
        files.push_back(p);
    }
    std::sort(files.begin(), files.end(), [](const FilePreset& a, const FilePreset& b) { return _stricmp(a.name, b.name) < 0; });
    if (files.empty()) Log("preset files: none");
    for (const FilePreset& p : files) Log("preset file: '%s' from %s", p.name, p.from.c_str());
    EnterCriticalSection(&g_lock);
    g_files = files;
    g_filesSig = sig;
    LeaveCriticalSection(&g_lock);
    return true;
}

static bool FindFilePreset(const char* name, FilePreset* out)
{
    EnterCriticalSection(&g_lock);
    bool found = false;
    for (const FilePreset& p : g_files)
        if (!_stricmp(p.name, name)) {
            if (out) *out = p;
            found = true;
            break;
        }
    LeaveCriticalSection(&g_lock);
    return found;
}

std::vector<std::string> PresetNames()
{
    std::vector<std::string> names(BUILTIN_NAMES, BUILTIN_NAMES + BUILTIN_COUNT);
    EnterCriticalSection(&g_lock);
    for (const FilePreset& p : g_files) names.push_back(p.name);
    LeaveCriticalSection(&g_lock);
    names.push_back("Custom");
    return names;
}

bool PresetIsFile(const char* name, std::string* from)
{
    FilePreset p;
    if (!FindFilePreset(name, &p)) return false;
    if (from) *from = p.from;
    return true;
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
    for (int i = 0; i < BUILTIN_COUNT; i++)
        if (!_stricmp(BUILTIN_NAMES[i], s.preset)) p = i;
    FilePreset fp;
    if (p >= 0) {
        strcpy_s(s.preset, BUILTIN_NAMES[p]);
        s.solo = s.coop = PRESETS[p];
    } else if (FindFilePreset(s.preset, &fp)) {
        // A preset file's values are copied in whole, Custom values included: if the
        // file goes away later, Custom carries on with them.
        strcpy_s(s.preset, fp.name);
        s.solo = s.customSolo = fp.solo;
        s.coop = s.customCoop = fp.coop;
        s.classes = fp.classes;
        s.witch = fp.witch;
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
    s.classesCoop = net.synced ? net.hostClasses : ClassVanilla();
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
    for (int c = 0; c < CLS_COUNT; c++)
        for (int t = 0; t < DT_COUNT; t++)
            if (s.classes.dealtType[t][c] != 1.0f || s.classesCoop.dealtType[t][c] != 1.0f)
                Log("  %-13s %s dealt %.2f  coop %.2f", CLASS_NAMES[c], DT_NAMES[t], s.classes.dealtType[t][c],
                    s.classesCoop.dealtType[t][c]);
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
        for (int t = 0; t < DT_COUNT; t++) {
            g_classTypeFix[0][t][c] = (int32_t)lround(s.classesCoop.dealtType[t][c] * 65536.0);
            g_classTypeFix[1][t][c] = (int32_t)lround(s.classes.dealtType[t][c] * 65536.0);
        }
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
            for (int t = 0; t < DT_COUNT; t++) {
                TypeKey(key, sizeof key, c, t);
                WriteF("classes", key, s.classes.dealtType[t][c]);
            }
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
    Values v;
    ReadValues(g_path, v, nullptr);
    s.customSolo = v.solo;
    s.customCoop = v.coop;
    s.classes = v.classes;
    s.witch = v.witch;
    bool file = FindFilePreset(s.preset, nullptr);
    if (!file && !IsBuiltinOrCustom(s.preset))
        Log("preset '%s' not found (its file is gone, or its mod is switched off); using Custom with the last values",
            s.preset);
    // A preset file that changed since it was picked: keep dmfd_mod.ini's copy up to date,
    // so Custom has the latest values if the file goes away.
    bool save = false;
    if (file) {
        Settings r = s;
        SettingsResolve(r);
        save = memcmp(&r.customSolo, &s.customSolo, sizeof s.customSolo) ||
               memcmp(&r.customCoop, &s.customCoop, sizeof s.customCoop) ||
               memcmp(&r.classes, &s.classes, sizeof s.classes) || memcmp(&r.witch, &s.witch, sizeof s.witch);
        if (save) Log("preset file '%s' has new values; copied into dmfd_mod.ini", s.preset);
    }
    SettingsSet(s, save);
    if (!save) LogSettings(SettingsGet());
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
    ScanPresets();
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

// Preset files are read at start-up and when the player presses Refresh (a mod switched
// on or off, a file edited), not watched.
int SettingsRefreshPresets()
{
    if (ScanPresets()) {
        Log("preset files refreshed");
        Load();
    }
    EnterCriticalSection(&g_lock);
    int n = (int)g_files.size();
    LeaveCriticalSection(&g_lock);
    return n;
}
