# Changelog

## 0.15 (2026-12-26): new mods, recipes and stage spawns, more mods work in any room

Online, with Rebalance switched on, everyone in a room needs Rebalance 0.21 (0.14 has 0.20; the
game says what differs when joining). Without it, 0.14 and 0.15 players can play together.

- **New mod: Screen Shake 0.1.** A slider that turns the screen shake down or off. Only you need it.
- **New mod: Stat Cap 0.1.** Your stats (STR, AGI, INT, VIT, LUC, PIE) can go up to 999 instead of
  300, counting equipment and buffs. Enemies keep the game's limit. Everyone in a room needs it.
- **New mod: Starter Weapon 0.1.** Choose which of their two weapon types a new Empress, Warrior,
  Witch or Bandit starts with. Only you need it.
- **Damage Meter 0.8:** counts poison, for whoever set it; one record per boss (hits after the
  killing blow no longer start a new one).
- **Rebalance 0.21: damage dealt by type.** The Classes tab has three more multipliers per class,
  Physical, Magic and Holy, on top of Damage dealt. Existing settings and presets work as before.
  In presets: `<class>_dealt_physical`, `<class>_dealt_magic`, `<class>_dealt_holy`. Online, with
  Rebalance switched on, everyone in a room needs Rebalance 0.21.
- **More mods work in any online room.** A data mod with only shop recipes, chest drops, texts, icons
  or recolors no longer has to match: other players don't need it.
- **Mod Manager:** each mod is marked VANILLA COMPATIBLE (play online with anyone; this was ANY ROOM)
  or MODDED ONLY (everyone in the room needs it).
- **Build mod: shop recipes** (`recipes.csv`): change, add and remove the black market's exchanges
  and the workshop's special upgrades; and the black market's **Item exchange**
  (`item_exchange.csv`). Example: `examples/RecipeExample`. Mods using them need the 0.15 loader.
- **Build mod: stage spawns** (`mod\stages`): enemies, chests and objects on each map, as sheets.
  **Export stages.bat** writes the game's own.

## 0.14 (2026-12-09): Damage Meter, Rebalance preset files, community mods

Online, with Rebalance switched on, everyone in a room needs Rebalance 0.20 (0.13 has 0.19; the
game says what differs when joining). Without it, 0.14 and 0.13 players can play together.

- **Rebalance 0.20: preset files.** The Balance tab's presets are now a drop-down that also lists
  preset files: any `.ini` in `mods\Rebalance\presets` (Open folder is next to the drop-down), and
  a `rebalance.ini` in the folder of any switched-on mod, so a mod can ship its own balance,
  per-class damage included. Picking one copies its Balance, Classes and Witch values in; changing
  any makes it Custom. Refresh looks for preset files again. How to write one:
  `mods\Rebalance\README.txt`. Online the host's numbers are sent as before, so other players
  don't need the file.
- **Build mod:** a mod's `mod\rebalance.ini` ships with it as a Rebalance preset.
- **Fix (Build mod): effects that have an equipment and a consumable version** (e.g.
  `RESIST_BAD_STATUS`) are now written as the right one for the item. An accessory used to get the
  consumable version, which crashed the game when its description was shown (inventory, shop
  Upgrade menu). Mods built with older tools that use such an effect: rebuild them.
- Build mod accepts an item's own sprite and palette values even when they point at DLC files
  (DLC Addon palettes, Dagger of Thieves).
- `all_items.csv` shows each effect's extra number (`effect1_extra`), documented in the guide.

- **New: Damage Meter 0.6 (prototype).** How much damage each party member has dealt, for the quest
  and for each boss fight: damage, share, damage per second, hits per attack and crit rate, plus a
  damage log. It reads the game's own battle Log, changes nothing in the game, and only you need
  it. It starts switched off: switch it on in the Mod Manager's Mods page.
  - Its window stays on screen and lets clicks through while the menu is closed. With the menu
    open (Insert) you can move and resize it and use its Options (opacity, text size, columns);
    Copy puts the table on the clipboard.
  - Not counted: poison, burn and other damage over time, which the game's Log doesn't list either.
- **Community mods:** mods by anyone can now be listed on the Mod Manager's Browse page. Modders
  send their mod's source (a pull request, the "Submit a mod" form on GitHub, or Discord); it's
  reviewed and built by the Mod Kit project, and players download that build. See
  [docs/submitting-mods.md](docs/submitting-mods.md). For now: data mods.
- **For code mod makers: menu API 4.** `addOverlay` lets a mod keep its own window on screen
  (drawn every frame, menu open or not), and `useText` adds characters the menu's font lacks
  (beyond Latin letters, e.g. Japanese player names) from Windows' fonts. See
  `codemods/common/dmfd_mod_api.h`. Mods using them need the 0.14 loader.
- "Install into the game folder" (the Mod Manager in an unzipped kit) also updates the Mod Manager
  and its mod list.

## 0.13 (2026-12-05): co-op beta, logs safe to share, Witch Dragon Surge

A beta for testing online play. Online, everyone in a room needs Rebalance 0.19 (0.12 players have
0.18; the game says what differs when joining).

- **New: Co-op Diagnostics 0.3 (beta).** Records how enemies and bosses stay in sync online:
  network messages per second by type, every change to a boss's HP and whether it came from a hit
  on your PC or a message from another player's, who controls each boss, and frame times. It
  changes nothing in the game and only you need it. In game: Insert → Co-op Diagnostics → Save
  report. A first two-player test found the boss's HP stayed equal on both PCs; this beta is to
  find where it doesn't (more players, worse connections, False God of the Abyss).
- **Logs are safe to share.** The loader's, the mods' and the Mod Manager's logs no longer hold
  folder paths, Windows user names, Steam account ids, other players' names or clock times (lines
  are stamped with the time since the game started). Each log says so near its top. The problem
  report cleans logs from older versions too, is numbered instead of dated, and its tooltip says
  what's taken out.
- **Rebalance 0.19:** the Witch tab gets **Dragon Surge** settings (DP taken when she starts it,
  how fast it drains, DP per spell during it) and **DP gain**. Online, the host's values are used.
- **Modders:** `items.csv` has a `level` column: the level needed to equip an item (0-255).
  `all_items.csv` lists each item's.
- Builds check the log cleaning against `tools/logscrub_cases.txt` and stop if it misses.

## 0.12 (2026-12-01): Quick Spells and Empress Piety Down online

For players. Online, everyone in a room needs the same versions of Rebalance and Empress Piety Down
(0.11 players have older ones; the game says what differs when joining).

- **Holy Up is now called Empress Piety Down (0.16).** Its folder, DLL and settings file keep the
  old name (`mods\HolyUp`), so updating replaces it and your settings stay.
  - **Works online:** in 0.14 every player's game rolled the Empress's stacks itself, so each
    player saw different stacks. Now only the game of the player who plays her rolls, and it tells
    the others through the game's own messages about enemies. Everyone uses the host's settings.
    Tested with two players: the stacks matched.
  - The menu shows stacks sent and heard from others; `mod.log` notes the first 40 of each.
  - How it works: [docs/empress-piety-down.md](docs/empress-piety-down.md).
- **Quick Spells 1.1 works online.** Only the caster's own game reads the chant buttons and the
  others get the finished spell, so auto-finish and hotkeys need nothing from other players
  (they don't need the mod). Tested with two players.
  - Fix: setting a hotkey to a numpad key sometimes saved it as a game button (`Pad37`); keys are
    now checked first.
- **Rebalance 0.18:**
  - **New Witch tab:** scale every Witch spell on its own by element (Plain, Fire, Ice, Thunder,
    Wind, Heal), type (Basic, Condense, Homing) and level, plus how much Heal and Regen heal and
    her familiar's attack. The Oracle's spells stay as they are. Online, the host's values are
    used.
  - **Unlocking the Oracle and Bandit from the start is now off by default** (Classes tab).
    Existing settings files keep what they say.
  - The solo / online box only shows on the Balance tab.

## 0.11 (2026-11-29): modder fixes and Effect Tweaks 0.4

For modders; players get no gameplay changes, and 0.11 players can play online with 0.10 players
(unless Effect Tweaks is switched on: see below).

- **The modding tools fix from 0.10.1** (below) is in this release's tools, and the Mod Manager's
  "Get the modding tools" now fetches them.
- **The Mod Manager reads the newest release's mod list** from GitHub (each release now attaches its
  `mods.json`), so new tools and mod versions show up on Browse and Get the modding tools without
  reinstalling the kit. Offline it uses the last list fetched, or the one that came with the kit.
- **American spelling, as the game uses:** color, gray, center, armor and so on, in the docs, tools
  and Mod Manager. The `items.csv` column is now `color`; `colour` still works, and so do mods
  built with older tools.
- **Effect Tweaks 0.4:**
  - **Breath shots** (0.3): `shot` lines in `effects.txt` move where the Empress's breath shots
    start, per pose and class, for a taller or shorter body.
  - **A mod can bring its own `effects.txt`:** put one in your `mod\` folder and Build mod ships it
    in your mod; Effect Tweaks reads every switched-on mod's, in load order, then its own.
  - Effect Tweaks is now marked "same online": it changes where effects and shots are, so everyone
    in a room needs the same Effect Tweaks and `effects.txt`.
- **Weapon elements:** `items.csv` has an `element` column (`none`, `wind`, `fire`, `poison`,
  `thunder`, `ice`) for physical weapons, and `all_items.csv` lists each weapon's. Mods that use it
  also work with the 0.10 loader.
- **`_timing.txt` can show any picture of the file** (`m<mesh>`), e.g. an unused animation's, so an
  animation can show more pictures than it was made with.
- Docs: the Bandit is "he" (three lines called him "her").

## 0.10.1 (2026-11-29): modding tools fix

- **Fix: the modding tools work without an unpacked game.exe.** List all items, Build mod and the
  other tools stopped with "game_unpacked.exe is missing" on every PC but the developer's. They now
  read the game's own `game.exe`: Steam's wrapper only scrambles its code, and the tables the tools
  read (items, drops, effect names) are the same in it.
- Only the modding tools changed (`DMFD-ModdingTools-0.10.1.zip`, on the 0.10 release); the player
  kit, the mod loader and the mods stay 0.10. Built from 0.10 plus this fix (branch `tools-0.10.1`).

## 0.10 (2026-11-25): custom weapons

Everything a custom weapon needs, worked out and checked in the game. A step-by-step guide:
docs/weapon-example.md.

- **Where a weapon sits on each frame:** `_offsets.txt` in a weapon's (or any) sprite folder moves
  pictures: one picture, a whole animation, or one key of it.
- **Weapons in step with a retimed body:** `follow <body folder>` in a weapon's `_timing.txt` applies
  the body's retiming to the weapon's own copy of each animation.
- **Whole new weapon shapes:** `_replace.txt` works in weapon folders too.
- **Reach:** a swing's attack boxes are on its slash effect in the class's effect file
  (`plN_ef00`), so `_hitboxes.txt` there sets how far it reaches. `_hitboxes.txt` also sets hurt
  boxes (`hurt`), several boxes at once, and a whole animation at once.
- **Finding animations:** `tools\anim_names.py` lists a sprite file's animations with their names
  and hashes; animations can be named by hash (`0x...`) in `_offsets.txt`, `_timing.txt` and
  `_hitboxes.txt`.
- **Extra classes get their own weapon and effect files** by name (`<class>_pl0_cw00`,
  `<class>_ef00`), so a new body can place weapons and change reach without changing the class it
  borrows from.
- **Effect Tweaks 0.2.2** (new code mod for modders, on the mod list): shift, delay, speed up, start
  later in or swap any effect, from `effects.txt`.
- **Fixed:** at the inn, paging between an extra class and the class it borrows from showed the old
  body under the new colors.
- The modding tools zip now includes the name lists the tools read (`anim_names.txt`, `names.txt`).

## 0.9 (2026-11-23): first public release

The first version shared publicly. Earlier versions were private test builds; their history is
summarised below.

- **Saves:** a slot that held an extra class when the game started could later be restored from an
  empty copy, giving an Empress with a blank name and level 0. The loader now starts that class as
  a new character instead, or leaves the slot as it is. The extra-class save file also keeps a
  character's data when a save is written before its contract is read (it could drop it), and
  stops reading a damaged file instead of misreading the rest.
- **Holy Up 0.14:** research logging removed; it now hooks only the Holy damage path.
- **Modding tools:** they come with their own Python (Mod Manager → Build a mod → Get the modding
  tools) and find the game through Steam (or `DMFD_GAME`, or `tools\game.txt`).
- New in the tools since the test builds: `new_class.py` (start a class mod in one step),
  `anim_viewer.py` (play every animation of a body), `build_mod.py --mod <folder>`, and per-body
  `_timing.txt`, `_hitboxes.txt`, `_tracks.txt` and `_replace.txt` (see docs/modding.md).
- Documentation: FORMAT.md brought up to date (animation editing, hit boxes, how each finding was
  checked); new docs/modding.md, docs/moves.md and docs/holy-up.md.
- Versions: the loader and the Mod Manager share the kit's version.

## Test builds (November 2026, not public)

- **0.8**: the mod loader runs separate code mods (Rebalance, Quick Spells, Skip Quit Confirmation)
  with one in-game menu; the Mod Manager (install, profiles, save backups, combining data mods
  without Python, a Browse page for a mod list); online rooms are matched by mods, and joining a
  room with different mods is stopped with a message saying what to install or disable.
- **0.5 – 0.7**: extra classes on pages of character select, at the inn and in the bar, each with
  its own pictures, name and saved characters (`SystemData.bin.classes`, keyed by class id).
- **0.2 – 0.4**: item, chest, icon, palette, sprite and screen-layout editing through Build mod.
- **0.1**: the data overlay (`DataMod`) and the first data tools.
