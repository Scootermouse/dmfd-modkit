"""Community mods: check a submitted mod's source, build it ourselves, and list it.

Community mods live in the repo as SOURCE, one folder per mod: community/<Folder>/ holds what the
modder edits in their own mod\\ folder (mod.ini, items.csv, text.csv, sprites\\..., and so on).
Nobody's zip is ever passed on: we review the source, build the mod with Build mod on our own PC,
zip it here, host that copy on our GitHub release, and the Mod Manager checks every download
against the size and SHA-256 written into the mod list. See docs/submitting-mods.md.

usage: tools\\py.bat tools\\community.py check <folder> [...]   static checks only (no game needed;
                                                               GitHub runs this on pull requests)
       tools\\py.bat tools\\community.py build <folder>         checks, builds with Build mod, zips
                                                               into dist/community/, updates
                                                               community/community.json
       tools\\py.bat tools\\community.py list                   dist/mods.json = the kit's entries
                                                               + community/community.json
<folder> is community/<Folder> (or just <Folder>).
"""
import configparser
import datetime
import hashlib
import json
import os
import re
import subprocess
import sys
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import anyroom  # noqa: E402

ROOT = os.path.dirname(HERE)
COMMUNITY = os.path.join(ROOT, "community")
LISTING = os.path.join(COMMUNITY, "community.json")
OUT = os.path.join(ROOT, "dist", "community")
# Approved community mods are files of this release on our GitHub (a pre-release, so it never
# becomes "Latest": the Mod Manager reads .../releases/latest/download/mods.json).
COMMUNITY_TAG = "community"
COMMUNITY_URL = "https://github.com/Scootermouse/dmfd-modkit/releases/download/%s/" % COMMUNITY_TAG

# What a mod's source may hold: spreadsheets, text, pictures. No programs or scripts of any kind.
ALLOWED_EXT = {".csv", ".txt", ".ini", ".png", ".md"}
# Made by List all items / Export sprites from the modder's own game: game data, never shared.
FORBIDDEN_FILES = {"all_items.csv", "all_effects.csv", "all_drops.csv", "all_recipes.csv", "all_item_exchange.csv"}
FORBIDDEN_DIRS = {"sprites_original", "icons_original", "palettes_original", "stages_original"}
MAX_FILE = 8 * 1024 * 1024
MAX_TOTAL = 60 * 1024 * 1024
FOLDER_RE = re.compile(r"^[A-Za-z0-9_-]{2,40}$")
# Folder names the kit itself uses (its mods, and test or private names).
RESERVED = {"Rebalance", "QuickSpells", "SkipQuit", "HolyUp", "CoopDiag", "EffectTweaks", "DamageMeter",
            "ScreenShake", "StatCap", "StarterWeapon", "RecipeExample", "TestClasses",
            "DataMod", "ModManager"}
NEEDED = ("name", "version", "author", "description", "folder")
FIXED_DATE = (2000, 1, 1, 0, 0, 0)  # zips are made byte-for-byte the same from the same files


def folder_path(arg):
    p = arg if os.path.isabs(arg) or os.sep in arg or "/" in arg else os.path.join(COMMUNITY, arg)
    return os.path.abspath(p)


def read_ini(path):
    cp = configparser.ConfigParser(interpolation=None, strict=False)
    cp.read(path, encoding="utf-8-sig")
    return {k: v.strip() for k, v in cp["mod"].items()} if cp.has_section("mod") else {}


def check(src):
    """Static checks of community/<Folder>. -> (info from mod.ini, list of problems)."""
    problems = []
    name = os.path.basename(src.rstrip("\\/"))
    if not os.path.isdir(src):
        return {}, ["%s: no such folder" % src]
    if not FOLDER_RE.match(name):
        problems.append("folder name %r: use 2-40 letters, digits, _ or -" % name)
    if name in RESERVED:
        problems.append("folder name %r is used by the kit itself" % name)
    ini = os.path.join(src, "mod.ini")
    info = read_ini(ini) if os.path.isfile(ini) else {}
    if not os.path.isfile(ini):
        problems.append("mod.ini is missing")
    for k in NEEDED:
        if not info.get(k):
            problems.append("mod.ini: %s= is empty" % k)
    if info.get("dll"):
        problems.append("mod.ini: dll= (community code mods aren't taken yet; data mods only)")
    if info.get("folder") and info["folder"] != name:
        problems.append("mod.ini: folder=%s but the folder is %s (they must match)" % (info["folder"], name))
    if info.get("version") and not re.match(r"^[0-9][0-9A-Za-z.\-]{0,15}$", info["version"]):
        problems.append("mod.ini: version %r: start with a number, e.g. 1.0" % info["version"])
    total, files = 0, 0
    for dirpath, dirs, names in os.walk(src):
        rel_dir = os.path.relpath(dirpath, src)
        for d in list(dirs):
            if d.lower() in FORBIDDEN_DIRS:
                problems.append("%s: exported game files, don't include them" % os.path.join(rel_dir, d))
                dirs.remove(d)
        for n in names:
            rel = os.path.normpath(os.path.join(rel_dir, n))
            p = os.path.join(dirpath, n)
            if os.path.islink(p):
                problems.append("%s: links aren't allowed" % rel)
                continue
            files += 1
            size = os.path.getsize(p)
            total += size
            ext = os.path.splitext(n)[1].lower()
            if n.lower() in FORBIDDEN_FILES:
                problems.append("%s: a list made from your game, don't include it" % rel)
            elif ext not in ALLOWED_EXT:
                problems.append("%s: file type %s isn't allowed (only %s)" % (rel, ext or "(none)", " ".join(sorted(ALLOWED_EXT))))
            if size > MAX_FILE:
                problems.append("%s: %.1f MB, over the %d MB limit per file" % (rel, size / 1e6, MAX_FILE // 1000000))
            if ext == ".png":
                with open(p, "rb") as f:
                    if f.read(8) != b"\x89PNG\r\n\x1a\n":
                        problems.append("%s: not a real PNG picture" % rel)
            elif ext in (".csv", ".txt", ".ini", ".md"):
                raw = open(p, "rb").read()
                if b"\0" in raw:
                    problems.append("%s: not a text file" % rel)
                else:
                    try:
                        raw.decode("utf-8-sig")
                    except UnicodeDecodeError:
                        try:
                            raw.decode("cp1252")
                        except UnicodeDecodeError:
                            problems.append("%s: unreadable text (save it as UTF-8)" % rel)
    if total > MAX_TOTAL:
        problems.append("the mod is %.1f MB, over the %d MB limit" % (total / 1e6, MAX_TOTAL // 1000000))
    if files <= 1:
        problems.append("nothing but mod.ini: the mod changes nothing")
    info["folder"] = name
    info["has_sprites"] = any(os.path.isdir(os.path.join(src, d)) for d in ("sprites", "palettes", "icons"))
    return info, problems


def fnv_hex(path):
    """The loader's fingerprint of a data mod: FNV-1a of its package.json."""
    h = 2166136261
    for b in open(path, "rb").read():
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return "%08x" % h


def zip_package(pkg, folder, out):
    """The built package as <folder>/... in a zip with fixed dates and order (same files, same zip)."""
    paths = []
    for dirpath, _, names in os.walk(pkg):
        for n in names:
            paths.append(os.path.join(dirpath, n))
    with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
        for p in sorted(paths, key=lambda s: os.path.relpath(s, pkg).replace(os.sep, "/").lower()):
            arc = folder + "/" + os.path.relpath(p, pkg).replace(os.sep, "/")
            zi = zipfile.ZipInfo(arc, FIXED_DATE)
            zi.compress_type = zipfile.ZIP_DEFLATED
            zi.external_attr = 0o644 << 16
            with open(p, "rb") as f:
                z.writestr(zi, f.read(), compresslevel=9)


def load_listing():
    if os.path.isfile(LISTING):
        return json.load(open(LISTING, encoding="utf-8"))
    return {"format": 1, "mods": []}


def save_listing(listing):
    os.makedirs(COMMUNITY, exist_ok=True)
    with open(LISTING, "w", encoding="utf-8", newline="\n") as f:
        json.dump(listing, f, ensure_ascii=False, indent=1)
        f.write("\n")


def build(src):
    info, problems = check(src)
    if problems:
        sys.exit("Not built:\n  " + "\n  ".join(problems))
    folder = info["folder"]
    py = sys.executable
    r = subprocess.run([py, "-I", os.path.join(HERE, "build_mod.py"), "--mod", src, "--package-only"])
    if r.returncode != 0:
        sys.exit("Build mod failed (see above): not listed.")
    pkg = os.path.join(ROOT, "build", "package", folder)
    if not os.path.isfile(os.path.join(pkg, "data", "package.json")):
        sys.exit("Build mod made no package in %s: not listed." % pkg)
    built = read_ini(os.path.join(pkg, "mod.ini"))
    if built.get("dll"):
        sys.exit("The built package names a dll: not listed.")
    for dirpath, _, names in os.walk(pkg):  # what goes to players: data only
        for n in names:
            if os.path.splitext(n)[1].lower() in (".dll", ".exe", ".bat", ".cmd", ".ps1", ".py", ".js", ".vbs"):
                sys.exit("The built package holds %s: not listed." % n)
    os.makedirs(OUT, exist_ok=True)
    zname = "%s-%s.zip" % (folder, info["version"])
    zpath = os.path.join(OUT, zname)
    zip_package(pkg, folder, zpath)
    data = open(zpath, "rb").read()
    ver = {"version": info["version"], "date": datetime.date.today().isoformat(), "url": COMMUNITY_URL + zname,
           "size": len(data), "sha256": hashlib.sha256(data).hexdigest(),
           "fingerprint": fnv_hex(os.path.join(pkg, "data", "package.json"))}
    if info.get("changes"):
        ver["changes"] = info["changes"]
    listing = load_listing()
    mods = listing.setdefault("mods", [])
    prev = next((m for m in mods if m.get("id") == folder), {})
    old = [v for v in prev.get("versions", []) if v.get("version") != ver["version"]]
    tags = [t.strip() for t in info.get("tags", "").split(",") if t.strip()]
    entry = {"id": folder, "name": info["name"], "author": info["author"], "summary": info["description"],
             "description": prev.get("description", ""),
             "tags": ["community"] + [t for t in (tags or prev.get("tags", [])) if t != "community"],
             "type": "data", "online": anyroom.online(os.path.join(pkg, "data", "package.json")), "license": info.get("license", ""),
             "homepage": info.get("homepage", prev.get("homepage", "")), "images": prev.get("images", []),
             "versions": [ver] + old}
    mods[:] = [m for m in mods if m.get("id") != folder] + [entry]
    mods.sort(key=lambda m: m["id"].lower())
    save_listing(listing)
    print("Built %s %s: dist/community/%s (%d bytes, sha256 %s, fingerprint %s)" %
          (info["name"], info["version"], zname, ver["size"], ver["sha256"], ver["fingerprint"]))
    if info["has_sprites"]:
        print("NOTE: this mod has edited pictures (sprites, palettes or icons): check the art in review.")
    print("Next: attach dist/community/%s to the '%s' release on GitHub (a pre-release), then run\n"
          "  tools\\py.bat tools\\community.py list   and upload dist/mods.json to the latest release." % (zname, COMMUNITY_TAG))


def merge(listing_mods, community_mods):
    """The mod list's entries with community entries added (an id the kit uses keeps the kit's)."""
    have = {m["id"] for m in listing_mods if "community" not in m.get("tags", [])}
    kept = [m for m in listing_mods if "community" not in m.get("tags", [])]
    return kept + [m for m in community_mods if m["id"] not in have]


def list_only():
    """dist/mods.json = its kit entries + community/community.json (between kit releases)."""
    path = os.path.join(ROOT, "dist", "mods.json")
    if not os.path.isfile(path):
        sys.exit("dist/mods.json is missing: run make_release.py first (or download the latest release's copy there).")
    listing = json.load(open(path, encoding="utf-8"))
    listing["mods"] = merge(listing.get("mods", []), load_listing().get("mods", []))
    listing["updated"] = datetime.date.today().isoformat()
    with open(path, "w", encoding="utf-8") as f:
        json.dump(listing, f, ensure_ascii=False, indent=1)
    n = sum(1 for m in listing["mods"] if "community" in m.get("tags", []))
    print("dist/mods.json: %d mod(s), %d of them community mods" % (len(listing["mods"]), n))


def main(argv):
    if len(argv) < 2 or argv[1] not in ("check", "build", "list"):
        sys.exit(__doc__)
    if argv[1] == "list":
        return list_only()
    if len(argv) < 3:
        sys.exit(__doc__)
    if argv[1] == "build":
        return build(folder_path(argv[2]))
    bad = 0
    targets = argv[2:]
    for t in targets:
        src = folder_path(t)
        info, problems = check(src)
        label = os.path.relpath(src, ROOT)
        if problems:
            bad += 1
            print("FAIL %s\n  %s" % (label, "\n  ".join(problems)))
        else:
            print("ok   %s: %s %s by %s%s" % (label, info["name"], info["version"], info["author"],
                                             " (has edited pictures: check the art)" if info["has_sprites"] else ""))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main(sys.argv)
