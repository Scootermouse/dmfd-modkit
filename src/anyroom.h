// Which data mods work in any online room: those whose package (data\package.json) holds nothing
// but content that only touches the player's own game. Everything else has to match, and so does
// anything this list doesn't know, so new kinds of content start out strict.
//   recipes, item_exchange: shop recipes. The game reads them when a shop opens and only changes
//   the player's own bag; the others only see the items (which come from the game or from another
//   mod, which then has to match itself).
//   drops: chest contents. The PC that opens a chest only tells the others whether it's rare; what
//   a player gets is rolled on their own PC (0xBD6660) and goes into their own bag.
//   text, icons: only shown. (Players with different languages share rooms in the unmodded game.)
//   assets that are all listed in palettes: recolors. Any other art or stage file has to match.
// Add a kind only after a two-player test with one side lacking the mod.
// The Mod Manager has the same rule (RoomCheck.AnyRoomPackage in manager/src/Core.cs). Both are
// checked against tools/anyroom_cases.txt at build time, so keep the two in step.
#pragma once
#include <cctype>
#include <set>
#include <string>

namespace anyroom {

struct Scan {
    const std::string& s;
    size_t i = 0;
    char Peek()
    {
        while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r' || s[i] == '\n')) i++;
        return i < s.size() ? s[i] : 0;
    }
    bool Eat(char c) { return Peek() == c ? (i++, true) : false; }
    bool String(std::string* out)
    {
        if (!Eat('"')) return false;
        for (; i < s.size(); i++) {
            if (s[i] == '"') { i++; return true; }
            if (s[i] == '\\' && ++i >= s.size()) return false;
            if (out) *out += s[i];
        }
        return false;
    }
    bool Strings(std::set<std::string>* out)  // a list of nothing but strings
    {
        if (!Eat('[')) return false;
        if (Eat(']')) return true;
        do {
            std::string v;
            if (!String(&v)) return false;
            out->insert(v);
        } while (Eat(','));
        return Eat(']');
    }
    // Skips one value. empty = [] or {}; text = a number or word as written.
    bool Value(bool* empty, std::string* text)
    {
        *empty = false;
        char c = Peek();
        if (c == '"') return String(nullptr);
        if (c == '[' || c == '{') {
            i++;
            char next = Peek();
            *empty = next == ']' || next == '}';
            for (int depth = 1; i < s.size();) {
                if (s[i] == '"') { if (!String(nullptr)) return false; continue; }
                char d = s[i++];
                if (d == '[' || d == '{') depth++;
                else if ((d == ']' || d == '}') && --depth == 0) return true;
            }
            return false;
        }
        while (i < s.size() && (isalnum((unsigned char)s[i]) || s[i] == '-' || s[i] == '+' || s[i] == '.')) *text += s[i++];
        return !text->empty();
    }
};

inline bool OnlyOwnGame(const std::string& package)
{
    Scan p{package};
    if (package.compare(0, 3, "\xEF\xBB\xBF") == 0) p.i = 3;
    if (!p.Eat('{')) return false;
    if (p.Eat('}')) return p.Peek() == 0;
    std::set<std::string> assets, palettes;
    do {
        std::string key, text;
        bool empty;
        if (!p.String(&key) || !p.Eat(':')) return false;
        if (key == "assets" || key == "palettes") {
            if (!p.Strings(key == "assets" ? &assets : &palettes)) return false;
            continue;
        }
        if (!p.Value(&empty, &text)) return false;
        if (key == "format") {
            if (text != "1") return false;  // made for a newer kit: we don't know what's in it
        } else if (key != "recipes" && key != "item_exchange" && key != "drops" && key != "text" && key != "icons" &&
                   key != "new_assets" && !empty) {  // new_assets repeats names from assets
            return false;
        }
    } while (p.Eat(','));
    for (auto& a : assets)
        if (!palettes.count(a)) return false;
    return p.Eat('}') && p.Peek() == 0;
}

}  // namespace anyroom
