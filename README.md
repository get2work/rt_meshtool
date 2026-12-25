# <img src="assets/rt_meshtool.png" width="48" alt=""> rt_meshtool

Converts Genshin Impact character mods (GIMI folders or `.zip`) into model files for the rt_genshin script.

<p align="center"><img src="assets/preview_shenhe.png" width="280" alt="Converted model preview"> <img src="assets/preview_beach.png" width="280" alt="Converted model preview"></p>

## Download

From the [releases page](https://github.com/get2work/rt_meshtool/releases) (v0.1.0) — **separate files, not a zip; get the one you need**:

- `rt_meshtool.exe` — the window app. This is what most people want.
- `rt_meshtool_cli.exe` — the command line, for tests and developers.
- `SHA256SUMS.txt` — checksums for both.

Each is a single file and needs nothing installed. Unsigned: Windows SmartScreen may warn ("More info → Run anyway"); verify against `SHA256SUMS.txt`.

## Use

1. Put `rt_meshtool.exe` into your scripts folder (the one with `rt_genshin` in it) and run it; it finds the folder and Genshin by itself.
2. Drop a mod folder or `.zip` on the window, pick the options (each shows a picture), press Convert.
3. Models land in `rt_genshin\models`; the script's Models tab lists them.

**Restart:** switching between already-converted models in the Models tab is instant — no game restart. A newly converted model needs one game restart to appear: the game reads the model library at startup, and the converter window says when a restart is needed.

Supported game: **Genshin Impact 7.3 global (build 6B0FEFC5_15C6CBCD)**. Other versions are refused rather than guessed.

The window app updates itself from the official GitHub releases, verifying the download against `SHA256SUMS.txt`; turn it off with `--no-update` or the checkbox in the window.

## Build from source

Windows 10/11 x64, Visual Studio 2026 ("Desktop development with C++" and vcpkg), in a Developer PowerShell:

```
git clone --recurse-submodules https://github.com/get2work/rt_meshtool
cd rt_meshtool
cmake --preset release
cmake --build --preset release
ctest --preset release
```

The program is then `build\bin\Release\rt_meshtool.exe`. For the command line, tests and the demo see `rt_meshtool_cli --help`, `tests/` and `src/demo`; the model format is described in `src/core/manifest.h`.

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE). Work of others: [THIRD_PARTY.md](THIRD_PARTY.md). Not affiliated with HoYoverse. Mods are not included; convert your own.
