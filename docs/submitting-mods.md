# Submitting a mod to the Mod Manager's list

Made a mod with the modding tools and want players to find it? Mods on the list show up on every
Mod Manager's **Browse** page, install in one click, and can be fetched automatically when an
online room needs them ("Get these mods").

**For now the list takes data mods**: mods made with **Build mod** (items, chests, text, sprites,
palettes, icons, extra classes, animation timing). Code mods (DLLs) aren't taken yet.

## How it works

We never pass on anyone's zip. Instead:

1. You send your mod's **source**: your `mod\` folder, the spreadsheets and pictures you edited.
2. We read what it changes and check it automatically.
3. We **build it ourselves** with Build mod, from that source, and try it in game.
4. We host **our build** on the Mod Kit's GitHub, and the Mod Manager checks every download
   against the size and checksum we list. So what players get is exactly what was reviewed.

## Before you send it

- **mod.ini** (in your `mod\` folder) needs:
  - `name`, `version` (a number, e.g. `1.0`), `author` (how you'd like to be credited) and a
    one-line `description` for the Browse page;
  - `folder`: your mod's folder name, letters, digits, `_` and `-` only, e.g. `WeaponRebalance`;
  - optionally `license` (e.g. `CC BY 4.0`, `MIT`), `tags` (e.g. `gameplay, items`), `homepage`
    (a page about your mod) and `changes` (what's new in this version).
- **Leave out** the files the tools make from your own copy of the game: `all_items.csv`,
  `all_effects.csv`, `all_drops.csv`, `all_recipes.csv`, `all_item_exchange.csv`, and the `sprites_original`, `stages_original`, `icons_original` and
  `palettes_original` folders. Everyone's tools make them.
- Only spreadsheets and text (`.csv`, `.txt`, `.ini`, `.md`) and pictures (`.png`) go in.
- Check it yourself with the modding tools: from the tools folder, run
  `tools\py.bat tools\community.py check <path to your mod folder>`. It lists anything that
  would stop the submission.

## Sending it

Pick whichever suits you. Both end the same way.

- **GitHub form:** on the [Issues page](https://github.com/Scootermouse/dmfd-modkit/issues/new/choose),
  choose **Submit a mod**, fill it in, and drag in a zip of your `mod\` folder. Needs a free
  GitHub account.
- **Pull request** (if you know git): add your `mod\` folder as `community/<YourFolder>/` in a
  fork and open a pull request with the **submit-a-mod** template
  (`?template=submit-a-mod.md`). GitHub checks it automatically. Change only your own folder.
- **Discord:** DM **scootermouse** on the *Dragon Marked for Discord* server with the zip.

We'll answer there with any questions. Once it's listed, it appears on Browse for everyone with a
Mod Manager 0.11 or newer, without waiting for a kit release.

**Updates:** send the new source the same way, with a higher `version`. Older versions stay
installable. **Removal:** ask, and we take it off the list. Players who installed it keep their
copy.

## Online

A mod with only recipes, chest drops, texts, icons and recolors works in any room: other players
don't need it. Any other data mod has to match, so everyone in the room needs the same version. Players
with it only meet other players who have it; the game says what to install when joining. Being
on the list means the Mod Manager can install it for them from the room's notice.

---

## For maintainers: reviewing and publishing

1. **Get the source into `community/<Folder>/`.** From a pull request, review it there; from the
   form or Discord, unzip the `mod\` folder there and commit it yourselves (a pull request of your
   own is fine). Never use a zip the modder built.
2. **Check:** `tools\py.bat tools\community.py check community\<Folder>` (GitHub runs the same on
   pull requests). Read the changes: the spreadsheets line by line; if it has pictures, look at them
   (the check says so).
3. **Build:** `tools\py.bat tools\community.py build community\<Folder>`. It runs Build mod on the
   source (needs the game on this PC), zips the package into `dist/community/<Folder>-<version>.zip`
   with fixed dates, and writes its entry (size, SHA-256, online fingerprint, URL) into
   `community/community.json`.
4. **Try it in game:** drop that zip on the Mod Manager, launch, and check what it changes.
5. **Publish:**
   - attach the zip to the **`community`** release on GitHub. That release is a **pre-release**
     so it never becomes "Latest" (the Manager reads the newest release's `mods.json`): when
     creating it, tick "Set as a pre-release" and leave "Set as the latest release" unticked;
   - commit `community/` (source + `community.json`) and push;
   - `tools\py.bat tools\community.py list` adds the community entries to `dist/mods.json` (keep
     it the latest release's copy: download it there first if this PC doesn't have it), then
     replace `mods.json` on the latest kit release with it. Every Manager sees the mod on its next
     Browse visit.
6. **Kit releases** keep them: `make_release.py` adds `community/community.json`'s entries to the
   new `mods.json`. Their zips stay on the `community` release, so their links don't change.
7. **Removing a mod:** delete its entry from `community/community.json`, run `list`, and replace
   `mods.json` on the latest release. Keep its zip on the release a while so nobody's download
   breaks halfway.
