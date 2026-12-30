# <img src="assets/rt_meshtool.png" width="48" alt=""> rt_meshtool

Converts Genshin Impact character mods (GIMI folders or `.zip`) into model files for the rt_genshin script. Silver Palace support is limited to offline inspection and preview.

<p align="center"><img src="assets/preview_shenhe.png" width="280" alt="Crimson Forest Shenhe"> <img src="assets/preview_aether.png" width="280" alt="Crimson Abyss Aether"><br>Crimson Forest Shenhe and Crimson Abyss Aether.</p>

## Download

For **v0.1.3**, [build from source](#build-from-source). For prebuilt Windows x64 versions, check the [releases page](https://github.com/get2work/rt_meshtool/releases). Download files separately:

- `rt_meshtool.exe` — the window app. This is what most people want.
- `rt_meshtool_cli.exe` — the command line, for tests and developers.
- `SHA256SUMS.txt` — checksums for both.

Each is a single file and needs nothing installed. Unsigned: Windows SmartScreen may warn ("More info → Run anyway"); verify against `SHA256SUMS.txt`.

## Genshin Impact

1. Put `rt_meshtool.exe` into your scripts folder (the one with `rt_genshin` in it) and run it; it finds the folder and Genshin by itself.
2. Drop a mod folder or `.zip` on the window, pick the options (each shows a picture), press Convert.
3. Models land in `rt_genshin\models`; the script's Models tab lists them.

**Wardrobe (Anastasya Layers v1.3 layout only):** Preview or convert one offline snapshot at a time. Manually select **Everyday** or **Honor** (Custom, Frostveil, Sapphire or Aurora), or **Swim** (Frostveil or Sapphire). Then adjust the layers available for that outfit, such as skirt, gloves, stockings, shoes, accessories and ears.

Mesh Tool does not detect in-game outfit changes or reproduce live transitions, comparison with the original model, the mod HUD or hotkeys. Unsupported effects and attachments can make the result look different in game.

**Textures:** When draws in one range use different compatible textures, Mesh Tool bakes them into one atlas offline. If a filter needs pixel shader inputs unavailable offline, Mesh Tool warns and uses the mod author's `else` textures. Without an `else` branch, it keeps the previous textures.

**Restart:** picking another converted model in the Models tab needs no game restart, but it is not instant: it shows after the game has unloaded the character once, by a visit to the Serenitea Pot or a relog. Characters can stay in the party; sometimes it takes more than one trip. A model converted while the game is running needs one restart.

Supported Genshin build: **Genshin Impact 7.3 global (build 6B0FEFC5_15C6CBCD)**. Other versions are refused rather than guessed.

**Preview:** The larger Vermilion preview is brighter and responds more smoothly as you drag. Choose **Enlarge** under Model preview or **View** beside a converted model. Click **Back** or press **Esc** to return. Drag a 3D preview to rotate and tilt, or select **Auto-rotate**. Toggle **Pan** to move the picture instead. Use **-** and **+** to zoom (50–400%) and **Reset** to restore the view.

**Saved models:** New conversions can save 3D preview data in `preview.bin` in the model folder, so you can rotate the model without loading the mod. Older conversions may have only a front picture (drag to pan, zoom, or reset). Mesh Tool can show a compatible loaded mod with the saved choices but does not verify that it's the original. Convert the original again to add or replace missing or damaged preview data.

**Updates:** The window app checks at startup by default. Clear **Check for updates when the program starts** to cancel a pending check or update. Turn it back on to check immediately. The setting is saved in `rt_meshtool.cfg` in the scripts folder. Use `--no-update` to skip updates for one run.

Look under **Updates** for progress or errors. The app checks a newer official GitHub release against `SHA256SUMS.txt` and installs it automatically once idle. If checking, downloading or verification fails, keep using the current version. If the new app fails to start, Mesh Tool tries to restore the old one. If it reports that restoration failed, restore `rt_meshtool.exe.old` as `rt_meshtool.exe` before restarting.

If an older version missed the update because it could not follow a GitHub download redirect, download `rt_meshtool.exe` manually from the [releases page](https://github.com/get2work/rt_meshtool/releases).

## Silver Palace (v0.1.3, offline only)

Use a source build for inspection and preview. **Conversion, packaging, library rebuilds and mounting are disabled.** The installation (`GAME`) is read-only. Commands return JSON on standard output.

```text
rt_meshtool_cli inspect MOD --game GAME [--scripts SCRIPTS]
rt_meshtool_cli preview MOD --game GAME --scripts SCRIPTS [--out FOLDER] [--size PIXELS]
```

- **Loose meshes:** Select one hero and one outfit in a local folder, `.zip` or single `.glb`, `.fbx` or `.uasset`. Supported subsets include self-contained GLB 2.0 triangles, ASCII or binary 7.x FBX geometry and UE 5.4 Zen skeletal mesh metadata (`.uasset`, also `.zen` inside folders or ZIPs).
- **Packaged mods:** Select a folder or `.zip` containing one unencrypted, unsigned v7 `.utoc` alongside its matching `.ucas` and optional same-stem `.pak`. An extensionless `README` is allowed. Do not mix in loose meshes. For multiple outfits of one hero, use the **Outfit** dropdown to switch previews.
- **Parts:** Use `Hero/<Hero>/<Variant>/SK_<Hero><Variant>_C_<Part><NN>` with a two-digit number, e.g. `Hero/Ada/Default/SK_AdaDefault_C_Body01.glb`. `U` can replace `C`, and `Weapon` can replace the numbered part. A single GLB or FBX can have any name. Names alone do not confirm a match.
- **Inspection:** In each `parts` entry, `matched` means one installed mesh matched the export name and any supplied package path, not that the rigs agree. `bones` and `target_bones` count source and installed bones respectively. `material_slots` lists source slots. A same-stem GLB or FBX takes precedence over cooked data for source bones and slots.
- **Rig:** `rig_match: compatible` means the full bone names (case-insensitive) and parent links agree regardless of order. It does not verify bind poses, skin weights or mount compatibility. `incompatible` indicates a hierarchy, skeleton reference or package path conflict. `unknown` means insufficient or ambiguous evidence, not a mismatch.
- **Preview:** Only supported inline LOD0 geometry draws from cooked meshes. External bulk data is metadata-only. A same-folder GLB or FBX with the same stem takes precedence for preview. If a piece is unsupported or cannot be drawn, Mesh Tool warns that the outfit preview is partial. A picture does not verify materials, rigging or skin weights.
- **Output:** Point `--scripts` at the folder containing `rt_sp`, outside the installation. ZIPs require it even for inspection; temporary files go under `rt_sp/models`. CLI preview writes `default.png` for one outfit or numbered files (`0.png`, `1.png`, ...) for multiple outfits in `rt_sp/models/_preview/` (256 px; `--size` accepts 16–1024). Use `--out` to choose another direct child of `rt_sp/models`. The destination must be new or empty and not reserved. `--unpack` is Genshin-only.

**Identity:** Genshin manifests use format 3 and `index_sha256`. Silver Palace uses format 4 with `game.id` and `build_fingerprint`. `inspect` reports `game_id: silver_palace` and the first 40 hex digits of SHA-256 over the uppercase PE `TIMESTAMP_CHECKSUM` string. Preview does not create a manifest.

**Optional archive keys:** For encrypted references, set `RT_MESHTOOL_SP_KEYS` to the absolute path of your own local UTF-8 file, not a key. Use one `GUID|KEY` or `filename|GUID|KEY` per line (filename only, no path). Use 64 hex digits for the key (optional `0x` prefix). Enter the GUID as 32 raw hex digits in on-disk byte order or as a UE `FGuid` in `8-8-8-8` or `8-4-4-4-12` hex groups. Keep this file private.

Only exact GUIDs match. For a nonzero GUID the filename is ignored. For an all-zero GUID, priority is exact filename, then the same-stem `.pak` alias for a `.utoc`, then an unnamed default (names are case-insensitive). Conflicting keys at the highest matching priority are rejected.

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
