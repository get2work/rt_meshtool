# <img src="assets/rt_meshtool.png" width="48" alt=""> rt_meshtool

Converts Genshin Impact character mods (GIMI folders or `.zip`) into model files for the rt_genshin script. Silver Palace support is limited to offline inspection and preview.

<p align="center"><img src="assets/preview_shenhe.png" width="280" alt="Crimson Forest Shenhe"> <img src="assets/preview_aether.png" width="280" alt="Crimson Abyss Aether"><br>Crimson Forest Shenhe and Crimson Abyss Aether.</p>

## Download

Download [Mesh Tool v0.1.7 for Windows x64](https://github.com/get2work/rt_meshtool/releases/tag/v0.1.7). The files are separate:

- `rt_meshtool.exe` — the standalone app. Most people only need this file.
- `rt_meshtool_cli.exe` — optional command-line tool for tests and developers.
- `SHA256SUMS.txt` — checksums for both.

Neither executable needs an installer. Both are unsigned, so Windows SmartScreen may warn. Verify your download against `SHA256SUMS.txt` before running it.

## Genshin Impact

1. Put `rt_meshtool.exe` into your scripts folder (the one with `rt_genshin` in it) and run it; it finds the folder and Genshin by itself.
2. Drop a mod folder or `.zip` on the window, then pick the options. For a single model, leave **Export wardrobe presets** unchecked if shown and press **Convert model** (or **Convert single model** if presets exist).
3. Models land in `rt_genshin\models`; the script's Models tab lists them.

**Wardrobe (Anastasya Layers v1.3 layout only):** Preview one look at a time, then convert it on its own or [export several presets](#optional-wardrobe-export). Manually select **Normal** or **Transformation** (Custom, Frostveil, Sapphire or Aurora), or **Swimming** (Frostveil or Sapphire). Then adjust the layers available for that outfit, such as skirt, gloves, stockings, shoes, accessories and ears.

Mesh Tool does not detect in-game outfit changes or reproduce live transitions, comparison with the original model, the mod HUD or hotkeys. Unsupported effects and attachments can make the result look different in game.

**Textures:** When draws in one range use different compatible textures, Mesh Tool bakes them into one atlas offline. If a filter needs pixel shader inputs unavailable offline, Mesh Tool warns and uses the mod author's `else` textures. Without an `else` branch, it keeps the previous textures.

**Restart:** picking another converted model in the Models tab needs no game restart, but it is not instant: it shows after the game has unloaded the character once, by a visit to the Serenitea Pot or a relog. Characters can stay in the party; sometimes it takes more than one trip. A model converted while the game is running needs one restart.

Supported Genshin build: **Genshin Impact 7.3 global (build 6B0FEFC5_15C6CBCD)**. Other versions are refused rather than guessed.

**Preview:** The larger Vermilion preview is brighter and responds more smoothly as you drag. Choose **Enlarge** under Model preview or **View** beside a converted model. Click **Back** or press **Esc** to return. Drag a 3D preview to rotate and tilt, or select **Auto-rotate**. Toggle **Pan** to move the picture instead. Use **-** and **+** to zoom (50–400%) and **Reset** to restore the view.

**Saved models:** New conversions can save 3D preview data in `preview.bin` in the model folder, so you can rotate the model without loading the mod. Older conversions may have only a front picture (drag to pan, zoom, or reset). Mesh Tool can show a compatible loaded mod with the saved choices but does not verify that it's the original. Convert the original again to add or replace missing or damaged preview data.

**Updates:** The stable Windows app (v0.1.2 or later) updates automatically if startup checks are enabled (the default). The command-line tool does not update itself. Clear **Check for updates when the program starts** to cancel a pending check or update. Turn it back on to check immediately. The setting is saved in `rt_meshtool.cfg` in the scripts folder. Use `--no-update` to skip updates for one run.

Look under **Updates** for progress or errors. The app checks a newer official GitHub release against `SHA256SUMS.txt` and installs it automatically once idle. If checking, downloading or verification fails, keep using the current version. If the new app fails to start, Mesh Tool tries to restore the old one. If it reports that restoration failed, restore `rt_meshtool.exe.old` as `rt_meshtool.exe` before restarting.

If an older version missed the update because it could not follow a GitHub download redirect, download `rt_meshtool.exe` manually from the [releases page](https://github.com/get2work/rt_meshtool/releases).

### Editing an existing look

Mesh Tool edits mod choices, not compiled geometry. You need the original mod to preview changes or export. Mesh Tool does not save its path.

In **Converted models**, each verified published wardrobe appears as one group listing each preset model once. You can view groups without the source mod, but changing a look requires a compatible source.

**Standalone Genshin model:** Choose **Edit** beside the model. If the matching source isn't already open, select the original `.zip` or folder. Mesh Tool restores applicable saved variants by exact name. Hidden choices that older conversions didn't record use their defaults. Choose **Apply changes** and confirm with **Replace**, or enter a new name before applying to keep both models.

**Wardrobe preset:** Choose **Edit** for the group to open the preset manager. Open the original mod if prompted. If there's no saved draft, Mesh Tool restores the set from the matching published catalog and model manifests. Choose **Edit** on a preset to load its selections. Choose **Apply changes** to keep its ID and context assignments, or **Cancel** to leave the preset unchanged. To publish, choose **Review & export**, then **Publish wardrobe**.

### Optional wardrobe export

For Anastasya Layers v1.3, the model preview stays above the layer tabs. Mesh Tool prioritizes the main view while thumbnails load for smoother rotation. Select a tab to see its choices in a horizontal row of thumbnails. Enable **Export wardrobe presets** to prepare several looks for one character and outfit instead of converting a single snapshot.

1. Choose an outfit and layers, name the look and choose **Add preset**. Check the thumbnail to confirm the look.
2. Assign the preset to one or more contexts and choose a default for each under **Defaults by context**. The source look does not determine where you can use it. For example, assign the same preset to **Normal** and **Combat**. It keeps its ID when renamed or reassigned, and Mesh Tool converts the shared model only once.
3. Check **Export** on each preset to include. Deselecting a preset leaves its assignments in the draft. Remove an assignment to take the preset out of just that context.
4. Optional: choose **Save draft** to keep your changes locally without publishing. Opening a legacy draft does not rewrite it; saving it explicitly migrates it.
5. **Review & export** automatically stages and verifies the selected presets. Check omitted presets and the proposed library size, including the host block (**1 GiB** maximum). Expand **Warnings** for details (collapsed by default). To change the selection, choose **Back to editing**. This discards only the temporary export, not your edits or published models.
6. **Publish wardrobe** completes conversion and updates the library. No separate conversion step is needed. Mesh Tool asks for extra confirmation only when removing previously published models no longer needed by this wardrobe. Other wardrobes and ordinary models are left alone.

Changes take effect only on character reload. The restart rules above still apply. Contexts do not guarantee automatic in-game transitions.

| Editor context | Catalog ID |
| --- | --- |
| Normal | `everyday` |
| Combat | `combat` |
| Swimming | `swimming` (`return_delay_ms: 5000`) |
| Transformation | `honor` (shown with **Blessing of Honor** only when supported) |

Model manifests remain format 3. `_live/library.json` and the optional UTF-8 catalog `_live/wardrobes.json` remain format 1. The catalog applies only when `library_sha256` matches the published library block's SHA-256. It contains no local drafts. Limits: **256 KiB** per catalog, **64 wardrobes** and **64 custom presets per wardrobe**. `@original` denotes the original appearance and does not count as a custom preset.

## Silver Palace (offline only)

Mesh Tool can inspect mods and preview supported outfits offline. **Conversion, packaging, library rebuilds and mounting are disabled.** The installation (`GAME`) is read-only. Commands return JSON on standard output.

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
