"""Black market exchanges and special upgrades (built into the exe; see FORMAT.md, "Recipes").

Both workshop menus read the table cExchangeDB: one record per recipe, with a result item and up
to eight ingredients. A byte picks the menu. Special upgrades are only listed when the character
can equip the result, or owns the "show" count of every ingredient.
"""
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import items as itemdb  # noqa: E402

RECIPE_DB = 0x129A5F0
ITEM_EXCHANGE_DB = 0x1299AF0
SLOTS = 8
MENUS = ["market", "upgrade"]  # record byte +9


def load_item_exchange(exe_path=itemdb.EXE):
    """The black market's Item exchange, [(item the player gets, item given, number got for one)]."""
    x = itemdb.Exe(exe_path)
    d = x.d
    h = x.off(ITEM_EXCHANGE_DB)
    n, rs, _, ro, so = struct.unpack_from("<5I", d, h)

    def cstr(o):
        return d[h + so + o:d.index(b"\0", h + so + o)].decode("ascii", "replace")
    out = []
    for i in range(n):
        _, gets, gives, _, amount = struct.unpack_from("<3I2H", d, h + ro + rs * i)
        out.append((cstr(gets), cstr(gives), amount))
    return out


def load_recipes(exe_path=itemdb.EXE):
    """[{name, menu, result, slots: [(item label, count, show count)] * 8}]; an unused slot
    (count 0, whatever label the game left in it) is ("", 0, 0)."""
    x = itemdb.Exe(exe_path)
    d = x.d
    h = x.off(RECIPE_DB)
    n, rs, _, ro, so = struct.unpack_from("<5I", d, h)
    pool = h + so

    def cstr(o):
        return d[pool + o:d.index(b"\0", pool + o)].decode("ascii", "replace")
    out = []
    for i in range(n):
        r = h + ro + rs * i
        name, result = struct.unpack_from("<2I", d, r)
        counts = struct.unpack_from("<8H", d, r + 0x0A)
        labels = struct.unpack_from("<8I", d, r + 0x1C)
        show = struct.unpack_from("<8H", d, r + 0x3C)
        out.append({
            "name": cstr(name),
            "menu": MENUS[d[r + 9] != 0],
            "result": cstr(result),
            "slots": [(cstr(labels[s]), counts[s], show[s]) if counts[s] else ("", 0, 0)
                      for s in range(SLOTS)],
        })
    return out
