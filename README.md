# <img src="assets/rt_meshtool.png" width="48" alt=""> rt_meshtool

Converts Genshin Impact character mods (GIMI folders or `.zip`) into model files for the rt_genshin script.

<p align="center"><img src="assets/preview_shenhe.png" width="280" alt="Crimson Forest Shenhe"> <img src="assets/preview_aether.png" width="280" alt="Crimson Abyss Aether"><br>Crimson Forest Shenhe and Crimson Abyss Aether.</p>

## Download

From the [releases page](https://github.com/get2work/rt_meshtool/releases) (v0.1.2, Windows x64) — **separate files, not a zip; get the one you need**:

- `rt_meshtool.exe` — the window app. This is what most people want.
- `rt_meshtool_cli.exe` — the command line, for tests and developers.
- `SHA256SUMS.txt` — checksums for both.

Each is a single file and needs nothing installed. Unsigned: Windows SmartScreen may warn ("More info → Run anyway"); verify against `SHA256SUMS.txt`.

## Use

1. Put `rt_meshtool.exe` into your scripts folder (the one with `rt_genshin` in it) and run it; it finds the folder and Genshin by itself.
2. Drop a mod folder or `.zip` on the window, pick the options (each shows a picture), press Convert.
3. Models land in `rt_genshin\models`; the script's Models tab lists them.

**Restart:** picking another converted model in the Models tab needs no game restart, but it is not instant: it shows after the game has unloaded the character once, by a visit to the Serenitea Pot or a relog. Characters can stay in the party; sometimes it takes more than one trip. A model converted while the game is running needs one restart.

Supported game: **Genshin Impact 7.3 global (build 6B0FEFC5_15C6CBCD)**. Other versions are refused rather than guessed.

**Preview:** The larger Vermilion preview is brighter and responds more smoothly as you drag. Choose **Enlarge** under Model preview or **View** beside a converted model. Click **Back** or press **Esc** to return. Drag a 3D preview to rotate and tilt, or select **Auto-rotate**. Toggle **Pan** to move the picture instead. Use **-** and **+** to zoom (50–400%) and **Reset** to restore the view.

**Saved models:** New conversions can save 3D preview data in `preview.bin` in the model folder, so you can rotate the model without loading the mod. Older conversions may have only a front picture (drag to pan, zoom, or reset). Mesh Tool can show a compatible loaded mod with the saved choices but does not verify that it's the original. Convert the original again to add or replace missing or damaged preview data.

**Updates:** The window app checks at startup by default. Clear **Check for updates when the program starts** to cancel a pending check or update. Turn it back on to check immediately. The setting is saved in `rt_meshtool.cfg` in the scripts folder. Use `--no-update` to skip updates for one run.

Look under **Updates** for progress or errors. The app checks a newer official GitHub release against `SHA256SUMS.txt` and installs it automatically once idle. If checking, downloading or verification fails, keep using the current version. If the new app fails to start, Mesh Tool tries to restore the old one. If it reports that restoration failed, restore `rt_meshtool.exe.old` as `rt_meshtool.exe` before restarting.

If an older version missed the update because it could not follow a GitHub download redirect, download `rt_meshtool.exe` v0.1.2 manually from the [releases page](https://github.com/get2work/rt_meshtool/releases).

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
