r"""Build the content mod's DataMod folder from the spreadsheets in mod/.

    mod/items.csv   item changes and new items (one row per item)
    mod/text.csv    any other game text (optional)
    mod/recipes.csv black market exchanges and special upgrades (optional)
    mod/item_exchange.csv the black market's Item exchange (optional)
    mod/stages/<stage>_<layer>.csv   a map layer's spawns (optional; "Export stages.bat"
                    writes every layer to mod/stages_original, see tools/stages.py)

Double-click "Build mod.bat" to run it; "List all items.bat" writes
mod/all_items.csv, a read-only reference of every item in the game.

Output goes to the game's DataMod folder and to build/DataMod (a copy to share).
Another mod's sheets: tools\py.bat tools\build_mod.py --mod <folder> (a folder laid out like mod/).
The game's own DataHash files are only read, never changed.
"""
import csv
import fnmatch
import io
import os
import re
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import dmfd_data  # noqa: E402
import drops  # noqa: E402
import icons  # noqa: E402
import layout  # noqa: E402
import osb  # noqa: E402
import palettes  # noqa: E402
import recipes  # noqa: E402
import selectart  # noqa: E402
import sprites  # noqa: E402
import stages  # noqa: E402
import items as itemdb  # noqa: E402
import tb2  # noqa: E402

MOD = os.path.join(ROOT, "mod")
GAME = os.path.dirname(dmfd_data.DEFAULT_DH)
OUTS = [os.path.join(GAME, "DataMod"), os.path.join(ROOT, "build", "DataMod")]
MANIFEST = "_built_by_build_mod.txt"  # lists the files this script owns in DataMod

STAT_FIELDS = [name for name, _ in itemdb.STATS]  # str agi int vit luc pie atk matk def mdef acc macc crt
NUMBER_FIELDS = ["price", "stars", "power", "icon", "order", "unlock", "color"] + STAT_FIELDS
TEXT_FIELDS = ["sprite", "sprite_palette"]  # weapons: sprite file and palette file names
# Effect columns -> raw record fields. effectN = kind (name), the rest are 16-bit parts.
EFFECT_COLUMNS = {}
for _n, _o in itemdb.EFFECT_SLOT.items():
    EFFECT_COLUMNS["effect%d" % _n] = (_o, 4)
    EFFECT_COLUMNS["effect%d_value" % _n] = (_o + 4, 2)
    EFFECT_COLUMNS["effect%d_value2" % _n] = (_o + 6, 2)
    EFFECT_COLUMNS["effect%d_extra" % _n] = (_o + 8, 2)
    EFFECT_COLUMNS["effect%d_time" % _n] = (_o + 10, 2)
SHOP_WORDS = {"none": 0x00, "no": 0x00, "tool": 0x13, "tools": 0x13, "tool-late": 0x11,
              "weapon": 0x23, "weapons": 0x23, "weapon-late": 0x21}
LANGS = ["zh-cn", "zh-tw", "de", "en", "es", "fr", "it", "ja", "ko"]

problems = []
PACKAGE_ONLY = False  # --package-only: make build/package/<folder> only (no install, no combine)


def problem(where, msg):
    problems.append("%s: %s" % (where, msg))


def read_csv(path):
    """Rows as dicts with lower-case keys. Copes with Excel's encodings and ; separators."""
    raw = open(path, "rb").read()
    for enc in ("utf-8-sig", "cp1252"):
        try:
            text = raw.decode(enc)
            break
        except UnicodeDecodeError:
            continue
    sample = text[:4096]
    delim = ";" if sample.count(";") > sample.count(",") else ","
    rows = []
    for i, row in enumerate(csv.DictReader(io.StringIO(text), delimiter=delim), start=2):
        row = {(k or "").strip().lower(): (v or "").strip() for k, v in row.items()}
        if "colour" in row and not row.get("color"):  # spelling used before 0.11
            row["color"] = row.pop("colour")
        if any(row.values()):
            row["_line"] = i
            rows.append(row)
    return rows


def write_csv(path, header, rows):
    with open(path, "w", encoding="utf-8-sig", newline="") as f:
        w = csv.writer(f)
        w.writerow(header)
        w.writerows(rows)


def vanilla_table(name):
    raw = open(os.path.join(dmfd_data.DEFAULT_DH, dmfd_data.file_name(name)), "rb").read()
    return tb2.parse(dmfd_data.decode(raw)[0])


def parse_equip(where, value):
    """'all', a number, or class names like 'empress+bandit'."""
    v = value.lower().strip()
    if v == "all":
        return 63
    if v in ("none", "nobody"):
        return 0
    try:
        return int(v, 0)
    except ValueError:
        pass
    mask = 0
    for word in re.split(r"[\s+/&|;]+", v):
        if not word:
            continue
        if word not in itemdb.CLASSES:
            problem(where, "equip: %r is not a class (use %s, all, or a number)"
                    % (word, ", ".join(itemdb.CLASSES)))
            return None
        mask |= 1 << itemdb.CLASSES.index(word)
    return mask


def equip_names(mask):
    if mask & 63 == 63:
        return "all"
    return "+".join(c for i, c in enumerate(itemdb.CLASSES) if mask >> i & 1) or "none"


def parse_effect(where, field, value, use=False):
    """Effect name (LEVEL_DAMAGE_UP, EFF_E_LEVEL_DAMAGE_UP, none) or a hash number.
    A few names exist twice in the game, as an equipment effect (EFF_E_) and as a consumable
    one (EFF_U_) with different values: RESIST_BAD_STATUS is resist % + status on an accessory
    but status + seconds on a consumable. A plain name picks by the item (use=True for a
    consumable); EFF_E_/EFF_U_ in front picks one. The wrong one can crash the game when its
    description is shown."""
    v = value.strip().upper()
    if v.startswith(("EFF_E_", "EFF_U_")) and tb2.ice_hash(v) in itemdb.effect_names():
        return tb2.ice_hash(v)
    by_name = {}
    for h, name in itemdb.effect_names().items():
        by_name.setdefault(name, []).append(h)
    for prefix in ("EFF_E_", "EFF_U_", "EFF_"):
        if v.startswith(prefix) and v[len(prefix):] in by_name:
            v = v[len(prefix):]
    if v in by_name:
        hs = by_name[v]
        if len(hs) > 1:
            want = tb2.ice_hash(("EFF_U_" if use else "EFF_E_") + v)
            if want in hs:
                return want
        return hs[0]
    try:
        return int(value, 0) & 0xFFFFFFFF
    except ValueError:
        problem(where, "%s: no effect called %r (see all_effects.csv)" % (field, value))
        return None


def parse_number(where, field, value, use=False):
    if field in EFFECT_COLUMNS and EFFECT_COLUMNS[field][1] == 4:
        return parse_effect(where, field, value, use)
    if field == "equip":
        return parse_equip(where, value)
    if field == "element":
        v = value.strip().lower()
        if v in itemdb.ELEMENTS:
            return itemdb.ELEMENTS.index(v)
        if v.isdigit() and int(v) < len(itemdb.ELEMENTS):
            return int(v)
        problem(where, "element should be %s, not %r" % (", ".join(itemdb.ELEMENTS), value))
        return None
    if field == "level":
        try:
            v = int(float(value))
        except ValueError:
            v = -1
        if 0 <= v <= 255:
            return v
        problem(where, "level should be a number from 0 to 255, not %r" % value)
        return None
    if field == "shop" and value.lower() in SHOP_WORDS:
        return SHOP_WORDS[value.lower()]
    try:
        v = int(value, 0)
    except ValueError:
        try:
            v = int(float(value))  # Excel sometimes writes 150.0
        except ValueError:
            if field == "shop":
                problem(where, "shop should be none, tool, tool-late, weapon, weapon-late or a number, not %r" % value)
            else:
                problem(where, "%s should be a number, not %r" % (field, value))
            return None
    if field in STAT_FIELDS and not -32768 <= v <= 32767:
        problem(where, "%s must be between -32768 and 32767, not %d" % (field, v))
        return None
    if field in EFFECT_COLUMNS and not 0 <= v <= 65535:
        problem(where, "%s must be between 0 and 65535, not %d" % (field, v))
        return None
    return v


def build_items(tables, known):
    """items.csv -> items.txt lines, plus item names into sys_item.tb2."""
    path = os.path.join(MOD, "items.csv")
    if not os.path.exists(path):
        return []
    lines = ["# Generated by Build mod from mod/items.csv. Edit that file, not this one."]
    item_text = tables.setdefault("sys_item.tb2", vanilla_table("sys_item.tb2"))
    by_label = {}
    for r in item_text["rows"]:
        by_label.setdefault(r["label"], r)
    # Pass 1: check each row and read its numbers.
    rows = {}  # label -> (row, {field: value})
    sheet = read_csv(path)
    game_cat = {it["label"]: it["category"] for it in itemdb.load_items() if it["label"]}
    copy_of = {r.get("label", ""): r.get("copy_from", "") for r in sheet}

    def is_consumable(label):  # follows copy_from to the game item it starts from
        seen = set()
        while label not in game_cat and label in copy_of and label not in seen:
            seen.add(label)
            label = copy_of[label]
        return game_cat.get(label) == "consumable/material"

    for row in sheet:
        where = "items.csv line %d" % row["_line"]
        label = row.get("label", "")
        copy = row.get("copy_from", "")
        if not label:
            problem(where, "no label")
            continue
        if label in rows:
            problem(where, "%s is listed twice" % label)
            continue
        if copy:
            if label in known:
                problem(where, "%s already exists in the game; leave copy_from empty to change it" % label)
                continue
            if not (row.get("name") or row.get("name_en")):
                problem(where, "new item %s needs a name" % label)
        elif label not in known:
            problem(where, "%s is not an item in the game (to add it, fill in copy_from)" % label)
            continue
        values = {}
        for f in NUMBER_FIELDS + ["shop", "equip", "element", "level"] + list(EFFECT_COLUMNS):
            if row.get(f):
                v = parse_number(where, f, row[f], is_consumable(label))
                if v is not None:
                    values[f] = v
        for f in TEXT_FIELDS:
            v = row.get(f, "")
            if not v:
                continue
            if re.search(r"[\s#]", v):
                problem(where, "%s can't contain spaces or #: %r" % (f, v))
                continue
            values[f] = v if v.lower().endswith(".osb") else v + ".osb"
        rows[label] = (row, values)

    # Pass 2: a copy starts from its source as this sheet leaves it. The
    # source can be a game item or another new item in the sheet; either way
    # the game copies the original game item, and we hand on the sheet's
    # changes along the way.
    def resolve(label, chain):
        row, values = rows[label]
        copy = row.get("copy_from", "")
        if not copy:
            return label, dict(values)  # a game item
        if copy in chain:
            problem("items.csv line %d" % row["_line"], "copy_from goes round in a circle: %s"
                    % " -> ".join(chain + [copy]))
            return None
        if copy in rows:
            base = resolve(copy, chain + [copy])
            if base is None:
                return None
            game_item, inherited = base
        elif copy in known:
            game_item, inherited = copy, {}
        else:
            problem("items.csv line %d" % row["_line"],
                    "copy_from %s is not an item in the game or in this sheet" % copy)
            return None
        inherited.update(values)
        return game_item, inherited

    for label, (row, values) in rows.items():
        copy = row.get("copy_from", "")
        if copy:
            base = resolve(label, [label])
            if base is None:
                continue
            game_item, values = base
            head = "new %s copy=%s" % (label, game_item)
        else:
            head = label
        fields = []
        for f, v in values.items():
            if f in EFFECT_COLUMNS:
                ofs, size = EFFECT_COLUMNS[f]
                fields.append("@%#x%s=%s" % (ofs, "" if size == 4 else ":2", hex(v) if size == 4 else v))
            elif f == "element":  # a raw byte: every loader version can write it
                fields.append("@%#x:1=%d" % (itemdb.ELEMENT_OFS, v))
            elif f == "level":
                fields.append("@%#x:1=%d" % (itemdb.LEVEL_OFS, v))
            else:
                fields.append("%s=%s" % (f, hex(v) if f == "shop" else v))
        if copy or fields:
            lines.append(" ".join([head] + fields))
        # names: "name" fills every language; name_xx overrides one
        names = {}
        if row.get("name"):
            names = {lang: row["name"] for lang in item_text["langs"]}
        for lang in item_text["langs"]:
            if row.get("name_" + lang):
                names[lang] = row["name_" + lang]
        if not names:
            continue
        if copy:
            src = by_label.get(game_item)
            text = {lang: names.get(lang, names.get("en", next(iter(names.values()))))
                    for lang in item_text["langs"]}
            item_text["rows"].append({"label": label, "variant": 0,
                                      "aux": src["aux"] if src else "", "text": text})
        else:
            for r in item_text["rows"]:
                if r["label"] == label:
                    r["text"].update(names)
    return lines


def build_text(tables):
    """text.csv: file, label, variant, lang, text. lang empty or * = every language."""
    path = os.path.join(MOD, "text.csv")
    if not os.path.exists(path):
        return
    for row in read_csv(path):
        where = "text.csv line %d" % row["_line"]
        fname, label = row.get("file", ""), row.get("label", "")
        if not fname or not label:
            continue
        if not fname.endswith(".tb2"):
            fname += ".tb2"
        try:
            t = tables.setdefault(fname, vanilla_table(fname))
        except FileNotFoundError:
            problem(where, "no text file %s in the game" % fname)
            continue
        variant = int(row.get("variant") or 0)
        lang = row.get("lang", "")
        langs = t["langs"] if lang in ("", "*") else [lang]
        if any(lg not in t["langs"] for lg in langs):
            problem(where, "language %s not in %s (it has %s)" % (lang, fname, ", ".join(t["langs"])))
            continue
        text = row.get("text", "").replace("\\n", "\n")
        hit = [r for r in t["rows"] if r["label"] == label and r["variant"] == variant]
        if hit:
            for lg in langs:
                hit[0]["text"][lg] = text
        else:
            t["rows"].append({"label": label, "variant": variant, "aux": "",
                              "text": {lg: (text if lg in langs else "") for lg in t["langs"]}})


def write_outputs(files):
    for out in OUTS:
        os.makedirs(out, exist_ok=True)
        man = os.path.join(out, MANIFEST)
        old = set()
        if os.path.exists(man):
            old = {l.strip() for l in open(man, encoding="utf-8") if l.strip() and not l.startswith("#")}
        for name, data in files.items():
            with open(os.path.join(out, name), "wb") as f:
                f.write(data)
        for name in old - set(files):  # files we made last time but not now
            p = os.path.join(out, name)
            if os.path.exists(p):
                os.remove(p)
        with open(man, "w", encoding="utf-8") as f:
            f.write("# Files written by Build mod. Others in this folder are left alone.\n")
            f.write("\n".join(sorted(files)) + "\n")


WEAPON_CATEGORIES = ("dagger", "sword", "axe", "greatsword", "kunai", "shuriken", "book", "crystal")


def list_items():
    names = {r["label"]: r["text"] for r in vanilla_table("sys_item.tb2")["rows"]}
    rows = []
    _load_full_effect_names()
    ALL_EFF_FULL.add("EFF_U_REVIVE")  # Chief's Meat / Ashes of Life; not named in the exe
    eff_names = itemdb.effect_names()
    used = {h: [] for h in eff_names}
    eff_cols = [c for n in (1, 2, 3) for c in ("effect%d" % n, "effect%d_value" % n,
                                                 "effect%d_value2" % n, "effect%d_time" % n,
                                                 "effect%d_extra" % n)]
    for it in itemdb.load_items():
        if not it["label"]:
            continue  # record 0 is an empty placeholder
        n = names.get(it["label"], {})
        name = (n.get("en") or "").replace("\n", " ")
        effs = []
        for e in it["effects"]:
            kind = eff_names.get(e["hash"], "%#x" % e["hash"])
            if kind == "NONE":
                effs += ["", "", "", "", ""]
                continue
            effs += [kind, e["value"], e["value2"], e["time"], e["extra"]]
            used.setdefault(e["hash"], []).append((it["label"], name, e))
        rows.append([it["label"], name, it["category"], it["price"],
                     it["stars"], it["shop"], it["unlock"], equip_names(it["equip"]),
                     itemdb.ELEMENTS[it["element"]] if it["category"] in WEAPON_CATEGORIES[:6]  # books/crystals: an effect
                     and it["element"] < len(itemdb.ELEMENTS) else "", it["level"]]
                    + [it[s] for s in STAT_FIELDS] + effs + [it["icon"], it["order"]]
                    + ([it["sprite"][:-4] if it["sprite"].endswith(".osb") else it["sprite"],
                        it["sprite_palette"], it["color"]] if it["category"] in WEAPON_CATEGORIES
                       else ["", "", ""]))
    dst = os.path.join(MOD, "all_items.csv")
    write_csv(dst, ["label", "name", "category", "price", "stars", "shop", "unlock", "equip", "element", "level"]
              + STAT_FIELDS + eff_cols + ["icon", "order", "sprite", "sprite_palette", "color"], rows)
    print("Wrote %d items to %s" % (len(rows), dst))

    erows = []
    full_of = {tb2.ice_hash(f): f for f in ALL_EFF_FULL}
    for h, items_using in sorted(used.items(), key=lambda kv: (-len(kv[1]), eff_names.get(kv[0], ""))):
        kind = eff_names.get(h, "%#x" % h)
        if kind == "NONE":
            continue
        ex = items_using[0] if items_using else None
        full = full_of.get(h, "")
        erows.append([kind, "use" if full.startswith("EFF_U_") or (not full and "EFF_U_" + kind in ALL_EFF_FULL)
                      else "equip",
                      itemdb.effect_status(kind, len(items_using)), len(items_using),
                      ex[0] if ex else "", ex[1] if ex else "",
                      ex[2]["value"] if ex else "", ex[2]["value2"] if ex else "",
                      ex[2]["time"] if ex else "", ex[2]["extra"] if ex else ""])
    edst = os.path.join(MOD, "all_effects.csv")
    write_csv(edst, ["effect", "kind", "status", "items_using_it", "example_label", "example_name",
                     "example_value", "example_value2", "example_time", "example_extra"], erows)
    print("Wrote %d effects to %s" % (len(erows), edst))
    item_names = {lab: (t.get("en") or "").replace("\n", " ") for lab, t in names.items()}
    list_drops(item_names)
    list_recipes(item_names)
    list_item_exchange(item_names)
    n = icons.export(os.path.join(MOD, "icons_original"))
    print("Wrote %d item icons to %s" % (n, os.path.join(MOD, "icons_original")))
    print("Copy a row's label into items.csv to change that item.")
    print("To redraw an icon, copy its PNG into mod\\icons and edit it there.")


ALL_EFF_FULL = set()  # filled by list_items via effect_names' source strings


def _load_full_effect_names():
    import re as _re
    d = itemdb.Exe(itemdb.EXE).d
    ALL_EFF_FULL.update(m.group().decode() for m in _re.finditer(rb"EFF_[A-Z0-9_]+(?=\x00)", d))


def build_drops(item_labels):
    """drops.csv (table, item, weight) -> drops.txt lines. table may use * wildcards."""
    import fnmatch
    path = os.path.join(MOD, "drops.csv")
    if not os.path.exists(path):
        return []
    tables = drops.load_tables()
    by_name = {t["name"]: t for t in tables}
    # what each table will hold after our edits, to catch full tables here
    state = {t["name"]: [list(s) for s in t["slots"]] for t in tables}
    lines = ["# Generated by Build mod from mod/drops.csv. Edit that file, not this one."]
    for row in read_csv(path):
        where = "drops.csv line %d" % row["_line"]
        pat, item, w = row.get("table", ""), row.get("item", ""), row.get("weight", "")
        if not pat or not item:
            problem(where, "needs a table and an item")
            continue
        if item not in item_labels:
            problem(where, "%s is not an item in the game or in items.csv" % item)
            continue
        weight = parse_number(where, "weight", w or "0")
        if weight is None:
            continue
        if not 0 <= weight <= 65535:
            problem(where, "weight must be between 0 and 65535")
            continue
        names = [n for n in by_name if fnmatch.fnmatchcase(n.upper(), pat.upper())]
        if not names:
            problem(where, "no chest table matches %s (see all_drops.csv)" % pat)
            continue
        wildcard = any(c in pat for c in "*?[")
        skipped = 0
        for name in names:
            slots = state[name]
            hit = [s for s in slots if s[1] and s[0] == item]
            if hit:
                hit[0][1] = weight
            elif weight:
                free = [s for s in slots if not s[1]]
                if not free:
                    if wildcard:
                        skipped += 1  # a pattern just leaves full tables alone
                    else:
                        problem(where, "%s has no free slot left for %s" % (name, item))
                    continue
                free[0][0], free[0][1] = item, weight
            lines.append("%s %s %d" % (name, item, weight))
        if skipped:
            print("Note: %s: %d of %d tables matching %s were full and were skipped."
                  % (where, skipped, len(names), pat))
    return lines


def list_drops(item_names):
    rows = []
    for t in drops.load_tables():
        items_txt = "; ".join("%s %s (%d)" % (lab, item_names.get(lab, ""), w)
                              for lab, w in t["slots"] if w)
        free = sum(1 for _, w in t["slots"] if not w)
        rows.append([t["name"], drops.chest_of(t["name"]), "rare" if t["rare"] else "normal",
                     t["level"], t["rare_chance"] if t["rare"] else "", free, items_txt])
    dst = os.path.join(MOD, "all_drops.csv")
    write_csv(dst, ["table", "chest", "kind", "up_to_level", "rare_chance_%", "free_slots",
                    "items (weight)"], rows)
    print("Wrote %d chest tables to %s" % (len(rows), dst))


RECIPE_COLUMNS = (["recipe", "menu", "result", "result_name"]
                  + [c % n for n in range(1, recipes.SLOTS + 1) for c in ("item%d", "count%d")]
                  + ["show", "ingredients", "notes"])


def show_text(menu, slots):
    """The show column for [(item, count, show)] of the used ingredients."""
    shows = [s for _, _, s in slots]
    if menu == "market":
        return ""
    if not any(shows):
        return "always"
    return "owned" if all(s == 1 for s in shows) else " ".join(map(str, shows))


def recipe_patterns(rows, game):
    """The rows of recipes.csv with a * in their name: {recipe: the game's recipe with the rows'
    changes, or None if they take it out}. A pattern is matched against the names and the results
    of the game's recipes, and can set show= (special upgrades) or take recipes out."""
    out = {}
    for row in rows:
        pat, where = row.get("recipe", ""), "recipes.csv line %d" % row["_line"]
        if "*" not in pat:
            continue
        menu, show = row.get("menu", "").lower(), row.get("show", "").lower()
        extra = [c for c in ["result"] + ["%s%d" % (c, n) for n in range(1, recipes.SLOTS + 1)
                                          for c in ("item", "count")] if row.get(c, "")]
        if extra or menu not in ("", "none") or (menu == "none") == bool(show):
            problem(where, "a row with a * can only set show, or take recipes out with menu none")
            continue
        if show not in ("", "always", "owned"):
            problem(where, "with a *, show should be always or owned, not %r" % row["show"])
            continue
        hits = [n for n, r in game.items() if fnmatch.fnmatchcase(n, pat) or fnmatch.fnmatchcase(r["result"], pat)]
        if show:
            hits = [n for n in hits if game[n]["menu"] == "upgrade"]
        if not hits:
            problem(where, "%s matches no %s in the game (see all_recipes.csv)"
                    % (pat, "special upgrade" if show else "recipe"))
        for n in hits:
            r = out.get(n) or game[n]
            out[n] = dict(r, slots=[(i, c, int(show == "owned") if c else 0) for i, c, _ in r["slots"]]) if show else None
    return out


def recipe_line(name, new, menu, result, slots):
    return "%s%s menu=%s result=%s need=%s show=%s" % (
        "new " if new else "", name, menu, result, ",".join("%s:%d" % s[:2] for s in slots),
        ",".join(str(s[2]) for s in slots))


def build_item_exchange(item_labels):
    """item_exchange.csv -> itemexchange.txt lines, "<gets> <gives> <number>" (see src/recipes.cpp)."""
    path = os.path.join(MOD, "item_exchange.csv")
    if not os.path.exists(path):
        return []
    game = {(gets, gives): n for gets, gives, n in recipes.load_item_exchange()}
    result, seen = {}, set()
    rows = read_csv(path)
    # rows with a * first, so a row for one exchange wins whatever the order
    for row in sorted(rows, key=lambda r: "*" not in r.get("get", "") + r.get("give", "")):
        where = "item_exchange.csv line %d" % row["_line"]
        gets, gives, number = row.get("get", ""), row.get("give", ""), row.get("number", "")
        if not gets or not gives or not number:
            problem(where, "needs get, give and number")
            continue
        n = parse_number(where, "number", number)
        if n is None:
            continue
        if not 0 <= n <= 999:
            problem(where, "number must be between 0 and 999")
            continue
        if "*" in gets + gives:
            hits = [k for k in game if fnmatch.fnmatchcase(k[0], gets) and fnmatch.fnmatchcase(k[1], gives)]
            if not hits:
                problem(where, "matches no item exchange in the game (see all_item_exchange.csv)")
            result.update((k, n) for k in hits)
            continue
        bad = [i for i in (gets, gives) if i not in item_labels]
        for i in bad:
            problem(where, "%s is not an item in the game or in items.csv" % i)
        if bad:
            continue
        if gets == gives:
            problem(where, "an item can't be exchanged for itself")
        elif (gets, gives) in seen:
            problem(where, "%s for %s is listed twice" % (gets, gives))
        elif not n and (gets, gives) not in game:
            problem(where, "the game has no exchange of %s for %s, so it can't be taken out" % (gives, gets))
        else:
            result[(gets, gives)] = n
        seen.add((gets, gives))
    return (["# Generated by Build mod from mod/item_exchange.csv. Edit that file, not this one."]
            + ["%s %s %d" % (k + (n,)) for k, n in result.items() if game.get(k) != n])


def list_item_exchange(item_names):
    rows = [[gets, item_names.get(gets, ""), gives, item_names.get(gives, ""), n, ""]
            for gets, gives, n in recipes.load_item_exchange()]
    dst = os.path.join(MOD, "all_item_exchange.csv")
    write_csv(dst, ["get", "get_name", "give", "give_name", "number", "notes"], rows)
    print("Wrote %d item exchanges to %s" % (len(rows), dst))


def build_recipes(item_labels):
    """recipes.csv -> recipes.txt lines (see src/recipes.cpp). A changed recipe's line always
    carries the whole recipe, so when two mods change one, the later mod's is used whole."""
    path = os.path.join(MOD, "recipes.csv")
    if not os.path.exists(path):
        return []
    game = {r["name"]: r for r in recipes.load_recipes()}
    lines = ["# Generated by Build mod from mod/recipes.csv. Edit that file, not this one."]
    seen = set()
    rows = read_csv(path)
    by_pattern = recipe_patterns(rows, game)
    for name, r in by_pattern.items():  # a row for one recipe wins over rows with a *
        if name in [row.get("recipe", "") for row in rows]:
            continue
        if not r:
            lines.append("remove %s" % name)
        elif r["slots"] != game[name]["slots"]:
            lines.append(recipe_line(name, False, r["menu"], r["result"], [s for s in r["slots"] if s[1]]))
    for row in rows:
        where = "recipes.csv line %d" % row["_line"]
        name, menu = row.get("recipe", ""), row.get("menu", "").lower()
        if "*" in name:
            continue
        before = len(problems)
        if not re.fullmatch(r"[A-Za-z0-9_]{1,60}", name):
            problem(where, "recipe needs a name made of letters, numbers and _, not %r" % name)
            continue
        if name in seen:
            problem(where, "%s is listed twice" % name)
            continue
        seen.add(name)
        old = game.get(name)
        if not old and name.upper().startswith("EXCHANGE_"):
            problem(where, "%s is not a recipe in the game (see all_recipes.csv; give a new recipe "
                           "another kind of name, like MOD_TRADE_1)" % name)
            continue
        if menu not in recipes.MENUS + ["", "none"]:
            problem(where, "menu should be market, upgrade or none, not %r" % row["menu"])
            continue
        if menu == "none":
            if old:
                lines.append("remove %s" % name)
            else:
                problem(where, "%s is not a recipe in the game, so it can't be taken out" % name)
            continue
        if not old and not menu:
            problem(where, "new recipe %s needs a menu (market or upgrade)" % name)
        menu = menu or (old["menu"] if old else "market")
        result = row.get("result", "") or (old["result"] if old else "")
        if not result:
            problem(where, "new recipe %s needs a result" % name)
        elif result not in item_labels:
            problem(where, "%s is not an item in the game or in items.csv" % result)

        start = by_pattern.get(name) or old
        slots = []  # used ingredients, in order
        for n in range(1, recipes.SLOTS + 1):
            item, count, show = start["slots"][n - 1] if start else ("", 0, 0)
            new_item, new_count = row.get("item%d" % n, ""), row.get("count%d" % n, "")
            if new_item and new_item != item:
                item, count = new_item, count or 1
            if new_count:
                v = parse_number(where, "count%d" % n, new_count)
                if v is None:
                    continue
                if not 0 <= v <= 999:
                    problem(where, "count%d must be between 0 and 999" % n)
                    continue
                count = v
            if not count:
                continue
            if not item:
                problem(where, "count%d is %d, but item%d is empty" % (n, count, n))
            elif item not in item_labels:
                problem(where, "%s is not an item in the game or in items.csv" % item)
            elif item in [s[0] for s in slots]:
                problem(where, "%s is listed twice; use one column with a higher count" % item)
            else:
                slots.append((item, count, show))
        if not slots and len(problems) == before:
            problem(where, "%s needs at least one ingredient" % name)

        show = row.get("show", "").lower()
        if show == "always":
            slots = [(i, c, 0) for i, c, _ in slots]
        elif show == "owned":
            slots = [(i, c, 1) for i, c, _ in slots]
        elif show:
            nums = re.split(r"[\s+/]+", show)
            if len(nums) != len(slots) or not all(x.isdigit() and int(x) <= 999 for x in nums):
                problem(where, "show should be always, owned, or one number (0 to 999) for each of the "
                               "%d ingredient(s), like \"1 0\", not %r" % (len(slots), row["show"]))
            else:
                slots = [(i, c, int(x)) for (i, c, _), x in zip(slots, nums)]
        if len(problems) > before:
            continue
        if old and (menu, result, slots) == (old["menu"], old["result"], [s for s in old["slots"] if s[1]]):
            continue  # a row copied from all_recipes.csv and left as it is
        lines.append(recipe_line(name, not old, menu, result, slots))
    return lines


def list_recipes(item_names):
    """all_recipes.csv, with recipes.csv's own columns so rows can be copied over."""
    rows = []
    for r in recipes.load_recipes():
        used = [s for s in r["slots"] if s[1]]
        rows.append([r["name"], r["menu"], r["result"], item_names.get(r["result"], "")]
                    + [v for item, count, _ in r["slots"] for v in ((item, count) if count else ("", ""))]
                    + [show_text(r["menu"], used),
                       " + ".join("%s x%d" % (item_names.get(i) or i, c) for i, c, _ in used), ""])
    dst = os.path.join(MOD, "all_recipes.csv")
    write_csv(dst, RECIPE_COLUMNS, rows)
    print("Wrote %d exchange and special upgrade recipes to %s" % (len(rows), dst))


SPRITE_FILES = ["pl0_cb00", "pl1_cb00", "pl1_cb01", "pl2_cb00", "pl3_cb00", "pl4_cb00", "pl5_cb00"]
SOURCE_TXT = "_source.txt"  # written by export: which game sprite file a folder came from


def asset_exists(asset):
    return os.path.exists(os.path.join(dmfd_data.DEFAULT_DH, dmfd_data.file_name(asset)))


def palette_asset(name):
    """Item palette names like 'Addon:6:pl0_cw00_pal.osb' -> 'Win/pl0_cw00_pal.osb'."""
    return "Win/" + re.sub(r"^Addon:\d+:", "", name)


_weapons = None


def weapon_files():
    """{sprite file stem: {"palette": asset, "items": [(label, color)]}} for every weapon sprite."""
    global _weapons
    if _weapons is None:
        _weapons = {}
        for it in itemdb.load_items():
            if it["category"] not in WEAPON_CATEGORIES or not it["sprite"].endswith(".osb"):
                continue
            stem = it["sprite"][:-4]
            if not asset_exists("Win/" + it["sprite"]):
                continue
            if stem not in _weapons:
                full = not sprites.is_paletted(sprites.load("Win/" + it["sprite"]))
                _weapons[stem] = {"pals": {}, "items": [], "full": full}
            w = _weapons[stem]
            pal = palette_asset(it["sprite_palette"])
            if asset_exists(pal):
                w["pals"][pal] = w["pals"].get(pal, 0) + 1
            w["items"].append((it["label"], it["color"]))
        for stem, w in list(_weapons.items()):
            if not w["pals"]:
                if w["full"]:
                    w["palette"] = ""
                else:
                    del _weapons[stem]
                continue
            # prefer the main palette file (most colors) over the _ex_pal one
            w["palette"] = max(w["pals"], key=lambda p: (len(osb.palettes(sprites.load(p))), w["pals"][p]))
    return _weapons


def sprite_palette(folder):
    """Palette 0 for a body (plN_cb00 -> Win/plN_pal.osb) or weapon sprite file, else None.

    Always the game's own palette, as exported: sprites are painted in the
    original colors, and edited palettes then change what those become."""
    if folder in weapon_files():
        w = weapon_files()[folder]
        return None if w["full"] else palettes.colors(sprites.load(w["palette"]))[0]
    m = re.match(r"pl(\d)_cb\d\d$", folder)
    return palettes.colors(sprites.load("Win/pl%s_pal.osb" % m.group(1)))[0] if m else None


edited_palettes = {}  # asset -> palette file bytes made by build_palettes()
PALETTE_NEW_RE = re.compile(r"^([A-Za-z0-9_]+) from ([A-Za-z0-9_]+)$", re.I)


def body_palette_files():
    return ["Win/pl%d_pal.osb" % n for n in range(6)]


def weapon_palette_files():
    return sorted({p for w in weapon_files().values() for p in w["pals"]})


def export_palettes(assets):
    out = os.path.join(MOD, "palettes_original")
    os.makedirs(out, exist_ok=True)
    for asset in assets:
        npal, ncol = palettes.export_png(sprites.load(asset), os.path.join(out, asset[4:-4] + ".png"))
    print("Exported %d palette file(s) to %s" % (len(assets), out))


def build_palettes():
    """mod/palettes/<name>.png edits Win/<name>.osb; '<new> from <name>.png' makes Win/<new>.osb."""
    folder = os.path.join(MOD, "palettes")
    edited_palettes.clear()
    if not os.path.isdir(folder):
        return {}
    for f in sorted(os.listdir(folder)):
        if not f.lower().endswith(".png"):
            continue
        where = "palettes\\" + f
        stem = f[:-4].strip()
        m = PALETTE_NEW_RE.match(stem)
        name, base = (m.group(1), m.group(2)) if m else (stem, stem)
        asset, base_asset = "Win/%s.osb" % name, "Win/%s.osb" % base
        if not asset_exists(base_asset):
            problem(where, "%s isn't a game palette file. To make a new one, name the picture like "
                           "'mod_cw00_pal from pl0_cw00_pal.png' (new name, then the file it starts from)" % base)
            continue
        if m and asset_exists(asset):
            problem(where, "%s already exists in the game; name the picture %s.png to edit it" % (name, name))
            continue
        if asset in edited_palettes:
            problem(where, "two pictures for %s" % name)
            continue
        b = sprites.load(base_asset)
        try:
            new = palettes.import_png(b, os.path.join(folder, f), report=lambda s: print("  note: " + s))
        except ValueError as e:
            problem(where, str(e))
            continue
        print("Palette %s%s" % (name, "" if name == base else " (new, from %s)" % base))
        if m:  # a new file needs its own palette ID, or the game confuses it with its source
            edited_palettes[asset] = palettes.set_id(new or b, name, base)
        elif new:
            edited_palettes[asset] = new
    return dict(edited_palettes)


# full color: class portraits, character-select illustrations, NPC and enemy faces
ART_FILES = ["com_pl_icon", "s_o0a00", "s_o0200", "cutin00", "cp_o0000", "face", "EmFace"]


def _export(folder):
    out = os.path.join(MOD, "sprites_original", folder)
    b = sprites.load("Win/%s.osb" % folder)
    n = sprites.export_frames(b, out, sprite_palette(folder) if sprites.is_paletted(b) else None)
    with open(os.path.join(out, SOURCE_TXT), "w", encoding="utf-8") as f:
        f.write(folder + "\n")
    print("Exported %d frames to %s" % (n, out))
    return n


def export_sprites(weapons=False):
    total = 0
    if not weapons:
        for folder in SPRITE_FILES + ART_FILES:
            total += _export(folder)
        export_palettes(body_palette_files())
    else:
        export_palettes(weapon_palette_files())
        names = {r["label"]: (r["text"].get("en") or "").replace("\n", " ")
                 for r in vanilla_table("sys_item.tb2")["rows"]}
        rows = []
        for folder, w in sorted(weapon_files().items()):
            total += _export(folder)
            rows.append([folder, w["palette"][4:-4], len(w["items"]),
                         "; ".join("%s (%s, color %d)" % (names.get(l, ""), l, c) for l, c in w["items"])])
        dst = os.path.join(MOD, "sprites_original", "weapons.csv")
        write_csv(dst, ["sprite", "sprite_palette", "items", "used by (name, label, color)"], rows)
        print("Wrote the list of weapon sprites and the items using them to %s" % dst)
    print("Copy the frames you want to change into mod\\sprites\\<same folder>, edit them, then run Build mod.")
    return total


REPLACE_TXT = "_replace.txt"  # in a sprite folder: its frames replace whole pictures


TRACKS_TXT = "_tracks.txt"  # in a sprite folder: animation values to set (e.g. an effect's light color)


def apply_tracks(b, path, where):
    """_tracks.txt lines: <animation name or 0xhash> <node 0xhash> <channel> <value>, '#' comments.
    Every key of that track gets the value. -> new bytes, or None if nothing changed."""
    out, total = b, 0
    for no, line in enumerate(open(path, encoding="utf-8-sig"), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        try:
            anim, node, chan, value = parts[0], int(parts[1], 16), int(parts[2]), float(parts[3])
        except (IndexError, ValueError):
            problem(where, "%s line %d should be: animation node channel value" % (TRACKS_TXT, no))
            continue
        ah = int(anim, 16) if anim.lower().startswith("0x") else tb2.ice_hash(anim)
        out, n = sprites.set_track(out, ah, node, chan, value)
        if not n:
            problem(where, "%s line %d: no such track (%s, node %08x, channel %d)" % (TRACKS_TXT, no, anim, node, chan))
        total += n
    if total:
        print("  %s: %d animation value(s) set" % (TRACKS_TXT, total))
    return out if total else None


OFFSETS_TXT = "_offsets.txt"  # in a sprite folder: move frame pictures (e.g. a weapon's place per frame)
TIMING_TXT = "_timing.txt"  # in a sprite folder: new animation lengths / picture key times
HITBOX_TXT = "_hitboxes.txt"  # in a sprite folder: attack boxes of frame pictures


def anim_index(b, tok):
    """a<n> -> n; 0x<hash> -> the index of the animation with that name hash in b."""
    tok = tok.strip()
    if tok.lower().startswith("0x"):
        h = int(tok, 16)
        for a in sprites.animations(b):
            if a["hash"] == h:
                return a["index"]
        raise ValueError("no animation with hash %s in this file" % tok)
    return int(tok.lstrip("aA"))


def follow_timing(b, body_folder, where, only=()):
    """A weapon follows a body's retiming (see apply_timing). -> (new bytes, animations changed)."""
    folder = os.path.join(MOD, "sprites", body_folder)
    path = os.path.join(folder, TIMING_TXT)
    if not os.path.exists(path):
        raise ValueError("sprites\%s has no %s" % (body_folder, TIMING_TXT))
    base = body_folder
    if not asset_exists("Win/%s.osb" % base):
        src = os.path.join(folder, SOURCE_TXT)
        base = open(src, encoding="utf-8-sig").read().strip() if os.path.exists(src) else ""
    body = sprites.load("Win/%s.osb" % base)
    banims = sprites.animations(body)
    only = {banims[anim_index(body, t)]["hash"] for t in only}
    mine = {a["hash"]: a["index"] for a in sprites.animations(b)}
    out, done, skipped = b, 0, 0
    for line in open(path, encoding="utf-8-sig"):
        line = line.split("#", 1)[0].strip()
        parts = line.split()
        if len(parts) < 3 or parts[0].lower() == "follow" or parts[1].lower() == "nodes":
            continue
        if any(":" in x for x in parts[2:]) or "loop" in parts[2:]:
            skipped += 1
            continue
        bi = anim_index(body, parts[0])
        h = banims[bi]["hash"]
        if h not in mine or (only and h not in only):
            continue
        old, old_len = sprites.key_times(body, bi)
        new = [float(x) for x in parts[2:]]
        if len(old) == len(new) + 1:
            old = old[:-1]  # the closing key at the old length (set_timing moves it to the new one)
        if len(old) != len(new):
            continue
        out = sprites.warp_timing(out, mine[h], old, old_len, new, float(parts[1]))
        done += 1
    if skipped:
        print("  note: %d picture-track line(s) of sprites\%s can't carry over to a weapon" % (skipped, body_folder))
    print("  follows sprites\%s: %d animation(s) retimed the same way" % (body_folder, done))
    return out, done


def apply_timing(b, path, where):
    """_timing.txt lines, '#' comments:
        a<index> <length> <t0> <t1> ...       new start time for each picture key, in order
        a<index> <length> <time>:<key> ... [loop <from> <every> <key> <key> ...]
            a new picture track: show the animation's own picture <key> (0-based) from <time>;
            "loop" then cycles the listed keys every <every> ticks from <from> up to <length>.
        a<index> nodes <n>                    keep only the animation's first n nodes (drops e.g.
            the tether attach point of the Empress's wire animations)
        follow <body folder> [<anim> ...]     (a weapon folder) every plain retiming in that body
            folder's _timing.txt, applied to this file's animations of the same name: each key
            moves to where its moment falls in the new timing (picture-track lines can't carry over);
            listing animations (the body's a<n> or 0x<hash>) follows only those
    <index> is a<n> (this file's numbering) or 0x<animation name hash>.
    -> new bytes, or None if nothing changed."""
    out, done = b, 0
    def idx(tok):
        return anim_index(out, tok)
    for no, line in enumerate(open(path, encoding="utf-8-sig"), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        try:
            if parts[0].lower() == "follow":
                n = follow_timing(out, parts[1], where, parts[2:])
                out, k = n
                done += k
                continue
            if len(parts) == 3 and parts[1].lower() == "nodes":
                out = sprites.set_node_count(out, idx(parts[0]), int(parts[2]))
                done += 1
                continue
            index, length, rest = idx(parts[0]), float(parts[1]), parts[2:]
            if any(":" in x for x in rest) or "loop" in rest:
                keys, loop = [], None
                if "loop" in rest:
                    i = rest.index("loop")
                    rest, loop = rest[:i], rest[i + 1:]
                def keyof(k):  # an own picture key, or m<mesh> (any picture of the file)
                    return k.lower() if k[:1] in "mM" else int(k)
                for x in rest:
                    t, k = x.split(":")
                    keys.append((float(t), keyof(k)))
                if loop:
                    t, every, cyc = float(loop[0]), float(loop[1]), [keyof(x) for x in loop[2:]]
                    j = 0
                    while t < length:
                        keys.append((t, cyc[j % len(cyc)]))
                        t += every
                        j += 1
                out = sprites.set_keys(out, index, length, keys)
            else:
                out = sprites.set_timing(out, index, length, [float(x) for x in rest])
            done += 1
        except (IndexError, ValueError) as e:
            problem(where, "%s line %d: %s" % (TIMING_TXT, no, e))
    if done:
        print("  %s: %d animation(s) retimed" % (TIMING_TXT, done))
    return out if done else None


def apply_offsets(b, path, where):
    """_offsets.txt lines, '#' comments; x forward (as drawn facing right), y up, in pixels:
        m<mesh> <dx> <dy>             move that frame picture
        a<anim> <dx> <dy>             move every picture of that animation
        a<anim> k<key> <dx> <dy>      move the picture its key <key> (0-based) shows
    <anim> is the animation's number in this file (aNNN in its frame names) or 0x<name hash>,
    which is the same in a body and its weapons (a weapon file numbers its animations its own way).
    A picture shown elsewhere too moves there as well (noted). Moves of one picture add up.
    -> new bytes, or None if nothing changed."""
    anims = sprites.animations(b)
    moves = {}
    for no, line in enumerate(open(path, encoding="utf-8-sig"), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        try:
            what = parts[0].lower()
            if what.startswith("m"):
                meshes = [int(what[1:])]
                dx, dy = float(parts[1]), float(parts[2])
            elif what.startswith("a") or what.startswith("0x"):
                if what.startswith("0x"):
                    h = int(what, 16)
                    found = [a["index"] for a in anims if a["hash"] == h]
                    if not found:
                        raise ValueError("no animation with hash %s in this file" % what)
                    index = found[0]
                else:
                    index = int(what[1:])
                if not 0 <= index < len(anims):
                    raise ValueError("no animation %d" % index)
                pics = [m for _, m in sprites.frames(anims[index])]
                if parts[1].lower().startswith("k"):
                    key = int(parts[1][1:])
                    if not 0 <= key < len(pics):
                        raise ValueError("animation %d has %d picture keys" % (index, len(pics)))
                    meshes = [pics[key]]
                    dx, dy = float(parts[2]), float(parts[3])
                else:
                    meshes = sorted(set(pics))
                    dx, dy = float(parts[1]), float(parts[2])
            else:
                raise ValueError("starts with m<picture>, a<animation> or 0x<animation hash>")
            for m in meshes:
                ox, oy = moves.get(m, (0.0, 0.0))
                moves[m] = (ox + dx, oy + dy)
        except (IndexError, ValueError) as e:
            problem(where, "%s line %d: %s" % (OFFSETS_TXT, no, e))
    out = b
    for m, (dx, dy) in sorted(moves.items()):
        try:
            out = sprites.move_picture(out, m, dx, dy)
        except ValueError as e:
            problem(where, "%s: %s" % (OFFSETS_TXT, e))
            continue
        uses = sprites.pictures_using(b, m)
        if len(uses) > 1:
            print("  note: picture m%d is shown in %d places (%s), all moved" % (
                m, len(uses), ", ".join("a%03d k%d" % u for u in uses[:6]) + (" ..." if len(uses) > 6 else "")))
    if moves:
        print("  %s: %d picture(s) moved" % (OFFSETS_TXT, len(moves)))
    return out if moves else None


def apply_hitboxes(b, path, where):
    """_hitboxes.txt lines, '#' comments:
        m<mesh> attack <x> <y> <w> <h> <kind>   the frame picture's attack boxes become this one box
                                                (center x, center y up from the feet, size, kind)
        m<mesh> attack none                     the frame picture deals no hit
        m<mesh> attack <x y w h kind> <x y w h kind> ...
                                                several boxes (at most as many as the picture has)
        m<mesh> hurt ...                        the same for its hurt boxes (where it can be hit)
    a<n> or 0x<hash> in place of m<mesh>: every picture of that animation.
        m<mesh> attack <x> <y> <w> <h> <kind> from m<donor>
            for a frame with no attack record: it takes over the donor frame's first one (the
            donor then deals no hit; frames with the same box may share one donor)
    -> new bytes, or None if nothing changed."""
    out, done = b, 0
    for no, line in enumerate(open(path, encoding="utf-8-sig"), 1):
        line = line.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        try:
            tok = parts[0].lower()
            if tok.startswith("m"):
                meshes = [int(tok[1:])]
            else:
                ai = anim_index(out, tok)
                meshes = sorted({m for _, m in sprites.frames(sprites.animations(out)[ai])})
            if parts[1].lower() not in ("attack", "hurt"):
                raise ValueError("expected 'attack' or 'hurt'")
            which = 0 if parts[1].lower() == "attack" else 1
            donor = None
            if len(parts) >= 9 and parts[7].lower() == "from":
                donor = int(parts[8].lstrip("mM"))
                parts = parts[:7]
            if parts[2].lower() != "none" and donor is None and len(parts) > 7:
                nums = [int(x) for x in parts[2:]]
                if len(nums) % 5:
                    raise ValueError("boxes are groups of 5: x y w h kind")
                boxes = [tuple(nums[i:i + 5]) for i in range(0, len(nums), 5)]
                for mesh in meshes:
                    out = sprites.set_boxes(out, mesh, boxes, which)
                    done += 1
                continue
            box = None if parts[2].lower() == "none" else tuple(int(x) for x in parts[2:7])
            if box is not None and len(box) != 5:
                raise ValueError("a box is x y w h kind")
            for mesh in meshes:
                out = sprites.set_attack_box(out, mesh, box, donor, which)
                done += 1
        except (IndexError, ValueError) as e:
            problem(where, "%s line %d: %s" % (HITBOX_TXT, no, e))
    if done:
        print("  %s: %d frame(s) changed" % (HITBOX_TXT, done))
    return out if done else None


def class_palette_for(folder):
    """(palette name, color row 0) of the class in classes.csv whose body is this sprite
    folder and whose palette this mod makes, else None. A new class's body is then painted
    in its own colors: its palette can hold colors the base class never used."""
    path = os.path.join(MOD, "classes.csv")
    if not os.path.exists(path):
        return None
    for row in read_csv(path):
        if row.get("body", "").strip() != folder:
            continue
        name = row.get("palette", "").strip()
        b = edited_palettes.get("Win/%s.osb" % name)
        if b:
            return name, palettes.colors(b)[0]
    return None


def build_sprites():
    """mod/sprites/<folder>/*.png -> {asset: decoded sprite file}.

    A folder named after a game sprite file (pl0_cb00, pl0_cw03) edits that file.
    Any other name makes a new sprite file Win/<folder>.osb, starting from the
    file named in the folder's _source.txt (export writes it), for new weapons.
    """
    root = os.path.join(MOD, "sprites")
    out = {}
    if not os.path.isdir(root):
        return out
    for folder in sorted(os.listdir(root)):
        path = os.path.join(root, folder)
        if not os.path.isdir(path):
            continue
        where = "sprites\\" + folder
        pngs = sorted(os.path.join(path, f) for f in os.listdir(path) if f.lower().endswith(".png"))
        asset = "Win/%s.osb" % folder
        base = folder
        if not asset_exists(asset):
            src = os.path.join(path, SOURCE_TXT)
            base = open(src, encoding="utf-8-sig").read().strip() if os.path.exists(src) else ""
            if not re.match(r"^[A-Za-z0-9_]+$", folder):
                problem(where, "a new sprite file's folder name may only use letters, digits and _")
                continue
            if not base or not asset_exists("Win/%s.osb" % base):
                problem(where, "this isn't a game sprite file; for a new one, copy a whole exported folder "
                               "(it has a %s saying which file it starts from)" % SOURCE_TXT)
                continue
        elif not pngs and not any(os.path.exists(os.path.join(path, t))
                                  for t in (TRACKS_TXT, TIMING_TXT, HITBOX_TXT, OFFSETS_TXT)):
            continue
        b = sprites.load("Win/%s.osb" % base)
        full = not sprites.is_paletted(b)
        pal = None if full else sprite_palette(base)
        own = None if full else class_palette_for(folder)
        if own and pngs:
            print("  colors are matched to %s (the palette of the class using this body)" % own[0])
            pal = own[1]
        replace = os.path.exists(os.path.join(path, REPLACE_TXT))
        if pal is None and not full:
            problem(where, "%s uses a palette Build mod doesn't know; class bodies (pl0_cb00), weapons "
                           "(pl0_cw00) and full-color pictures (com_pl_icon) can be edited" % base)
            continue
        print("%s %s%s%s ..." % ("Importing %d frame(s) into" % len(pngs) if pngs else "Changing", asset,
                                                         "" if base == folder else " (new, from %s)" % base,
                                                         " (full color)" if full else ""))
        if replace and pngs:
            print("  %s: each frame here replaces its whole picture (own tiles, nothing shared)" % REPLACE_TXT)
        new = sprites.import_frames(b, pngs, pal, report=lambda m: print("  note: " + m),
                                    replace=replace) if pngs else None
        tracks = os.path.join(path, TRACKS_TXT)
        if os.path.exists(tracks):
            new = apply_tracks(new or b, tracks, where) or new
        timing = os.path.join(path, TIMING_TXT)
        if os.path.exists(timing):
            new = apply_timing(new or b, timing, where) or new
        hitbox = os.path.join(path, HITBOX_TXT)
        if os.path.exists(hitbox):
            new = apply_hitboxes(new or b, hitbox, where) or new
        offsets = os.path.join(path, OFFSETS_TXT)
        if os.path.exists(offsets):
            new = apply_offsets(new or b, offsets, where) or new
        if base != folder:
            new, n = sprites.rename_self_refs(new or b, base + ".osb", folder + ".osb")
            if n:
                print("  note: %d reference(s) to %s.osb inside it now name %s.osb" % (n, base, folder))
        if new or base != folder:
            out[asset] = new or b
    return out


BASE_CLASSES = {"empress": 0, "warrior": 1, "shinobi": 2, "witch": 3, "oracle": 4, "bandit": 5}
# class picture spots without art show the empty picture (never the base class's art)
MISSING_ART = [("panel_art", "select panel"), ("highlight_art", "select highlight"),
               ("portrait_art", "small portrait"), ("portrait_large_art", "large portrait"),
               ("bar_face_art", "bar face"), ("hud_face_art", "quest HUD face"),
               ("hud_frame_art", "quest HUD life frame")]
EMPTY_PICTURES = [
    ("Win/com_pl_icon.osb", [("PlIcon_1", "MOD_EMPTY_PlIcon"), ("PlIcon_1_24", "MOD_EMPTY_PlIcon_24")]),
    ("Win/s_o0200.osb", [("PlFace_1", "MOD_EMPTY_PlFace")]),
    ("Win/cp_o0000.osb", [("皇女顔01", "MOD_EMPTY_HudFace_1"), ("皇女顔02", "MOD_EMPTY_HudFace_2"),
                           ("皇女ライフ", "MOD_EMPTY_HudFrame", "frame")]),
]


ART_COLUMNS = ("panel_art", "highlight_art", "portrait_art", "portrait_large_art", "bar_face_art",
               "hud_face_art", "hud_face2_art", "hud_frame_art")


def class_id(text):
    """A class's unique name as the loader keys it: letters, digits, '.', '_' and '-' only."""
    return re.sub(r"[^A-Za-z0-9._-]+", "_", text.strip()).strip("_").lower()


def collect_classes(sprite_files):
    """mod/classes.csv -> class definitions (no numbers: the combiner hands those out).

    Columns: id (optional, a unique name; defaults to the name), name, moves (which existing
    class's moves it borrows; 'base' is the old name for it), body, palette, quest_hud,
    status_hud, description, the *_art pictures, test_saves. A 'class' column (old test
    sheets) is kept only as a hint for carrying old saves over.
    """
    path = os.path.join(MOD, "classes.csv")
    if not os.path.exists(path):
        return []
    defs = []
    seen = set()
    for row in read_csv(path):
        where = "classes.csv line %d" % row["_line"]
        name = row.get("name", "").strip()
        cid = class_id(row.get("id", "") or name)
        if not cid:
            problem(where, "needs a name (or an id)")
            continue
        if cid in seen:
            problem(where, "two classes named %s; give each class its own name or id" % cid)
            continue
        seen.add(cid)
        moves = (row.get("moves", "") or row.get("base", "")).strip().lower() or "empress"
        if moves not in BASE_CLASSES:
            problem(where, "moves should be one of %s" % ", ".join(BASE_CLASSES))
            continue
        need = [c for c in ("body", "palette") if not row.get(c, "").strip()]
        if need or not name:
            problem(where, "%s needs %s (without them it would be invisible or unnamed)"
                    % (cid, " and ".join(need + ([] if name else ["name"]))))
            continue
        d = {"id": cid, "name": name, "moves": BASE_CLASSES[moves]}
        ok = True
        for field in ("body", "palette", "quest_hud", "status_hud"):  # sprite files (made in mod\sprites)
            v = re.sub(r"\.osb$", "", row.get(field, "").strip())
            if not v:
                continue
            asset = "Win/%s.osb" % v
            if asset not in sprite_files and not asset_exists(asset):
                problem(where, "%s %s isn't in the game or made by mod\\sprites / mod\\palettes" % (field, v))
                ok = False
                continue
            d[field] = v
        if row.get("description", "").strip():
            d["description"] = row["description"]
        if row.get("test_saves", "").strip().lower() in ("1", "yes", "true"):
            d["test_saves"] = True
        if row.get("class", "").strip().isdigit():
            d["was"] = int(row["class"])  # its number in older builds (carries old saves over)
        art = {}
        for col in ART_COLUMNS:
            v = row.get(col, "").strip()
            if not v:
                continue
            pth = v if os.path.isabs(v) else os.path.join(MOD, v)
            if not os.path.exists(pth):
                problem(where, "%s: no file %s" % (col, pth))
                ok = False
            else:
                art[col[:-4]] = pth  # panel, highlight, portrait, portrait_large, ...
        d["art"] = art
        missing = [what for col, what in MISSING_ART if not row.get(col, "").strip()]
        if missing:
            print("  %s has no %s: those spots show the empty picture" % (name, ", no ".join(missing)))
        if ok:
            defs.append(d)
    if defs:
        print("Classes: %d" % len(defs))
    return defs


def number_classes(defs):
    """Hand out class numbers. A class rides in the slot of the class whose moves it borrows
    (the game picks moves by slot), so it gets the first free page in that column: number
    6 * page + moves. The order is fixed (by id), so everyone with the same mods gets the same
    numbers. Returns the defs with "cls" set; problems if a column runs past class 127."""
    used = set()
    out = []
    for d in sorted(defs, key=lambda d: d["id"]):
        n = 6 + d["moves"]
        while n in used:
            n += 6
        if n > 127:
            problem("classes", "too many classes borrow the %s's moves (no free page left for %s)"
                    % ([k for k, v in BASE_CLASSES.items() if v == d["moves"]][0], d["id"]))
            continue
        used.add(n)
        out.append(dict(d, cls=n))
    return sorted(out, key=lambda d: d["cls"])


def apply_classes(defs, sprite_files, tables):
    """Numbered class definitions -> classes.txt lines; adds their names, descriptions and
    pictures to the shared game files (text tables, select art, portraits, faces)."""
    lines = []
    art = {}  # class -> {"panel": png, ..., "base": moves}
    for d in defs:
        cls, base = d["cls"], d["moves"]
        line = "%d base=%d id=%s" % (cls, base, d["id"])
        if d.get("was"):
            line += " was=%d" % d["was"]
        for field in ("body", "palette", "quest_hud", "status_hud"):
            if d.get(field):
                line += " %s=%s.osb" % (field, d[field])
        body, pal = d.get("body"), d.get("palette")
        if body and pal and "Win/%s.osb" % pal in sprite_files:
            # the game finds a class's palette by the hash of "<body>.osp" (see palettes.osp_id)
            sprite_files["Win/%s.osb" % pal] = palettes.set_id(sprite_files["Win/%s.osb" % pal], pal, sprite=body)
        if d.get("test_saves"):
            line += " test_saves=1"  # testing: the game's save writes go to SystemData.bin.class-test
        if d.get("description"):
            # select-screen info box: PLxx_INFO in sys_plselect.tb2, four pages ("|" separates
            # them in the sheet, \n is a line break); missing pages are the base class's.
            t = tables.setdefault("sys_plselect.tb2", vanilla_table("sys_plselect.tb2"))
            label, base_label = "PL%02d_INFO" % cls, "PL%02d_INFO" % base
            pages = [x.strip().replace("\\n", "\n") for x in d["description"].split("|")]
            t["rows"] = [r for r in t["rows"] if r["label"] != label]
            for r in [r for r in t["rows"] if r["label"] == base_label]:
                v = r["variant"]
                text = {lang: pages[v] for lang in t["langs"]} if v < len(pages) else dict(r["text"])
                t["rows"].append({"label": label, "variant": v, "aux": r["aux"], "text": text})
            line += " info=%s" % label
        art[cls] = dict(d.get("art", {}))  # every extra class's page gets a layout (with its page hint)
        art[cls]["base"] = base
        # the class's name in menus (CLASS_<nn>, like CLASS_00 = EMPRESS)
        label = "CLASS_%02d" % cls
        for table in ("sys_common.tb2", "sys_status_help.tb2"):
            t = tables.setdefault(table, vanilla_table(table))
            tpl = next((r for r in t["rows"] if r["label"] == "CLASS_00"), None)
            if not tpl:
                continue
            t["rows"] = [r for r in t["rows"] if r["label"] != label]
            t["rows"].append({"label": label, "variant": 0, "aux": tpl["aux"],
                              "text": {lang: d["name"] for lang in t["langs"]}})
        line += " name=%s" % label
        lines.append(line + " empty=1")
    if not art:
        return lines
    # character-select art: new pictures, highlight animations and per-page layouts in s_o0a00
    asset = "Win/s_o0a00.osb"
    try:
        new, highlights, pages = selectart.build(sprite_files.get(asset) or sprites.load(asset), art,
                                                 report=lambda m: print("  note: " + m))
    except ValueError as e:
        problem("classes", str(e))
        return lines
    sprite_files[asset] = new
    for i, line in enumerate(lines):
        cls = int(line.split()[0])
        if highlights.get(cls):
            line += " highlight=1"
        if pages.get(cls // 6):
            line += " pagelayout=1"
        lines[i] = line
    # portraits (com_pl_icon): small PlIcon_<n> (inn, lobby) and large PlIcon_<n>_24
    asset = "Win/com_pl_icon.osb"
    try:
        new, has = selectart.portraits(sprite_files.get(asset) or sprites.load(asset), art,
                                       report=lambda m: print("  note: " + m))
    except ValueError as e:
        problem("classes", str(e))
        return lines
    if has:
        sprite_files[asset] = new
        for i, line in enumerate(lines):
            cls = int(line.split()[0])
            if has.get(cls):
                lines[i] = line + " portrait=%d" % has[cls]  # 1 small, 2 large, 3 both
        print("Portraits: %d class(es)" % len(has))
    # the bar party menu's big face (s_o0200)
    asset = "Win/s_o0200.osb"
    try:
        new, bf = selectart.bar_faces(sprite_files.get(asset) or sprites.load(asset), art,
                                      report=lambda m: print("  note: " + m))
    except ValueError as e:
        problem("classes", str(e))
        return lines
    if bf:
        sprite_files[asset] = new
        for i, line in enumerate(lines):
            if bf.get(int(line.split()[0])):
                lines[i] = line + " barface=1"
    # the "empty" picture (the game's gray "no element" dash) for every class picture spot
    for asset, names in EMPTY_PICTURES:
        try:
            sprite_files[asset] = selectart.add_empties(sprite_files.get(asset) or sprites.load(asset), names,
                                                        report=lambda m: print("  note: " + m))
        except ValueError as e:
            problem("classes", "empty picture in %s: %s" % (asset, e))
            return lines
    # quest HUD faces (cp_o0000)
    asset = "Win/cp_o0000.osb"
    try:
        new, hf = selectart.hud_faces(sprite_files.get(asset) or sprites.load(asset), art,
                                      report=lambda m: print("  note: " + m))
    except ValueError as e:
        problem("classes", str(e))
        return lines
    if hf:
        sprite_files[asset] = new
        for i, line in enumerate(lines):
            if hf.get(int(line.split()[0])):
                lines[i] = line + " hudface=1"
        print("HUD faces: %d class(es)" % len(hf))
    # quest HUD life frames (cp_o0000)
    try:
        new, fr = selectart.hud_frames(sprite_files.get(asset) or sprites.load(asset), art,
                                       report=lambda m: print("  note: " + m))
    except ValueError as e:
        problem("classes", str(e))
        return lines
    if fr:
        sprite_files[asset] = new
        for i, line in enumerate(lines):
            if fr.get(int(line.split()[0])):
                lines[i] = line + " hudframe=1"
        print("HUD life frames: %d class(es)" % len(fr))
    print("Select screen art: %d class picture(s), %d page layout(s)" %
          (sum(1 for a in art.values() for k in ("panel", "highlight") if a.get(k)), len(pages)))
    # page prompt texts for the select screen ("RT Page 2/3"), drawn by the game from
    # PadInfo.tb2 like its Confirm / Return; the content mod picks MOD_PAGE_<page>
    npages = max(art) // 6 + 1
    t = tables.setdefault("PadInfo.tb2", vanilla_table("PadInfo.tb2"))
    tpl = next(r for r in t["rows"] if r["label"] == "RETURN")
    t["rows"] = [r for r in t["rows"] if not r["label"].startswith("MOD_PAGE_")]
    for page in range(npages):
        t["rows"].append({"label": "MOD_PAGE_%d" % (page + 1), "variant": 0, "aux": tpl["aux"],
                          "text": {lang: "Page %d/%d" % (page + 1, npages) for lang in t["langs"]}})
    return lines




def read_layout(sprite_files):
    """mod/layout.csv: file, anim, part, x, y, scale_x, scale_y, picture -> [[asset, anim, part, field, value]]."""
    path = os.path.join(MOD, "layout.csv")
    rows = []
    if not os.path.exists(path):
        return rows
    for row in read_csv(path):
        where = "layout.csv line %d" % row["_line"]
        f, part = row.get("file", ""), row.get("part", "")
        if not f or not part:
            problem(where, "needs file and part")
            continue
        asset = "Win/%s.osb" % re.sub(r"\.osb$", "", f)
        if asset not in sprite_files and not asset_exists(asset):
            problem(where, "no sprite file %s" % f)
            continue
        anim = None
        if row.get("anim"):
            try:
                anim = int(row["anim"])
            except ValueError:
                problem(where, "anim should be a number (or empty for all)")
                continue
        for field in ("x", "y", "scale_x", "scale_y", "picture"):
            if row.get(field):
                try:
                    v = float(row[field])
                except ValueError:
                    problem(where, "%s should be a number" % field)
                    continue
                rows.append([asset, anim, part, field, v])
    return rows


def apply_layout(rows, sprite_files, where="layout"):
    """Layout edits -> changes sprite_files in place."""
    edits = {}  # asset -> [(anim, part, field, value)]
    for asset, anim, part, field, v in rows:
        edits.setdefault(asset, []).append((anim, part, field, v))
    for asset, ed in edits.items():
        b = sprite_files.get(asset) or sprites.load(asset)
        new = layout.apply(b, ed, report=lambda m: problems.append("%s: %s" % (where, m[8:])))
        print("Layout: %d change(s) in %s" % (len(ed), asset))
        if new:
            sprite_files[asset] = new


def find_icons():
    """mod/icons/NN*.png -> {NN: path}; the file name must start with the icon number."""
    folder = os.path.join(MOD, "icons")
    found = {}
    if not os.path.isdir(folder):
        return found
    for f in sorted(os.listdir(folder)):
        if not f.lower().endswith(".png"):
            continue
        m = re.match(r"(\d+)", f)
        if not m:
            problem("icons\\" + f, "the file name must start with the icon number, e.g. 16_herb.png")
            continue
        n = int(m.group(1))
        if n in found:
            problem("icons\\" + f, "two files for icon %d" % n)
            continue
        found[n] = os.path.join(folder, f)
    return found


def mod_info():
    """mod/mod.ini: the mod's name, version, author, description and folder name."""
    path = os.path.join(MOD, "mod.ini")
    if not os.path.exists(path):
        with open(path, "w", encoding="utf-8") as f:
            f.write("; About this mod. folder = its folder in the game's mods folder (letters, digits, _ and -).\n"
                    "; license = the license you share the mod under, e.g. CC BY 4.0 or MIT (optional; the\n"
                    "; Mod Manager shows it). Your mod is yours: the kit's own license doesn't cover it.\n"
                    "[mod]\nname=My Mod\nversion=1.0\nauthor=\ndescription=\nlicense=\nfolder=MyMod\n")
        print("Wrote mod\\mod.ini: set your mod's name there.")
    import configparser
    cp = configparser.ConfigParser(interpolation=None)
    cp.read(path, encoding="utf-8-sig")
    info = dict(cp["mod"]) if cp.has_section("mod") else {}
    info.setdefault("name", "My Mod")
    info.setdefault("version", "1.0")
    folder = re.sub(r"[^A-Za-z0-9_-]+", "", info.get("folder", "") or info["name"])
    if not folder:
        problem("mod.ini", "folder should use letters, digits, _ or -")
    info["folder"] = folder
    return info


def text_changes(tables):
    """What the mod changed in each text table, compared with the game: added or changed rows."""
    out = []
    for fname, t in sorted(tables.items()):
        vanilla = {(r["label"], r["variant"]): r for r in vanilla_table(fname)["rows"]}
        for r in t["rows"]:
            v = vanilla.get((r["label"], r["variant"]))
            if v is None or v["text"] != r["text"] or v["aux"] != r["aux"]:
                out.append({"file": fname, "label": r["label"], "variant": r["variant"], "aux": r["aux"],
                            "text": r["text"]})
    return out


def write_package(info, package, assets, files):
    """build/package/<folder>: mod.ini + data/ (package.json, assets, pictures) [+ effects.txt, rebalance.ini]."""
    import json
    import shutil
    out = os.path.join(ROOT, "build", "package", info["folder"])
    if os.path.isdir(out):
        shutil.rmtree(out)
    data = os.path.join(out, "data")
    os.makedirs(data)
    import zlib
    for asset, b in assets.items():  # compressed (art files are large unpacked)
        p = os.path.join(data, "assets", *asset.split("/")) + ".z"
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(zlib.compress(b, 9))
    for rel, src in files.items():
        p = os.path.join(data, *rel.split("/"))
        os.makedirs(os.path.dirname(p), exist_ok=True)
        shutil.copyfile(src, p)
    package["assets"] = sorted(assets)
    # new files (not the game's own): the combiner gives them names of their own per mod
    package["new_assets"] = sorted(a for a in assets if not asset_exists(a))
    package["palettes"] = sorted(a for a in assets if a in edited_palettes)
    with open(os.path.join(data, "package.json"), "w", encoding="utf-8") as f:
        json.dump(package, f, ensure_ascii=False, indent=1)
    # mod\effects.txt: the mod's lines for the Effect Tweaks code mod (which reads every mod's)
    effects = os.path.join(MOD, "effects.txt")
    if os.path.isfile(effects):
        shutil.copyfile(effects, os.path.join(out, "effects.txt"))
        print("effects.txt included (needs the Effect Tweaks code mod)")
    # mod\rebalance.ini: a preset for the Rebalance code mod (its Balance tab lists it)
    preset = os.path.join(MOD, "rebalance.ini")
    if os.path.isfile(preset):
        shutil.copyfile(preset, os.path.join(out, "rebalance.ini"))
        print("rebalance.ini included (a preset for the Rebalance code mod, 0.20 or newer)")
    with open(os.path.join(out, "mod.ini"), "w", encoding="utf-8") as f:
        f.write("; A data mod for the DMFD mod loader, made with Build mod.\n[mod]\n")
        for k in ("name", "version", "author", "description", "license"):
            f.write("%s=%s\n" % (k, info.get(k, "").replace("\n", " ")))
        f.write("enabled=1\n")
    return out


def install_package(out, folder):
    """Copy the package to <game>\\mods\\<folder> (keeping its enabled= setting)."""
    import shutil
    dst = os.path.join(GAME, "mods", folder)
    enabled = None
    ini = os.path.join(dst, "mod.ini")
    if os.path.exists(ini):
        for line in open(ini, encoding="utf-8-sig"):
            if line.strip().lower().startswith("enabled="):
                enabled = line.strip()[8:]
    if os.path.isdir(os.path.join(dst, "data")):
        shutil.rmtree(os.path.join(dst, "data"))
    for extra in ("effects.txt", "rebalance.ini"):  # (gone from the mod: gone from the game)
        if os.path.isfile(os.path.join(dst, extra)):
            os.remove(os.path.join(dst, extra))
    shutil.copytree(out, dst, dirs_exist_ok=True)
    if enabled is not None:
        text = open(ini, encoding="utf-8").read().replace("enabled=1", "enabled=" + enabled)
        open(ini, "w", encoding="utf-8").write(text)
    return dst


def build_stages():
    """mod/stages/<stage>_<layer>.csv -> {"stXXX.stb": stage file}. Each sheet replaces one layer's
    spawns (a layer the map doesn't have yet is added, for a new quest)."""
    folder = os.path.join(MOD, "stages")
    out = {}
    if not os.path.isdir(folder):
        return out
    parsed = {}
    for fn in sorted(os.listdir(folder)):
        if not fn.lower().endswith(".csv"):
            continue
        stem = fn[:-4]
        stage, _, layer = stem.partition("_Layer")
        if not layer and "_#" in stem:
            stage, _, h = stem.partition("_#")
            layer = "#" + h
        elif layer:
            layer = "Layer" + layer
        where = "stages\\" + fn
        if stage not in stages.STAGES or not layer:
            problem(where, "the name must be <stage>_<layer>.csv, like st010_Layer0.csv "
                           "(see stages_original\\quests.csv)")
            continue
        if layer.startswith("Layer") and layer not in stages.LAYER_NAMES:
            problem(where, "%s is not a layer name (LayerCommon, Layer0 to Layer7)" % layer)
            continue
        if stage not in parsed:
            parsed[stage] = stages.parse(stages.load(stage))
        stages.set_layer(parsed[stage], layer, read_csv(os.path.join(folder, fn)), where, problems)
    for stage, st in parsed.items():
        out[stage + ".stb"] = stages.build(st)
    return out


def export_stages():
    return stages.export(os.path.join(MOD, "stages_original"))


def build():
    """mod/ -> a data mod package (build/package/<folder>), installed into the game's mods
    folder; then every switched-on data mod is combined into the game's DataMod."""
    info = mod_info()
    known = {it["label"] for it in itemdb.load_items() if it["label"]}
    tables = {}
    item_lines = build_items(tables, known)
    build_text(tables)
    icon_pngs = find_icons()
    palette_files = build_palettes()
    sprite_files = build_sprites()
    sprite_files.update(palette_files)
    stage_files = build_stages()
    sprite_files.update(stage_files)
    layout_rows = read_layout(sprite_files)
    class_defs = collect_classes(sprite_files)
    game_items = {it["label"]: it for it in itemdb.load_items() if it["label"]}
    dlc_notes = []
    for line in item_lines[1:]:  # weapon pictures and palettes must exist
        t = line.split()
        base = game_items.get(t[2][5:] if t[0] == "new" and t[2].startswith("copy=") else t[0], {})
        for tok in t:
            key, _, val = tok.partition("=")
            if key in ("sprite", "sprite_palette"):
                if val == base.get(key):
                    continue  # the game's own value (DLC weapons, Dagger of Thieves' missing sprite)
                asset = palette_asset(val) if key == "sprite_palette" else "Win/" + val
                if asset in sprite_files or asset_exists(asset):
                    continue
                if val.startswith("Addon:"):  # DLC files sit in DataAddonHash, which we can't read
                    dlc_notes.append("items.csv: %s uses DLC %s %s; it can't be checked, and players "
                                     "without that DLC may not see it" % (t[1] if t[0] == "new" else t[0],
                                                                         key, val[:-4]))
                    continue
                problems.append("items.csv: %s uses %s %s, which isn't in the game or in mod\\%s"
                                % (t[1] if t[0] == "new" else t[0],
                                   key, val[:-4], "palettes" if key == "sprite_palette" else "sprites"))
    for line in item_lines[1:]:  # icon numbers must exist
        for tok in line.split():
            if tok.startswith("icon="):
                n = int(tok[5:], 0)
                if n > 23 and n not in icon_pngs:
                    problems.append("items.csv: %s uses icon %d, but there is no mod\\icons\\%d_....png"
                                    % (line.split()[1] if line.startswith("new ") else line.split()[0], n, n))
    new_labels = {line.split()[1] for line in item_lines[1:] if line.startswith("new ")}
    drop_lines = build_drops(known | new_labels)
    recipe_lines = build_recipes(known | new_labels)
    exchange_lines = build_item_exchange(known | new_labels)
    for n in dlc_notes:
        print("Note: " + n)
    if problems:
        print("Nothing was changed. Please fix these first:\n")
        for p in problems:
            print("  - " + p)
        return False

    files = {}  # path in data/ -> source picture
    for d in class_defs:  # the class pictures travel with the mod
        for k, src in list(d["art"].items()):
            rel = "art/%s/%s" % (d["id"], os.path.basename(src))
            files[rel] = src
            d["art"][k] = rel
    icon_list = []
    for n, src in sorted(icon_pngs.items()):
        rel = "icons/%s" % os.path.basename(src)
        files[rel] = src
        icon_list.append({"n": n, "png": rel})
    package = {
        "format": 1,
        "classes": class_defs,
        "text": text_changes(tables),
        "items": item_lines[1:],
        "drops": drop_lines[1:],
        "recipes": recipe_lines[1:],
        "item_exchange": exchange_lines[1:],
        "icons": icon_list,
        "layout": layout_rows,
    }
    out = write_package(info, package, sprite_files, files)
    print("Built %s %s: %d class(es), %d item line(s), %d text change(s), %d icon(s), %d chest slot(s), "
          "%d recipe(s), %d item exchange(s), %d sprite/palette file(s), %d stage file(s)." % (
              info["name"], info["version"], len(class_defs), max(0, len(item_lines) - 1),
              len(package["text"]), len(icon_list), max(0, len(drop_lines) - 1), max(0, len(recipe_lines) - 1), max(0, len(exchange_lines) - 1),
              len(sprite_files) - len(stage_files), len(stage_files)))
    print("Package to share: %s" % out)
    if PACKAGE_ONLY:  # making a release: don't touch the game
        return True
    dst = install_package(out, info["folder"])
    print("Installed in: %s" % dst)
    import combine_mods
    if not combine_mods.combine():
        return False
    print("Start the game to see the changes (restart it if it is running).")
    return True


def main(argv):
    global PACKAGE_ONLY, MOD
    PACKAGE_ONLY = "--package-only" in argv
    if "--mod" in argv:  # --mod <folder>: build another mod's sheets (default: mod\)
        i = argv.index("--mod")
        if i + 1 >= len(argv):
            print("--mod needs a folder")
            sys.exit(1)
        MOD = os.path.abspath(argv[i + 1])
    os.makedirs(MOD, exist_ok=True)
    try:
        if "--list" in argv:
            ok = list_items() or True
        elif "--export-sprites" in argv:
            ok = export_sprites() > 0
        elif "--export-weapons" in argv:
            ok = export_sprites(weapons=True) > 0
        elif "--export-stages" in argv:
            ok = export_stages() > 0
        else:
            ok = build()
    except FileNotFoundError as e:
        print("Could not find a game file: %s" % e.filename)
        ok = False
    sys.exit(0 if ok else 1)


if __name__ == "__main__":
    main(sys.argv)
