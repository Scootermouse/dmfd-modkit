"""Which data mods work in any online room: the same rule as the loader (src/anyroom.h, which
explains it) and the Mod Manager (RoomCheck.AnyRoomPackage). Used for the mod list's "online".

    python -I tools/anyroom.py     checks it against tools/anyroom_cases.txt
"""
import json
import os
import sys

OWN = {"recipes", "item_exchange", "drops", "text", "icons", "new_assets"}


def only_own_game(package):
    """package: the text of a data\\package.json -> True if other players don't need the mod."""
    try:
        p = json.loads(package)
    except ValueError:
        return False
    if not isinstance(p, dict) or type(p.get("format", 1)) is not int or p.get("format", 1) != 1:
        return False
    for k, v in p.items():
        if k in ("assets", "palettes"):
            if not isinstance(v, list) or not all(isinstance(x, str) for x in v):
                return False
        elif k != "format" and k not in OWN and v not in ([], {}):
            return False
    return set(p.get("assets", [])) <= set(p.get("palettes", []))


def online(package_path):
    """"any" or "same" for a built data mod. effects.txt next to the package always has to match."""
    if os.path.isfile(os.path.join(os.path.dirname(package_path), "effects.txt")) or \
       os.path.isfile(os.path.join(os.path.dirname(os.path.dirname(package_path)), "effects.txt")):
        return "same"
    with open(package_path, encoding="utf-8-sig") as f:
        return "any" if only_own_game(f.read()) else "same"


if __name__ == "__main__":
    n = fails = 0
    for line in open(os.path.join(os.path.dirname(os.path.abspath(__file__)), "anyroom_cases.txt"), encoding="utf-8"):
        case, sep, want = line.rstrip("\r\n").rpartition(" => ")
        if line.startswith("#") or not sep:
            continue
        n += 1
        got = "any" if only_own_game(case) else "match"
        if got != want:
            fails += 1
            print("FAIL (want %s): %s" % (want, case))
    print("any room (mod list): %d case(s), %d failure(s)" % (n, fails))
    sys.exit(1 if fails or not n else 0)
