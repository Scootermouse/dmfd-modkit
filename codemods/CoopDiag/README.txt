Co-op Diagnostics 0.3 (beta) for Dragon Marked for Death
=========================================================

What it is
----------
A mod that watches how enemies and bosses stay in sync when you play online, so co-op problems
(a boss's HP being different for each player, bosses snapping back into place, stutters) can be
measured instead of guessed at. It changes nothing in the game: it only reads and writes a log.
It's fine if only you run it, and it works next to every other mod in the kit.

What you need
-------------
The DMFD Mod Manager (mod kit 0.9 or newer) already installed.

Installing
----------
Drag CoopDiag-0.3.zip onto the Mod Manager's window, or unzip it so that the game folder has
mods\CoopDiag\CoopDiag.dll and mods\CoopDiag\mod.ini.

Using it
--------
1. Play online as you normally do. Boss fights are the most useful, especially if a boss's HP
   looked different for you and your partner.
2. If something goes wrong, open the in-game menu (Insert), pick Co-op Diagnostics, and press
   Save report. Do it soon after the problem, before closing the game.
3. Post two files from the game folder's mods\CoopDiag folder: the newest "report N.txt" and
   mod.log, with a line saying what happened (which boss, who was host). Take mod.log before you
   start the game again: it's written new each time.
   If both players run the mod, both players' files together are the most useful.

With mod kit 0.13 or newer you can post the Mod Manager's "Report a problem" zip instead: it holds
these files too, and no log in it has folder paths, names or clock times. With kit 0.12 and older,
post only the two files above: that version's report can contain folder paths, player names and
clock times.

The menu page also shows live numbers: messages per second, frame times, and each boss's HP and
which player's game is running it.

What it records
---------------
- Network messages per second by type (for example "EmDamageInfo"), and how many were out of date.
- For bosses: each HP change and where it came from (a hit worked out on your PC, or a hit
  another player's game sent), which player's game is running the boss, and the HP the boss
  still showed if another player's game said it died.
- For ordinary enemies: the same, as totals.
- Enemies and bosses are told apart by a short code that means nothing outside the fight.
- Frame times: average, worst, and how many frames took over 50, 100 and 250 ms.

What it never records
---------------------
These two files hold no player names, no Steam ids, no folder paths on your PC, and no clock
times or dates. Log lines are stamped with the time since the game started ("+0:12:34"). Both
are plain text: open mods\CoopDiag\mod.log or report 1.txt in Notepad to see exactly what you would share.

Turning it off
--------------
Untick it in the Mod Manager. It doesn't touch your save.
