Rebalance 0.21 for Dragon Marked for Death
==========================================

What it is
----------
Multipliers for damage taken and dealt, enemy and boss HP, EXP, gold and rare drops; damage per
class, also by type (physical, magic, Holy); every Witch spell on its own, her familiar, Regen, Dragon Surge and DP gain. Open the
in-game menu (Insert) and use the Balance, Classes and Witch tabs. Settings are saved in
mods\Rebalance\dmfd_mod.ini and apply while the game runs.

Online, combat values come from the host, and only when everyone in the room has Rebalance
(otherwise combat is vanilla). EXP, gold and drops are always your own.

Presets
-------
The Preset drop-down in the Balance tab lists Vanilla, Light, Easy and Story, then any preset
files, then Custom (your own values).

Preset files are found in two places:
  - mods\Rebalance\presets\*.ini (your own, or ones people share; Open folder, next to the
    drop-down, opens it)
  - rebalance.ini in the folder of any switched-on mod, data or code mod. This is how a mod
    ships its own balance, for example per-class damage to go with an item rework.

Picking a preset file copies all its values in: Balance, Classes and Witch. Changing any of them
afterwards turns it into Custom, keeping the rest. Going from a preset file to a built-in preset
sets Classes and Witch back to x1.00. If a preset file goes away (its mod is switched off or
removed), Rebalance carries on with its last values as Custom, and says so in its log.

Online the host's numbers are sent, so other players don't need the preset file.

Writing a preset file
---------------------
A preset file uses the same sections and keys as dmfd_mod.ini, plus [preset] name=. Without a
name it's called after the mod (its mod.ini name=) or the file. Any key it leaves out keeps the
game's own value (1.0, or 0 DP for surge_start). Values that aren't numbers from 0 to 100, and
keys Rebalance doesn't know, are ignored and listed in mods\Rebalance\mod.log.

  [preset]
  name=Item Rework

  ; Balance tab: solo = you alone in the quest, coop = with others
  [solo]
  damage_taken=0.9
  exp=1.25
  [coop]
  damage_taken=0.9

  ; Classes tab: <class>_dealt / <class>_taken, and on top of <class>_dealt:
  ; <class>_dealt_physical / <class>_dealt_magic / <class>_dealt_holy (0.21 or newer)
  ; class = empress, warrior, shinobi, witch, oracle, bandit
  [classes]
  witch_dealt=1.4
  warrior_taken=0.8
  empress_dealt=0.8
  empress_dealt_holy=1.25     ; 0.8 x 1.25: her Holy damage stays as it was

  ; Witch tab: <spell>_<type>_<level>, familiar, regen, surge_start, surge_drain,
  ; surge_cast, dp_gain. spell = plain, fire, ice, thunder, wind, heal;
  ; type = basic, condense, homing; level = lv1, lv2, lv3
  [witch]
  thunder_homing_lv2=1.5
  surge_drain=0.8

The game decides a hit's type: weapon attacks are physical, unless the weapon deals magical
damage (MAGIC_WEAPON); spells are magic. Hits with fixed damage have no type and only use
<class>_dealt. For the Witch, her Witch tab values multiply on top.

Balance keys: damage_taken, damage_dealt, enemy_hp, boss_hp, exp, gold, rare_drops.
Preset files are read when the game starts. After switching a mod on or off, or editing a
preset file, press Refresh next to the Preset drop-down.
