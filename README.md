# <img src="assets/rt_meshtool.png" width="48" alt=""> rt_meshtool

A Windows program that converts Genshin Impact character mods into model files.

**This is an early version.** It reads mods for GIMI: a folder with an `.ini`, or a `.zip`. It finds out by itself which character a mod is for, so there is no list of characters to wait for.

What it carries:

- the shape, its bones and weights, also of several meshes in one mod,
- the diffuse textures, the light maps and the normal maps, up to 2048 x 2048, and the diffuse texture of the face,
- the choices of a mod, like a jacket that can be off. They are made once, before converting.

What it leaves out and says so: changes of the shape while the game runs, the light map and the shadows of the face, shaders of the mod, and new meshes for parts with expressions. `.7z` and `.rar` have to be extracted first.

Put `rt_meshtool.exe` into your scripts folder, the one with `rt_genshin` in it. Then it finds the folder by itself. From any other place it asks for the folder at each start. Drop a mod on the window, choose its options and press Convert.

The program writes only inside that folder. Its only setting is the update checkbox, kept in `rt_meshtool.cfg` there. From the registry it only reads where Genshin is installed.

After every conversion and removal it also writes the one library the script opens: `rt_genshin\models\_live\<name>.blk`, which holds the game's own host block first and then every converted model whole, and `library.json` beside it, written last. `<name>` is the first eight hex digits of the library's SHA-256. While the game is running the old library is kept and the new one is used after the next start, and the window says so; old libraries are deleted only while the game is not running. A model whose `model.blk` does not match its manifest is left out with a note. The library is kept under 1 GB.

Not affiliated with HoYoverse.

## Download

The newest release is on the [releases page](https://github.com/get2work/rt_meshtool/releases) (v0.1.0). The downloads are **separate files, not a zip — get the one you need**:

- `rt_meshtool.exe` — the window. This is what most people want. Put it into your scripts folder, the one with `rt_genshin` in it.
- `rt_meshtool_cli.exe` — the command line, for tests and developers (see [Command line](#command-line)).
- `SHA256SUMS.txt` — checksums for both.

Each is a single file and needs nothing installed.

Built and tested for **Genshin Impact 7.3.0 (Global)**. It reads the installed game's own files to recognise the character and to build the library, so a new game version may need a new release of this app.

## Updates

The window app checks for a newer release once at its start, over HTTPS from the official GitHub releases. It downloads the new `rt_meshtool.exe` only when the release is strictly newer, verifies its SHA-256 against the release's `SHA256SUMS.txt`, and only then replaces itself — keeping the same name and place, so shortcuts keep working — and starts again. The old file is removed at the next start. Without a connection, or when anything does not match, it stays as it is and says nothing. The command line and the demo do not update themselves.

To turn it off: start with `--no-update`, or untick "Check for updates when the program starts" in the window. The checkbox is kept in `rt_meshtool.cfg` in the scripts folder.

## Build from source

You need Windows 10 or 11 (64-bit), Git, and Visual Studio 2026 with

- the workload "Desktop development with C++",
- the component "vcpkg package manager".

CMake 4.2 or newer comes with Visual Studio. In a "Developer PowerShell for VS":

```
git clone --recurse-submodules https://github.com/get2work/rt_meshtool
cd rt_meshtool
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The program is then `build\bin\Release\rt_meshtool.exe`. It is one file and needs nothing installed. For a debug build write `debug` instead of `release`. The first run downloads one small package, `directx-headers`.

## Visual Studio

Either way works:

- **Open the folder:** File > Open > Folder, choose `rt_meshtool`, then pick Debug or Release at the top.
- **Open the solution:** run `cmake --preset debug` once, then open `build\rt_meshtool.slnx`. It holds Debug and Release. New files below `src/core`, `src/system` and `tests` are found by themselves, others are added in the `CMakeLists.txt` files. The solution is generated again.

F5 starts the window.

## Demo

`build\bin\Release\rt_meshtool_demo.exe` is the same window with a converter that only pretends, and with a switch that shows every state, also those that are hard to get, like a full disk. It invents its files in a folder `demo` beside itself. `rt_meshtool.exe` contains nothing of it, and it is no part of a release.

```
rt_meshtool_demo --state "disk full" --scale 1.5
```

## Folders

| Folder | Content |
|---|---|
| `src/core` | the converter. No window, no registry, no global state. `convert.h` is what the window and the command line share |
| `src/core/game`, `src/core/unity` | the files of the game: its index, blocks, bundles, meshes and textures |
| `src/core/mod`, `src/core/image` | the files of a mod, and pictures: BC7, smaller levels, the card in the list |
| `src/core/build` | puts the two together: which character it is, the new bundles, the finished model |
| `src/system` | folders and files of the PC, and `.zip` |
| `src/session` | what the program does, without the window: its state, the worker thread and all texts that depend on a state |
| `src/app` | the window, `rt_meshtool.exe` |
| `src/demo` | the pretended converter and the states, `rt_meshtool_demo.exe` |
| `src/cli` | the command line, `rt_meshtool_cli.exe`, for tests and developers |
| `tests` | run by `ctest` |
| `tools` | `guard.ps1`, see below |
| `assets` | the icon |
| `external/flashgui` | the library that draws the window, a Git submodule |
| `external/miniz` | reads `.zip`, a copy of release 3.1.2 |

To work on FlashGUI at the same time, use your own copy of it. The path counts from this folder, and PowerShell needs the quotes:

```
cmake --preset debug "-DFLASHGUI_DIR=../flashgui"
```

Nothing is written into that copy. CMake remembers the choice, `"-DFLASHGUI_DIR=external/flashgui"` goes back.

What a converted model consists of is described in `src/core/manifest.h`.

## Command line

```
rt_meshtool_cli inspect MOD --game FOLDER
rt_meshtool_cli convert MOD --game FOLDER --out FOLDER --name "My model" --option 0 --option 1
rt_meshtool_cli preview MOD --game FOLDER --out FOLDER --size 256
rt_meshtool_cli library --scripts FOLDER --game FOLDER
```

The answer is JSON. `--help` tells the rest. `preview` writes a picture for each combination of options (64 at most) and how long each took.
The options count only those that `inspect` lists: a choice that changes nothing to see is not offered.
`library` rebuilds the one file the script opens from the models in `--scripts` (the folder with `rt_genshin` in it); its answer says whether a new library was written and whether a restart of the game is needed.

What the mod loader takes without a word is converted too, with a note in `problems` (`"blocks": false`): textures of other sizes or another colour
format, draw counts larger than the buffers, vertices without weights, commands that do not change the shape, meshes of another character.
Each problem has a `text` for the user.

## Tests

`ctest` makes all its data by code. Tests with the installed game and real mods run only when these are set, else the output says that they were skipped:

| Variable | Folder |
|---|---|
| `RT_MESHTOOL_GAME` | that of `GenshinImpact.exe`, it is only read |
| `RT_MESHTOOL_MODS` | one folder for each mod in it, only read |
| `RT_MESHTOOL_VECTORS` | hashes that another converter wrote for the same mods, `<name of the mod's folder>.json` |

## Before you commit

No game files, no mods and no private paths may get into this repository. `tools/guard.ps1` checks that. Let Git run it before each commit:

```
git config core.hooksPath .githooks
```

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE). Work of others: [THIRD_PARTY.md](THIRD_PARTY.md).
