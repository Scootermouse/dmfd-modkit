# The mod list: how the Mod Manager finds mods (and the tools)

The Mod Manager's **Browse** page, its **Get the modding tools** button (Build a mod page) and the
**Get these mods** button (when an online room needs mods you don't have) all read one file:
**`mods.json`**, the mod list. It names each mod, its versions, where to download each version,
and the size and SHA-256 checksum of each download. The Manager checks every download against the
list before anything reaches the game, so a damaged or swapped file is refused.

The format is described at the top of `manager/src/Browse.cs`. `tools/make_release.py` writes it.

## Where the Manager gets the list (since 0.11)

Every kit release attaches its `mods.json` to its GitHub release, next to the zips. GitHub serves
the newest release's copy at a fixed address:

`https://github.com/Scootermouse/dmfd-modkit/releases/latest/download/mods.json`

- The Manager (0.11 and later) fetches the list from there each time it opens the Browse page or
  Get the modding tools, and keeps a copy so the page still works offline.
- With no connection and no saved copy, it uses the `mods.json` that came with the kit (next to
  `DMFD Mod Manager.exe`).
- So new tools and mod versions reach everyone with the next release, without reinstalling the kit.
- A 0.10 or older Manager still reads only the list in its own kit. Set Settings › Mod list to the
  address above to give it the newest list too.

**Releasing:** `tools/make_release.py` writes `dist/mods.json` with links to that release's files
(`.../releases/download/v<version>/...`), their sizes and SHA-256. Attach it to the release with
the zips, under exactly that name, or the Manager falls back to an older list.

## Where this is going: a curated list

The plan is a single, curated list that changes between releases too:

- Mods by anyone can be added to it. A submission is checked automatically (it builds, its
  checksums match, no game files are inside) and reviewed by a person; code mods always get a
  person's approval, because a code mod runs inside the game like any program.
- Online rooms can then offer "Get these mods" for anything on the list.

None of this is in place yet: there is no submission process.

To test another list, set it in Settings › Mod list (a file or an `https://` address), or start
the Manager with `--mod-list <file or address>`.
