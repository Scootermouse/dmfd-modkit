r"""Stage files (.stb): what spawns where on each map, as spreadsheets.

A stage file (stXXX.stb, key set90210, encrypted only) holds the spawns of one map, in layers:
LayerCommon (loaded for every quest on the map) and Layer0..Layer7 (one per quest: byte 1 of
the quest's key picks it, so The Ogre Fort uses st010 Layer0 and Dreaming of Treasure Layer1).
A spawn is a type, a position and a few setting words; there are no scripts. See
FORMAT.md.

    python -I tools/stages.py export [folder]   one CSV per layer + quests.csv (default
                                                mod\stages_original)
    python -I tools/stages.py test              export and re-import every layer; every
                                                stage file must come back byte-identical

In the CSV each row is one spawn:
    name      what it is, where known (ignored when building)
    category  1 = enemy, 6 = object (chest, gimmick...), 2 and 10 are rare
    type      the type number within the category
    x, y      position in pixels; x = 0 is the map's left edge. Quests start at a point of
              their own (The Ogre Fort: about x = 11344), not at the left edge
    param     chests (6, 26): the chest number, which picks the chest's contents
              (TREASUREBOX_QUEST_<area>_<layer>_<number>, then its DROP_ tables)
    p, a, b, c  other setting words, meaning not known yet: copy them from a similar row
Rows may be in any order: the build sorts them by x (the game needs that), puts back the
first and last marker rows and rebuilds the layer's list of types.
"""
import csv
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import dmfd_data  # noqa: E402
import tb2  # noqa: E402

STAGES = ["st000", "st010", "st020", "st030", "st040", "st050", "st060", "st070", "st080", "st090",
          "st0a0", "st0b0", "st0c0", "st0c1", "st0c3", "st0d0", "st0e0", "st0e0_01", "st0e0_ed4", "st0f0"]
LAYER_NAMES = ["LayerCommon"] + ["Layer%d" % i for i in range(8)] + ["LayerAlways%d" % i for i in range(8)]
NAME_OF = {tb2.ice_hash(n): n for n in LAYER_NAMES}
SENTINEL = 0xFFFFFFFF
LOW, HIGH = 0xFF7FFFFF, 0x7F7FFFFF  # -FLT_MAX / +FLT_MAX: the first and last marker rows' x

# What some type numbers are (seen in the game). Add more as they're found.
NAMES = {
    (1, 6): "enemy: flying wasp with purple bulbs",
    (1, 8): "enemy: poison crab",
    (1, 0x11): "enemy: yellow archer goblin",
    (6, 0x1A): "chest",
}
COLUMNS = ["name", "category", "type", "x", "y", "param", "p", "a", "b", "c"]

QUEST_DB = 0x1355CE8  # quest table in the exe: 0x5C-byte records


def layer_name(h):
    return NAME_OF.get(h, "#%08x" % h)


def layer_hash(name):
    return int(name[1:], 16) if name.startswith("#") else tb2.ice_hash(name)


def parse(b):
    """Decrypted stage file -> {"head": u32, "layers": [(hash, recsize, [records])], "points": bytes,
    "name": bytes}. Records are bytes, markers included."""
    hs, n, total, npts, ptsofs = struct.unpack_from("<5I", b, 0)
    layers = []
    for i in range(n):
        size, h, na, oa, nb, ob = struct.unpack_from("<6I", b, hs + 0x18 * i)
        recs, p = [], ob
        for _ in range(nb):
            rs = struct.unpack_from("<I", b, p)[0]
            recs.append(b[p:p + rs])
            p += rs
        rsize = len(recs[0]) if recs else 0x24
        types = [struct.unpack_from("<HH", b, oa + 4 * k) for k in range(na)]
        layers.append({"hash": h, "recsize": rsize, "types": types, "records": recs})
    return {"head": hs, "layers": layers, "points": b[ptsofs:ptsofs + 0x18 * npts], "name": b[total:]}


def build(st):
    hs, layers = st["head"], st["layers"]
    out = bytearray(hs + 0x18 * len(layers))
    body = bytearray()
    cur = len(out)
    for i, L in enumerate(layers):
        types = b"".join(struct.pack("<HH", *t) for t in L["types"])
        recs = b"".join(L["records"])
        struct.pack_into("<6I", out, hs + 0x18 * i, 0x18, L["hash"], len(L["types"]), cur,
                         len(L["records"]), cur + len(types))
        body += types + recs
        cur += len(types) + len(recs)
    out += body
    ptsofs = len(out)
    out += st["points"]
    struct.pack_into("<5I", out, 0, hs, len(layers), len(out), len(st["points"]) // 0x18, ptsofs)
    return bytes(out) + st["name"]


def load(stage):
    """The game's own stage file, decrypted."""
    name = stage + ".stb"
    raw = open(os.path.join(dmfd_data.DEFAULT_DH, dmfd_data.file_name(name)), "rb").read()
    return dmfd_data.decode(raw)[0]


def _num(v):
    f = struct.unpack("<f", struct.pack("<f", v))[0]
    return str(int(f)) if f == int(f) and abs(f) < 1e9 else repr(f)


def rows_of(layer):
    """A layer's spawns (markers left out) as CSV rows."""
    out = []
    for r in layer["records"]:
        w = struct.unpack_from("<6I", r)
        if w[1] == SENTINEL:
            continue
        x, y = struct.unpack_from("<2f", r, 0x18)
        cat, typ = w[1] >> 16, w[1] & 0xFFFF
        c = str(struct.unpack_from("<I", r, 0x20)[0]) if len(r) >= 0x24 else ""
        out.append([NAMES.get((cat, typ), ""), cat, typ, _num(x), _num(y), w[5],
                    "0x%x" % w[2], w[3], w[4], c])
    return out


def marker(x_bits, size):
    r = bytearray(size)
    struct.pack_into("<2I", r, 0, size, SENTINEL)
    struct.pack_into("<I", r, 0x18, x_bits)
    return bytes(r)


def _int(v, where, field, problems, default=None):
    v = (v or "").strip()
    if v == "" and default is not None:
        return default
    try:
        return int(v, 0)
    except ValueError:
        problems.append("%s: %s must be a whole number (got %r)" % (where, field, v))
        return 0


def _float(v, where, field, problems):
    try:
        return float((v or "").strip())
    except ValueError:
        problems.append("%s: %s must be a number (got %r)" % (where, field, v))
        return 0.0


def set_layer(st, name, rows, where="", problems=None):
    """Replace one layer's spawns with CSV rows (dicts with lower-case keys, as build_mod.read_csv
    gives). Sorts by x, adds the marker rows and rebuilds the type list. Adds the layer if the
    stage file doesn't have it (a new quest's layer)."""
    problems = problems if problems is not None else []
    h = layer_hash(name)
    layer = next((L for L in st["layers"] if L["hash"] == h), None)
    if layer is None:
        layer = {"hash": h, "recsize": 0x24, "types": [], "records": []}
        st["layers"].append(layer)
    size = layer["recsize"]
    recs = []
    for i, row in enumerate(rows):
        w = "%s line %s" % (where, row.get("_line", i + 2))
        cat = _int(row.get("category"), w, "category", problems)
        typ = _int(row.get("type"), w, "type", problems)
        if not (0 < cat < 0xFFFF and 0 <= typ <= 0xFFFF):
            problems.append("%s: category/type out of range" % w)
            continue
        x = _float(row.get("x"), w, "x", problems)
        y = _float(row.get("y"), w, "y", problems)
        r = bytearray(size)
        struct.pack_into("<6I", r, 0, size, (cat << 16) | typ, _int(row.get("p"), w, "p", problems, 2),
                         _int(row.get("a"), w, "a", problems, 0), _int(row.get("b"), w, "b", problems, 0),
                         _int(row.get("param"), w, "param", problems, 0))
        struct.pack_into("<2f", r, 0x18, x, y)
        if size >= 0x24:
            struct.pack_into("<I", r, 0x20, _int(row.get("c"), w, "c", problems, 0))
        recs.append(bytes(r))
    recs.sort(key=lambda r: struct.unpack_from("<f", r, 0x18)[0])  # stable: equal x keep their order
    layer["records"] = [marker(LOW, size)] + recs + [marker(HIGH, size)]
    ids = {struct.unpack_from("<I", r, 4)[0] for r in recs}
    layer["types"] = sorted(((i & 0xFFFF, i >> 16) for i in ids), key=lambda t: (t[1], t[0]))
    return problems


def quests(exe_path=None):
    """[(label, number, layer, area, stage file, title label)] from the game's quest table."""
    import items
    x = items.Exe(exe_path or items.EXE)
    o = x.off(QUEST_DB)
    n, rs, to, ro, so = struct.unpack_from("<5I", x.d, o)
    pool = o + so

    def cstr(ofs):
        return x.d[pool + ofs:x.d.index(b"\0", pool + ofs)].decode("utf-8", "replace")
    out = []
    for i in range(n):
        r = x.d[o + ro + rs * i:o + ro + rs * (i + 1)]
        key = struct.unpack_from("<I", r, 4)[0]
        out.append((cstr(struct.unpack_from("<I", r, 0x10)[0]).replace("_CAPTION", ""), key & 0xFF,
                    (key >> 8) & 0xFF, (key >> 16) & 0xFF, cstr(struct.unpack_from("<I", r, 0x14)[0]),
                    cstr(struct.unpack_from("<I", r, 8)[0])))
    return out


def export(folder):
    os.makedirs(folder, exist_ok=True)
    files = 0
    have = {}
    for stage in STAGES:
        st = parse(load(stage))
        for L in st["layers"]:
            nm = layer_name(L["hash"])
            path = os.path.join(folder, "%s_%s.csv" % (stage, nm))
            with open(path, "w", newline="", encoding="utf-8-sig") as f:
                w = csv.writer(f)
                w.writerow(COLUMNS)
                w.writerows(rows_of(L))
            have[(stage, nm)] = len(L["records"]) - 2
            files += 1
    titles = {}
    try:
        t = tb2.parse(dmfd_data.decode(open(os.path.join(dmfd_data.DEFAULT_DH,
                                                          dmfd_data.file_name("sys_quest.tb2")), "rb").read())[0])
        titles = {r["label"]: (r["text"].get("en") or "").replace("\n", " ") for r in t["rows"]}
    except Exception:
        pass
    rows = []
    for label, number, layer, area, stb, title in quests():
        if number == 0 or "_TITLE" not in title:
            continue  # the test quest and records the game doesn't use
        stage = stb[:-4]
        csvname = "%s_Layer%d.csv" % (stage, layer) if (stage, "Layer%d" % layer) in have else "(none)"
        rows.append([label, titles.get(title, ""), stage, "Layer%d" % layer, csvname, number])
    with open(os.path.join(folder, "quests.csv"), "w", newline="", encoding="utf-8-sig") as f:
        w = csv.writer(f)
        w.writerow(["quest", "title", "stage", "layer", "spawn sheet", "quest number"])
        w.writerows(rows)
    print("Wrote %d layer sheets and quests.csv to %s" % (files, folder))
    print("LayerCommon spawns on every quest of its map; Layer<n> only on the quest that uses it.")
    return files


def test():
    """Export every layer to rows and back: the stage files must come back byte-identical."""
    bad = 0
    for stage in STAGES:
        b = load(stage)
        st = parse(b)
        if build(st) != b:
            print(stage, "container does not rebuild")
            bad += 1
            continue
        for L in list(st["layers"]):
            rows = [dict(zip(COLUMNS, map(str, r))) for r in rows_of(L)]
            probs = set_layer(st, layer_name(L["hash"]), rows, stage)
            if probs:
                print(stage, probs[:3])
                bad += 1
        if build(st) != b:
            print(stage, "rows do not rebuild")
            bad += 1
    print("all %d stage files identical" % len(STAGES) if not bad else "%d problem(s)" % bad)
    return bad == 0


if __name__ == "__main__":
    cmd = sys.argv[1] if len(sys.argv) > 1 else ""
    if cmd == "export":
        export(sys.argv[2] if len(sys.argv) > 2 else os.path.join(os.path.dirname(HERE), "mod", "stages_original"))
    elif cmd == "test":
        sys.exit(0 if test() else 1)
    else:
        print(__doc__)
