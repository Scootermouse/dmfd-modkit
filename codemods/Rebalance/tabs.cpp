// Rebalance's tabs in the loader's in-game menu: Balance, Classes and Witch.
#include "mod.h"
#include <cstdio>
#include <cmath>
#include "imgui.h"
#include <shellapi.h>
#pragma comment(lib, "shell32.lib")

static const char* const LABELS[K_COUNT] = { "Damage taken", "Damage dealt", "Enemy HP", "Boss HP", "EXP", "Gold", "Rare drops" };
static const char* const TIPS[K_COUNT] = {
    "Damage you take from enemies. Healing is unaffected; hits always do at least 1.",
    "Damage enemies and bosses take.",
    "Max HP of regular enemies. Applies to enemies that spawn after the change.",
    "Max HP of bosses. Applies to bosses that spawn after the change.",
    "EXP gained from quests.",
    "Gold gained during quests. Shop sales are unaffected.",
    "Chance of rare drops (capped at 100%).",
};
static const float RANGE[K_COUNT][2] = { { 0, 2 }, { 0.25f, 4 }, { 0.1f, 2 }, { 0.1f, 2 }, { 0.5f, 5 }, { 0.5f, 5 }, { 0.5f, 5 } };

// Which set of values is in use right now, and why.
static void Status()
{
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::TextDisabled("Solo values apply when you're the only player in a quest; Co-op values when others\n"
                        "play with you (combat values then come from the host, if everyone has Rebalance).");
    LONG why = g_soloWhy;
    NetState net = NetGet();
    const char* inUse;
    if (why < 0) inUse = "not known yet (it's checked once you're in a quest or a room)";
    else if (g_lastSolo == 1) inUse = "Solo values";
    else if (!net.inRoom) inUse = "Co-op values";
    else if (!net.synced) inUse = "Co-op values; combat is vanilla (not everyone in the room has Rebalance)";
    else if (net.hosting) inUse = "Co-op values; you're the host, so everyone uses your combat values";
    else inUse = "Co-op values; combat values come from the host";
    ImGui::Text("In use now: %s", inUse);
    ImGui::TextDisabled("Game state: %s", SoloText(why));
    if (net.inRoom) ImGui::TextDisabled("Online room: %d player(s), %s.", net.members, net.hosting ? "you're hosting" : "joined");
    ImGui::TextDisabled("Changes are saved to mods\\Rebalance\\dmfd_mod.ini.");
}

// A preset file sets the Classes and Witch values too; editing any of them makes it Custom,
// keeping everything else as it is.
static void LeaveFilePreset(Settings& s)
{
    if (!PresetIsFile(s.preset)) return;
    s.customSolo = s.solo;
    s.customCoop = s.coopHost;
    strcpy_s(s.preset, "Custom");
}

static void DrawBalanceTab()
{
    Settings s = SettingsGet();
    bool changed = false, commit = false;
    NetState net = NetGet();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("Preset");
    ImGui::SameLine();
    std::vector<std::string> names = PresetNames();
    static char refreshed[64];  // what the last Refresh found, shown beside the button
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);
    if (ImGui::BeginCombo("##preset", s.preset)) {
        for (size_t i = 0; i < names.size(); i++) {
            const char* name = names[i].c_str();
            bool cur = !_stricmp(s.preset, name);
            bool custom = i + 1 == names.size();
            std::string from;
            bool file = PresetIsFile(name, &from);
            // Separators between the built-in presets, the preset files and Custom.
            if (i == 4 || (custom && i > 4)) ImGui::Separator();
            if (ImGui::Selectable(name, cur) && !cur) {
                if (custom) {  // Custom starts from what's in effect now
                    s.customSolo = s.solo;
                    s.customCoop = s.coopHost;
                } else if (!file && PresetIsFile(s.preset)) {
                    // From a preset file to a built-in preset: the file's Classes and Witch values go too.
                    s.classes = ClassVanilla();
                    s.witch = WitchVanilla();
                }
                strcpy_s(s.preset, name);
                changed = commit = true;
            }
            if (cur) ImGui::SetItemDefaultFocus();
            if (file && ImGui::IsItemHovered())
                ImGui::SetTooltip("From %s.\nSets the Balance, Classes and Witch values.\n"
                                  "Changing any of them afterwards makes it Custom.", from.c_str());
            else if (custom && ImGui::IsItemHovered())
                ImGui::SetTooltip("Your own values, starting from the ones in use now.");
        }
        ImGui::EndCombo();
    }
    std::string curFrom;
    if (PresetIsFile(s.preset, &curFrom) && ImGui::IsItemHovered())
        ImGui::SetTooltip("From %s.", curFrom.c_str());
    ImGui::SameLine();
    if (ImGui::Button("Refresh")) {
        int n = SettingsRefreshPresets();
        sprintf_s(refreshed, n == 1 ? "1 preset file" : "%d preset files", n);
        s = SettingsGet();  // the list (and maybe the preset in use) may have changed
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Look for preset files again: mods\\Rebalance\\presets\\*.ini and\n"
                          "rebalance.ini in every switched-on mod. Also picks up edits to them.");
    ImGui::SameLine();
    if (ImGui::Button("Open folder")) {
        char dir[MAX_PATH];
        sprintf_s(dir, "%s\\presets", ModDir());
        CreateDirectoryA(dir, nullptr);  // (fine if it's there already)
        ShellExecuteA(nullptr, "open", dir, nullptr, nullptr, SW_SHOWNORMAL);
    }
    if (ImGui::IsItemHovered())
        ImGui::SetTooltip("Open mods\\Rebalance\\presets, where your own preset files go.\n"
                          "Press Refresh after adding or editing one.");
    if (*refreshed) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", refreshed);
    }
    ImGui::Spacing();

    if (ImGui::BeginTable("vals", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 1.0f);
        ImGui::TableSetupColumn("Solo", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Co-op", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableHeadersRow();
        for (int k = 0; k < K_COUNT; k++) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(LABELS[k]);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", TIPS[k]);
            for (int col = 0; col < 2; col++) {
                ImGui::TableNextColumn();
                bool coop = col == 1;
                if (coop && KIND_COMBAT[k] && net.synced && !net.hosting) {
                    ImGui::TextDisabled("host: x%.2f", net.host.m[k]);
                    if (ImGui::IsItemHovered()) ImGui::SetTooltip("In co-op, combat settings come from the host,\nso every player's game agrees.");
                    continue;
                }
                // Co-op combat sliders are your values as host; they apply only when
                // everyone in the room has the mod.
                float v = (coop ? s.coopHost : s.solo).m[k];
                ImGui::PushID(k * 2 + col);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::SliderFloat("##v", &v, RANGE[k][0], RANGE[k][1], "x%.2f")) {
                    if (_stricmp(s.preset, "Custom")) {  // editing a preset turns it into Custom
                        // (a preset file's Classes and Witch values stay, as Custom's)
                        s.customSolo = s.solo;
                        s.customCoop = s.coopHost;
                        strcpy_s(s.preset, "Custom");
                    }
                    (coop ? s.customCoop : s.customSolo).m[k] = v;
                    changed = true;
                }
                if (ImGui::IsItemDeactivatedAfterEdit()) commit = true;
                if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s\nCtrl+click to type a value.", TIPS[k]);
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    Status();
    if (changed || commit) SettingsSet(s, commit);
}

static void DrawClassesTab()
{
    Settings s = SettingsGet();
    bool changed = false, commit = false;
    NetState net = NetGet();
    bool hostRules = net.synced && !net.hosting;
    ImGui::TextDisabled("Multiplies each class's damage, on top of the Balance tab.");
    if (hostRules)
        ImGui::TextDisabled("Co-op uses the host's values (shown in brackets). Yours apply solo.");
    else
        ImGui::TextDisabled("Used solo, and for everyone in your room when you host.");
    ImGui::Spacing();
    if (ImGui::BeginTable("cls", 3, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        ImGui::TableSetupColumn("Damage dealt", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableSetupColumn("Damage taken", ImGuiTableColumnFlags_WidthStretch, 1.4f);
        ImGui::TableHeadersRow();
        for (int c = 0; c < CLS_COUNT; c++) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(CLASS_NAMES[c]);
            for (int col = 0; col < 2; col++) {
                ImGui::TableNextColumn();
                float& v = col ? s.classes.taken[c] : s.classes.dealt[c];
                float host = col ? net.hostClasses.taken[c] : net.hostClasses.dealt[c];
                char fmt[32];
                if (hostRules) sprintf_s(fmt, "x%%.2f  (x%.2f)", host);
                else strcpy_s(fmt, "x%.2f");
                ImGui::PushID(c * 2 + col);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::SliderFloat("##v", &v, col ? 0.0f : 0.25f, col ? 2.0f : 4.0f, fmt)) changed = true;
                if (ImGui::IsItemDeactivatedAfterEdit()) commit = true;
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip(col ? "Damage %s takes from enemies.\nCtrl+click to type a value."
                                          : "Damage %s's attacks and spells deal to enemies.\nCtrl+click to type a value.",
                                      CLASS_NAMES[c]);
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    ImGui::Spacing();
    ImGui::TextUnformatted("Damage dealt by type");
    ImGui::TextDisabled("On top of Damage dealt above.");
    if (ImGui::BeginTable("clstype", 1 + DT_COUNT, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        static const char* const TYPE_TIPS[DT_COUNT] = {
            "Physical damage: most weapon attacks.",
            "Magic damage: spells, and attacks with weapons that deal magical damage.",
            "Holy damage.",
        };
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        for (int t = 0; t < DT_COUNT; t++) ImGui::TableSetupColumn(DT_NAMES[t], ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableHeadersRow();
        for (int c = 0; c < CLS_COUNT; c++) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(CLASS_NAMES[c]);
            for (int t = 0; t < DT_COUNT; t++) {
                ImGui::TableNextColumn();
                float& v = s.classes.dealtType[t][c];
                char fmt[32];
                if (hostRules) sprintf_s(fmt, "x%%.2f  (x%.2f)", net.hostClasses.dealtType[t][c]);
                else strcpy_s(fmt, "x%.2f");
                ImGui::PushID(c * DT_COUNT + t);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::SliderFloat("##v", &v, 0.25f, 4.0f, fmt)) changed = true;
                if (ImGui::IsItemDeactivatedAfterEdit()) commit = true;
                if (ImGui::IsItemHovered())
                    ImGui::SetTooltip("%s\n%s in total: x%.2f (Damage dealt x%.2f, %s x%.2f).\nCtrl+click to type a value.",
                                      TYPE_TIPS[t], CLASS_NAMES[c], s.classes.dealt[c] * v, s.classes.dealt[c], DT_NAMES[t], v);
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    if (ImGui::Button("Reset all to x1.00")) {
        s.classes = ClassVanilla();
        changed = commit = true;
    }
    if (changed || commit) LeaveFilePreset(s);
    if (ImGui::Checkbox("Oracle and Bandit unlocked from the start", &s.unlockClasses)) changed = commit = true;
    if (changed || commit) SettingsSet(s, commit);
}

// A red-tinted button that asks before doing anything; true once the player confirms.
static bool ResetButton(const char* label, const char* question, float width = 0)
{
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.45f, 0.12f, 0.12f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.62f, 0.16f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.75f, 0.20f, 0.20f, 1.0f));
    if (ImGui::Button(label, ImVec2(width, 0))) ImGui::OpenPopup(label);
    ImGui::PopStyleColor(3);
    bool yes = false;
    ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (ImGui::BeginPopupModal(label, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        ImGui::TextUnformatted(question);
        ImGui::Spacing();
        if (ImGui::Button("Reset", ImVec2(120, 0))) { yes = true; ImGui::CloseCurrentPopup(); }
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(120, 0)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }
    return yes;
}

// Each spell's color, so switching between them is easy to see.
static const ImVec4 WS_COLORS[WS_COUNT] = {
    ImVec4(0.62f, 0.50f, 0.85f, 1.0f),  // Plain: violet
    ImVec4(0.90f, 0.32f, 0.20f, 1.0f),  // Fire: red
    ImVec4(0.40f, 0.75f, 0.95f, 1.0f),  // Ice: light blue
    ImVec4(0.95f, 0.85f, 0.25f, 1.0f),  // Thunder: yellow
    ImVec4(0.40f, 0.85f, 0.45f, 1.0f),  // Wind: green
    ImVec4(0.95f, 0.45f, 0.70f, 1.0f),  // Heal: pink
};
static ImVec4 Shade(ImVec4 c, float k, float a = 1.0f) { return ImVec4(c.x * k, c.y * k, c.z * k, a); }

// Witch: a multiplier per spell, shot type and level, and one for her familiar.
static void DrawWitchTab()
{
    static int spell = WS_THUNDER;
    Settings s = SettingsGet();
    bool changed = false, commit = false;
    NetState net = NetGet();
    bool hostRules = net.synced && !net.hosting;
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("Multiplies the Witch's spells, stacking with the values in the Classes tab. "
                        "Does not affect spells cast by the Oracle. %s",
                        hostRules ? "Co-op uses the host's values (shown in brackets). Yours apply solo."
                                  : "Applies to all players when you host a room.");
    ImGui::PopTextWrapPos();
    ImGui::Spacing();

    // Fixed widths so nothing moves when the spell or its "*" changes.
    float pad = ImGui::GetStyle().FramePadding.x * 2;
    float spellW = ImGui::CalcTextSize("Thunder*").x + pad + 16;
    for (int sp = 0; sp < WS_COUNT; sp++) {
        if (sp) ImGui::SameLine();
        bool cur = sp == spell;
        bool edited = false;
        for (auto& row : s.witch.f[sp]) for (float v : row) edited |= v != 1.0f;
        char label[32];
        sprintf_s(label, edited ? "%s*###sp%d" : "%s###sp%d", WS_NAMES[sp], sp);
        ImVec4 c = WS_COLORS[sp];
        ImGui::PushStyleColor(ImGuiCol_Button, cur ? Shade(c, 0.75f) : Shade(c, 0.30f));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, Shade(c, cur ? 0.85f : 0.50f));
        ImGui::PushStyleColor(ImGuiCol_ButtonActive, Shade(c, 0.95f));
        ImGui::PushStyleColor(ImGuiCol_Text, cur ? ImVec4(0.05f, 0.05f, 0.05f, 1.0f) : ImVec4(0.92f, 0.92f, 0.92f, 1.0f));
        if (ImGui::Button(label, ImVec2(spellW, 0))) spell = sp;
        ImGui::PopStyleColor(4);
        if (ImGui::IsItemHovered())
            ImGui::SetTooltip(sp == WS_PLAIN ? "Her bolts with no enchant."
                              : sp == WS_HEAL ? "How much her Heal spell heals."
                                              : "Her %s enchant spells.", WS_NAMES[sp]);
    }
    ImGui::Spacing();
    ImVec4 col = WS_COLORS[spell];
    ImGui::TextColored(col, spell == WS_PLAIN ? "Plain bolts" : "%s spells", WS_NAMES[spell]);

    ImGui::PushStyleColor(ImGuiCol_FrameBg, Shade(col, 0.22f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, Shade(col, 0.32f));
    ImGui::PushStyleColor(ImGuiCol_FrameBgActive, Shade(col, 0.40f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrab, Shade(col, 0.85f));
    ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, col);
    if (ImGui::BeginTable("witch", 1 + WL_COUNT, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_RowBg)) {
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        for (int l = 0; l < WL_COUNT; l++) ImGui::TableSetupColumn(WL_NAMES[l], ImGuiTableColumnFlags_WidthStretch, 1.2f);
        ImGui::TableHeadersRow();
        for (int m = 0; m < WM_COUNT; m++) {
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(WM_NAMES[m]);
            for (int l = 0; l < WL_COUNT; l++) {
                ImGui::TableNextColumn();
                float& v = s.witch.f[spell][m][l];
                char fmt[32];
                if (hostRules) sprintf_s(fmt, "x%%.2f  (x%.2f)", net.hostWitch.f[spell][m][l]);
                else strcpy_s(fmt, "x%.2f");
                ImGui::PushID(m * WL_COUNT + l);
                ImGui::SetNextItemWidth(-FLT_MIN);
                if (ImGui::SliderFloat("##v", &v, 0.0f, 4.0f, fmt)) changed = true;
                if (ImGui::IsItemDeactivatedAfterEdit()) commit = true;
                if (ImGui::IsItemHovered()) {
                    float game = WitchGameMul(spell, m, l);
                    if (game > 0 && spell == WS_HEAL)
                        ImGui::SetTooltip("Heal %s, %s.\nDefault heal power: %.2f (%.2f with this).\n"
                                          "It heals about this many times a base that grows with her level or stats."
                                          "\nCtrl+click to type a value.",
                                          WM_NAMES[m], WL_NAMES[l], game, game * v);
                    else if (game > 0)
                        ImGui::SetTooltip("%s %s, %s.\nDefault multiplier per hit: x%.2f (x%.2f with this).\n"
                                          "Ctrl+click to type a value.",
                                          WS_NAMES[spell], WM_NAMES[m], WL_NAMES[l], game, game * v);
                    else
                        ImGui::SetTooltip("%s %s, %s.\nCtrl+click to type a value.", WS_NAMES[spell], WM_NAMES[m], WL_NAMES[l]);
                }
                ImGui::PopID();
            }
        }
        ImGui::EndTable();
    }
    ImGui::PopStyleColor(5);

    char label[48], question[96];
    sprintf_s(label, "Reset %s###resetspell", spell == WS_PLAIN ? "plain bolts" : WS_NAMES[spell]);
    sprintf_s(question, "Set every %s multiplier back to x1.00?", spell == WS_PLAIN ? "plain bolt" : WS_NAMES[spell]);
    float resetW = ImGui::CalcTextSize("Reset plain bolts").x + pad + 16;
    if (ResetButton(label, question, resetW)) {
        for (auto& row : s.witch.f[spell]) for (float& v : row) v = 1.0f;
        changed = commit = true;
    }
    ImGui::SameLine();
    if (ResetButton("Reset all spells", "Set every Witch spell multiplier back to x1.00?")) {
        WitchBal w = WitchVanilla();
        memcpy(s.witch.f, w.f, sizeof w.f);
        changed = commit = true;
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    enum { R_PLAIN, R_REGEN, R_START, R_DRAIN, R_CAST };
    struct Row { const char* name; float* v; float host; ImVec4 color; int kind; const char* tip; };
    auto drawRows = [&](const char* id, const Row* rows, int n) {
        if (!ImGui::BeginTable(id, 2, ImGuiTableFlags_SizingStretchProp)) return;
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 0.8f);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthStretch, 3.6f);
        for (int i = 0; i < n; i++) {
            const Row& r = rows[i];
            bool dp = r.kind == R_START;  // an amount of DP, not a multiplier
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(r.name);
            ImGui::TableNextColumn();
            char fmt[32];
            if (hostRules) sprintf_s(fmt, dp ? "%%.1f DP  (%.1f DP)" : "x%%.2f  (x%.2f)", r.host);
            else strcpy_s(fmt, dp ? "%.1f DP" : "x%.2f");
            ImGui::PushStyleColor(ImGuiCol_FrameBg, Shade(r.color, 0.22f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgHovered, Shade(r.color, 0.32f));
            ImGui::PushStyleColor(ImGuiCol_FrameBgActive, Shade(r.color, 0.40f));
            ImGui::PushStyleColor(ImGuiCol_SliderGrab, Shade(r.color, 0.85f));
            ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, r.color);
            ImGui::PushID(i);
            ImGui::SetNextItemWidth(-FLT_MIN);
            if (ImGui::SliderFloat("##v", r.v, 0.0f, dp ? 5.0f : 4.0f, fmt)) changed = true;
            if (ImGui::IsItemDeactivatedAfterEdit()) commit = true;
            if (ImGui::IsItemHovered()) {
                char now[96] = "";
                if (*r.v == 1.0f) {
                    // the tip already gives the default
                } else if (r.kind == R_REGEN) {
                    // Same rounding and limits as the Regen hook: power 30 = 3%, capped at 21%.
                    int power = (int)lround(30.0 * *r.v);
                    power = power < 1 ? 1 : power > 210 ? 210 : power;
                    sprintf_s(now, "At x%.2f: %.1f%% of max HP every 2 seconds.\n", *r.v, power / 10.0);
                } else if (r.kind == R_DRAIN) {
                    sprintf_s(now, "At x%.2f: %.2f DP a second.\n", *r.v, 0.6 * *r.v);
                } else if (r.kind == R_CAST) {
                    sprintf_s(now, "At x%.2f: %.2f DP, less when the spell matches her contract.\n", *r.v, 2.0 * *r.v);
                }
                ImGui::SetTooltip("%s\n%sCtrl+click to type a value.", r.tip, now);
            }
            ImGui::PopID();
            ImGui::PopStyleColor(5);
        }
        ImGui::EndTable();
    };
    const ImVec4 surgeColor(0.30f, 0.80f, 0.75f, 1.0f);
    const Row more[] = {
        { "Familiar", &s.witch.owl, net.hostWitch.owl, ImVec4(0.75f, 0.75f, 0.75f, 1.0f), R_PLAIN,
          "Her familiar's attack (Holy damage)." },
        { "Regen", &s.witch.regen, net.hostWitch.regen, WS_COLORS[WS_HEAL], R_REGEN,
          "How much her Regen heals per tick. The default amount is 3% of max HP every 2 seconds." },
    };
    drawRows("witchmore", more, 2);

    ImGui::Spacing();
    ImGui::TextColored(surgeColor, "Dragon Surge and DP");
    const Row surge[] = {
        { "Start", &s.witch.surgeStart, net.hostWitch.surgeStart, surgeColor, R_START,
          "DP taken when she starts Dragon Surge. The default amount is 0 DP.\n"
          "She needs 1 DP more than this to start." },
        { "Drain", &s.witch.surgeDrain, net.hostWitch.surgeDrain, surgeColor, R_DRAIN,
          "How fast Dragon Surge drains her DP. The default amount is 0.6 DP a second." },
        { "Cast", &s.witch.surgeCast, net.hostWitch.surgeCast, surgeColor, R_CAST,
          "How much DP each spell costs during Dragon Surge. The default amount is 2 DP,\n"
          "or 1.4 DP for most spells that match her contract." },
        { "DP gain", &s.witch.dpGain, net.hostWitch.dpGain, surgeColor, R_PLAIN,
          "How much DP she gains, from fighting and over time." },
    };
    drawRows("witchsurge", surge, 4);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    if (ResetButton("Reset all Witch values",
                    "Set every Witch spell, her familiar, Regen, Dragon Surge and DP gain back to the default values?")) {
        s.witch = WitchVanilla();
        changed = commit = true;
    }
    if (changed || commit) {
        LeaveFilePreset(s);
        SettingsSet(s, commit);
    }
}

void TabsInit()
{
    AddMenuTab("Balance", DrawBalanceTab);
    AddMenuTab("Classes", DrawClassesTab);
    AddMenuTab("Witch", DrawWitchTab);
}
