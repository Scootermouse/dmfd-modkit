// Black market exchanges and the workshop's special upgrades, from
// <game>\DataMod\recipes.txt.
//
// Both menus read one table (cExchangeDB, 465 records of 0x4C bytes). A record:
//   +0x00 label, EXCHANGE_00 ...            (string-pool offset; the game never reads it)
//   +0x04 result item label                 (string-pool offset; one exchange gives 1)
//   +0x08 which window to use, 0 = by the result's category (always 0)
//   +0x09 menu: 0 black market, 1 special upgrades
//   +0x0A 8 x u16 how many of each ingredient (0 = slot not used, its label is ignored)
//   +0x1C 8 x u32 ingredient item labels    (string-pool offsets)
//   +0x3C 8 x u16 "show" counts, special upgrades only: the recipe is listed when the
//         character can equip the result, or owns at least this many of every ingredient
// The menus (0xdcb320) walk all records in order (count from the header), keep at most 1024
// for a menu, and remember records by position only while the menu is open. Nothing searches
// the table's hash tree. So recipes can be changed, added (at the end) and removed by giving
// the game a new header and record list through its globals; the string pool stays where it
// is, and our labels use offsets that wrap around, as in items.cpp.
//
// recipes.txt, one recipe per line, '#' starts a comment:
//   EXCHANGE_168 result=SWORD0001_ need=EMMAT0047_:2,SWORD0000_:1 show=1,0
//   new MOD_TRADE_1 menu=market result=USE0040_ need=USE0000_:3
//   remove EXCHANGE_5
// On a changed recipe, what isn't given stays (need= replaces the whole ingredient list).
//
// The black market's "Item exchange" is another table (cExchangeBundleDB, 52 records of 0x10
// bytes): for one of an item the player gets a number of another.
//   +0x00 label, BUNDLE_00 ...    (the game never reads it)
//   +0x04 item the player gets, +0x08 item the player gives   (string-pool offsets)
//   +0x0C u16 always 1            (never read; the game's code puts in 1 itself)
//   +0x0E u16 how many the player gets for one; the game divides by it, so never 0
// The game reads the records again (0x9D9050) each time the menu opens and groups them by the
// item the player gets; a list holds at most 1024 of those. DataMod\itemexchange.txt has one
// "<gets> <gives> <number>" per line; 0 takes the game's record out.
#include "content.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

static const uint32_t G_HEADER = 0x140A284, G_RECORDS = 0x140A28C, G_STRINGS = 0x140A290;
static const uint32_t RECIPE_DB = 0x129A5F0;
static const uint32_t RECIPE_COUNT = 465, RECIPE_RECSIZE = 0x4C, SLOTS = 8;
static const uint32_t MENU_MAX = 1024;  // the menus' own list size

#pragma pack(push, 1)
struct Recipe {
    uint32_t label, result;
    uint8_t window, upgrade;
    uint16_t count[SLOTS];
    uint16_t pad;
    uint32_t item[SLOTS];
    uint16_t show[SLOTS];
};
#pragma pack(pop)
static_assert(sizeof(Recipe) == RECIPE_RECSIZE, "recipe record size");

static const uint32_t G_BUNDLE_HEADER = 0x140A294, G_BUNDLE_RECORDS = 0x140A29C, G_BUNDLE_STRINGS = 0x140A2A0;
static const uint32_t BUNDLE_DB = 0x1299AF0, BUNDLE_COUNT = 52;
struct Bundle {
    uint32_t label, gets, gives;
    uint16_t one, amount;
};
static_assert(sizeof(Bundle) == 0x10, "item exchange record size");

static uint8_t* Game(uint32_t va) { return (uint8_t*)GetModuleHandleA(nullptr) + va - 0x400000; }
template <class T> static T& Global(uint32_t va) { return *(T*)Game(va); }

// A string kept for the life of the game, as an offset from the game's string pool.
static uint32_t Keep(const std::string& s, const char* pool)
{
    char* p = (char*)HeapAlloc(GetProcessHeap(), 0, s.size() + 1);
    if (!p) return 0;
    memcpy(p, s.c_str(), s.size() + 1);
    return (uint32_t)((uintptr_t)p - (uintptr_t)pool);
}

static std::vector<std::string> Split(const std::string& s, char sep)
{
    std::vector<std::string> out;
    for (size_t at = 0;;) {
        size_t e = s.find(sep, at);
        out.push_back(s.substr(at, e == std::string::npos ? e : e - at));
        if (e == std::string::npos) return out;
        at = e + 1;
    }
}

static bool Number(const std::string& s, long lo, long hi, long* v)
{
    char* end = nullptr;
    *v = strtol(s.c_str(), &end, 10);
    return !s.empty() && !*end && *v >= lo && *v <= hi;
}

// Apply one line's name=value parts to r; false (and r must not be used) if something is wrong.
static bool Edit(Recipe& r, const std::vector<std::string>& tok, size_t first, int no, const char* pool, uint32_t empty)
{
    for (size_t t = first; t < tok.size(); t++) {
        size_t eq = tok[t].find('=');
        std::string name = tok[t].substr(0, eq), val = eq == std::string::npos ? "" : tok[t].substr(eq + 1);
        if (name == "menu" && (val == "market" || val == "upgrade")) {
            r.upgrade = val == "upgrade";
        } else if (name == "result") {
            if (!ItemExists(val.c_str())) {
                Log("recipes.txt line %d: no item %s", no, val.c_str());
                return false;
            }
            r.result = Keep(val, pool);
        } else if (name == "need") {
            std::vector<std::string> parts = Split(val, ',');
            if (parts.size() > SLOTS) {
                Log("recipes.txt line %d: more than %u ingredients", no, SLOTS);
                return false;
            }
            for (uint32_t i = 0; i < SLOTS; i++) r.item[i] = empty, r.count[i] = 0, r.show[i] = 0;
            for (size_t i = 0; i < parts.size(); i++) {
                size_t c = parts[i].find(':');
                std::string item = parts[i].substr(0, c);
                long n = 1;
                if (!ItemExists(item.c_str()) || (c != std::string::npos && !Number(parts[i].substr(c + 1), 1, 999, &n))) {
                    Log("recipes.txt line %d: bad ingredient %s", no, parts[i].c_str());
                    return false;
                }
                // The menu checks each slot on its own, so an item listed twice could be
                // traded with too few of it.
                for (size_t k = 0; k < i; k++)
                    if (item == pool + r.item[k]) {
                        Log("recipes.txt line %d: %s is listed twice", no, item.c_str());
                        return false;
                    }
                r.item[i] = Keep(item, pool);
                r.count[i] = (uint16_t)n;
            }
        } else if (name == "show") {
            std::vector<std::string> parts = Split(val, ',');
            for (uint32_t i = 0; i < SLOTS; i++) r.show[i] = 0;
            for (size_t i = 0; i < parts.size(); i++) {
                long n = 0;
                if (i >= SLOTS || !Number(parts[i], 0, 999, &n)) {
                    Log("recipes.txt line %d: bad show=%s", no, val.c_str());
                    return false;
                }
                // a count on an empty slot could never be met, and would hide the recipe
                if (r.count[i]) r.show[i] = (uint16_t)n;
            }
        } else {
            Log("recipes.txt line %d: unknown field %s", no, tok[t].c_str());
            return false;
        }
    }
    return true;
}

// Give the game a new header and record list; the string pool (and the unused tree) stay.
static bool Install(uint32_t gHeader, uint32_t gRecords, const void* recs, size_t count, size_t size)
{
    uint32_t* hdr = Global<uint32_t*>(gHeader);
    const size_t HDR = 0x14;
    uint8_t* blob = (uint8_t*)VirtualAlloc(nullptr, HDR + (count + 1) * size, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!blob) {
        Log("recipes: out of memory; edits skipped");
        return false;
    }
    if (count) memcpy(blob + HDR, recs, count * size);
    uint32_t* h = (uint32_t*)blob;
    h[0] = (uint32_t)count;
    h[1] = (uint32_t)size;
    h[2] = (uint32_t)((uintptr_t)hdr + hdr[2] - (uintptr_t)blob);  // the old tree; nothing reads it
    h[3] = (uint32_t)HDR;
    h[4] = (uint32_t)((uintptr_t)hdr + hdr[4] - (uintptr_t)blob);
    Global<uint8_t*>(gRecords) = blob + HDR;  // records first: never a count larger than its list
    Global<uint32_t*>(gHeader) = h;
    return true;
}

void ItemExchangeApply()
{
    FILE* f = nullptr;
    if (fopen_s(&f, (GameFolder() + "\\DataMod\\itemexchange.txt").c_str(), "r") || !f) return;

    uint32_t* hdr = Global<uint32_t*>(G_BUNDLE_HEADER);
    if (hdr != (uint32_t*)Game(BUNDLE_DB) || hdr[0] != BUNDLE_COUNT || hdr[1] != sizeof(Bundle) ||
        Global<uint8_t*>(G_BUNDLE_RECORDS) != Game(BUNDLE_DB) + hdr[3] ||
        Global<char*>(G_BUNDLE_STRINGS) != (char*)Game(BUNDLE_DB) + hdr[4]) {
        Log("item exchange: table not as expected; edits skipped");
        fclose(f);
        return;
    }
    const char* pool = Global<const char*>(G_BUNDLE_STRINGS);
    const Bundle* old = Global<const Bundle*>(G_BUNDLE_RECORDS);
    std::vector<Bundle> recs(old, old + BUNDLE_COUNT);

    char line[512];
    int no = 0, changed = 0, added = 0, removed = 0;
    while (fgets(line, sizeof line, f)) {
        no++;
        if (char* c = strchr(line, '#')) *c = 0;
        std::vector<std::string> tok;
        char* ctx = nullptr;
        for (char* t = strtok_s(line, " \t\r\n", &ctx); t; t = strtok_s(nullptr, " \t\r\n", &ctx)) tok.push_back(t);
        if (tok.empty()) continue;
        long n = 0;
        if (tok.size() != 3 || !Number(tok[2], 0, 999, &n) || tok[0] == tok[1]) {
            Log("itemexchange.txt line %d: should be two different items and a number, 0 to 999", no);
            continue;
        }
        if (!ItemExists(tok[0].c_str()) || !ItemExists(tok[1].c_str())) {
            Log("itemexchange.txt line %d: no item %s", no, tok[ItemExists(tok[0].c_str()) ? 1 : 0].c_str());
            continue;
        }
        size_t i = 0;
        while (i < recs.size() && (tok[0] != pool + recs[i].gets || tok[1] != pool + recs[i].gives)) i++;
        if (i < recs.size()) {
            if (n) recs[i].amount = (uint16_t)n, changed++;
            else recs.erase(recs.begin() + i), removed++;
        } else if (n) {
            uint32_t targets = 0;  // lists of what the player can get
            bool known = false;
            for (size_t a = 0; a < recs.size(); a++) {
                bool first = true;
                for (size_t b = 0; b < a && first; b++) first = strcmp(pool + recs[a].gets, pool + recs[b].gets) != 0;
                targets += first;
                known |= tok[0] == pool + recs[a].gets;
            }
            if (!known && targets >= MENU_MAX) {
                Log("itemexchange.txt line %d: the menu is full (%u items)", no, MENU_MAX);
                continue;
            }
            Bundle b = { Keep("MOD_BUNDLE", pool), Keep(tok[0], pool), Keep(tok[1], pool), 1, (uint16_t)n };
            recs.push_back(b);
            added++;
        }
    }
    fclose(f);
    if (changed + added + removed && Install(G_BUNDLE_HEADER, G_BUNDLE_RECORDS, recs.data(), recs.size(), sizeof(Bundle)))
        Log("item exchange: %d changed, %d added, %d removed", changed, added, removed);
}

void RecipesApply()
{
    FILE* f = nullptr;
    if (fopen_s(&f, (GameFolder() + "\\DataMod\\recipes.txt").c_str(), "r") || !f) return;

    uint32_t* hdr = Global<uint32_t*>(G_HEADER);
    if (hdr != (uint32_t*)Game(RECIPE_DB) || hdr[0] != RECIPE_COUNT || hdr[1] != RECIPE_RECSIZE ||
        Global<uint8_t*>(G_RECORDS) != Game(RECIPE_DB) + hdr[3] ||
        Global<char*>(G_STRINGS) != (char*)Game(RECIPE_DB) + hdr[4]) {
        Log("recipes: exchange table not as expected; edits skipped");
        fclose(f);
        return;
    }
    const char* pool = Global<const char*>(G_STRINGS);
    const Recipe* old = Global<const Recipe*>(G_RECORDS);
    std::vector<Recipe> recs(old, old + RECIPE_COUNT);
    const uint32_t empty = Keep("", pool);

    char line[2048];
    int no = 0, changed = 0, added = 0, removed = 0;
    while (fgets(line, sizeof line, f)) {
        no++;
        if (char* c = strchr(line, '#')) *c = 0;
        std::vector<std::string> tok;
        char* ctx = nullptr;
        for (char* t = strtok_s(line, " \t\r\n", &ctx); t; t = strtok_s(nullptr, " \t\r\n", &ctx)) tok.push_back(t);
        if (tok.empty()) continue;
        bool isNew = tok[0] == "new", isRemove = tok[0] == "remove";
        size_t at = isNew || isRemove ? 1 : 0;
        if (at >= tok.size()) {
            Log("recipes.txt line %d: no recipe name", no);
            continue;
        }
        size_t i = 0;
        while (i < recs.size() && tok[at] != pool + recs[i].label) i++;
        if (isNew ? i < recs.size() : i == recs.size()) {
            Log("recipes.txt line %d: %s %s", no, isNew ? "there is already a recipe" : "no recipe", tok[at].c_str());
        } else if (isRemove) {
            recs.erase(recs.begin() + i);
            removed++;
        } else if (isNew) {
            Recipe r = {};
            r.label = Keep(tok[at], pool);
            r.result = empty;
            for (uint32_t s = 0; s < SLOTS; s++) r.item[s] = empty;
            if (!Edit(r, tok, at + 1, no, pool, empty)) continue;
            if (r.result == empty || !r.count[0]) {
                Log("recipes.txt line %d: a new recipe needs result= and need=", no);
                continue;
            }
            uint32_t inMenu = 0;
            for (const Recipe& x : recs) inMenu += (x.upgrade != 0) == (r.upgrade != 0);
            if (inMenu >= MENU_MAX) {
                Log("recipes.txt line %d: the menu is full (%u recipes)", no, MENU_MAX);
                continue;
            }
            recs.push_back(r);
            added++;
        } else {
            Recipe r = recs[i];
            if (!Edit(r, tok, at + 1, no, pool, empty)) continue;
            recs[i] = r;
            changed++;
        }
    }
    fclose(f);
    if (!(changed + added + removed)) return;

    if (Install(G_HEADER, G_RECORDS, recs.data(), recs.size(), sizeof(Recipe)))
        Log("recipes: %d changed, %d added, %d removed", changed, added, removed);
}
