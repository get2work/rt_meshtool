# <img src="assets/rt_meshtool.png" width="48" alt=""> rt_meshtool

Converts Genshin Impact character mods (GIMI folders, `.zip`, `.7z` or `.rar`) into model files for the rt_genshin script. For Silver Palace, preview mods, convert a rigged `.glb` or add a finished set. **The game does not load added models yet.**

<p align="center"><img src="assets/preview_shenhe.png" width="280" alt="Crimson Forest Shenhe"> <img src="assets/preview_aether.png" width="280" alt="Crimson Abyss Aether"><br>Crimson Forest Shenhe and Crimson Abyss Aether.</p>

## Download

Download [Mesh Tool v0.1.8 for Windows x64](https://github.com/get2work/rt_meshtool/releases/tag/v0.1.8). The files are separate:

- `rt_meshtool.exe` — the standalone app. Most people only need this file.
- `rt_meshtool_cli.exe` — optional command-line tool for tests and developers.
- `SHA256SUMS.txt` — checksums for both.

Neither executable needs an installer. Both are unsigned, so Windows SmartScreen may warn. Verify your download against `SHA256SUMS.txt` before running it.

## Studio

Choose the game at the top. If Studio does not find your installation, browse for it under **Game**. Once the game is selected, choosing a valid **Scripts folder** opens the **Library** automatically. To change folders later, open **Settings** from the gear menu.

Drop a mod anywhere, use **Browse** in an empty library or choose **+ Add model**. For a folder, the gear menu also offers **Open mod folder...** Select a card to preview a saved model. In a narrow window, open **Library** first. **Find a model** searches names, characters and outfits.

### Preview controls

- Left-drag sideways to turn a 3D model or vertically to orbit up and down. Vertical dragging is reversed in v0.1.8. Right-drag to pan. With the preview focused, use the arrow keys to turn and **Shift + arrows** to pan. Tick **Auto-rotate** to let the model turn on its own.
- Zoom with the wheel or **−** and **+** (50–400%). **Reset view** restores the starting angle, position and zoom without changing the outfit. A still picture can pan and zoom but cannot turn.
- Use the **Enlarge** icon in the corner of the preview. Choose **Back** or press **Esc** to return.
- **Pose** appears only in the live Direct3D 11 (DX11) preview when the source rig has usable weights for both arms. Choose **Original**, **Relaxed arms** or **Arms out** to inspect the clothing. These are preview adjustments, not built-in game poses or animations. They do not change the model, saved `preview.bin`, cards, command-line output or game. A saved preview alone has no pose controls.

Studio uses Direct3D 11 (DX11) for live and saved 3D previews. If GPU preview is unavailable, Studio shows a notice and switches to the CPU. Cards and command-line previews also use the CPU.

### Settings

Open **Settings** from the gear menu. Under **UI size**, choose 80%, 90%, 100%, 110% or 125%. The controls resize immediately without changing model zoom.

When Studio recognises the scripts folder, it saves `rt_meshtool_studio.json` there on exit. This remembers the window and UI sizes, last game and, when available, the last library model and its camera (including auto-rotation). Keep this local file private: it can contain the character and model folder names. It is not a wardrobe draft.

## Genshin Impact

1. Run `rt_meshtool.exe` from the scripts folder containing `rt_genshin` for automatic folder detection, or choose that folder in Studio. Select **Genshin Impact / Global** or **Genshin Impact / China** to match your installation.
2. Drop a mod folder, `.zip`, `.7z` or `.rar` on the window. Pick the options, enter a name and choose **Convert** to save the current look.
3. Models land in `rt_genshin\models`; the script's Models tab lists them.

**Studio wardrobe editor (Anastasya Layers v1.3 layout only):**

1. Start with **Normal**, the only required state. Use **+ Add state** above the figure to show or hide **Combat**, **Swimming** or, for supported characters, **Transformation**. Select a tab to edit its look. Hiding a state keeps its edits in this session; it does not change preset assignments.
2. Choose a **Version** card on the right: Custom, Frostveil, Sapphire or Aurora. Swimming offers only Frostveil and Sapphire. In an optional state, **Copy Normal** copies the matching version and compatible parts **once**. The two looks remain independent. For Swimming, set Normal to Frostveil or Sapphire first.
3. Select a part on the left, then a picture on the right. Custom and Sapphire share the **Top** and **Bottom** categories, but each version keeps its own choices. **Skirt** is separate. Selecting a part marked **Requires** switches to the indicated version.
4. Press **Hold to see original** to compare with the state's starting look, not the game's unmodified character. **Undo** reverses an edit; **Reset to default** resets the look. **Convert** saves only the current look. To keep several, [save wardrobe presets](#optional-wardrobe-export).

These tabs are for editing, not live game controls. Mesh Tool does not detect in-game outfit changes or reproduce live transitions, the mod HUD or hotkeys. Unsupported effects and attachments can make the preview differ from what Genshin shows.

**Textures:** Live and saved DX11 previews can show higher-resolution colour textures. Conversion also keeps more detail from compatible BC7 textures, including non-power-of-two sizes (NPOT) and some shared texture atlases. This requires a complete set of mip levels and enough space. Other textures may still be scaled down. **Reconvert older models from the original mod** or republish the wardrobe to update both the converted textures and the saved preview.

When draws in one range use different compatible textures, Mesh Tool combines them in an atlas. If a filter needs pixel shader inputs unavailable offline, Mesh Tool warns and uses the mod author's `else` textures. Without an `else` branch, it keeps the previous textures.

**Restart:** picking another converted model in the Models tab needs no game restart, but it is not instant: it shows after the game has unloaded the character once, by a visit to the Serenitea Pot or a relog. Characters can stay in the party; sometimes it takes more than one trip. A model converted while the game is running needs one restart.

Studio detects the game edition. Compatibility still depends on the installed game build and the mod.

For camera controls and the preview-only arm poses, see [Studio preview controls](#preview-controls).

**Saved models:** New conversions can save `preview.bin` in the model folder so you can rotate the model without loading the mod. For an older model with only a front picture, Studio can use the saved choices with a compatible open mod, but cannot verify that it is the original. Choose **Make 3D preview** when offered, open the original mod and apply changes (or republish the wardrobe). Reconvert the original to replace damaged preview data.

**Updates:** The stable Windows app (v0.1.2 or later) updates automatically if startup checks are enabled (the default). The command-line tool does not update itself. Clear **Check for updates when the program starts** to cancel a pending check or update. Turn it back on to check immediately. The setting is saved in `rt_meshtool.cfg` in the scripts folder. Use `--no-update` to skip updates for one run.

Look under **Updates** for progress or errors. The app checks a newer official GitHub release against `SHA256SUMS.txt` and installs it automatically once idle. If checking, downloading or verification fails, keep using the current version. If the new app fails to start, Mesh Tool tries to restore the old one. If it reports that restoration failed, restore `rt_meshtool.exe.old` as `rt_meshtool.exe` before restarting.

If an older version missed the update because it could not follow a GitHub download redirect, download `rt_meshtool.exe` manually from the [releases page](https://github.com/get2work/rt_meshtool/releases).

### Editing an existing look

Mesh Tool edits mod choices, not compiled geometry. You need the original mod to preview changes or export. Mesh Tool does not save its path.

In the Studio **Library**, each verified published wardrobe appears as one group listing each preset model once. You can view groups without the source mod, but changing a look requires a compatible source.

**Standalone Genshin model:** Select its card and choose **Edit**. Open the original archive or folder if prompted. Studio restores the selected model's saved settings, even if the source mod is already open. Choices that older conversions did not record use their defaults. Choose **Apply changes** and confirm with **Replace**, or enter a new name before applying to keep both models.

**Wardrobe preset:** Select the preset card and choose **Edit wardrobe**, or use **Edit** beside the wardrobe name. Open the original mod if prompted. Studio starts with the selected preset's settings from the matching draft, or restores the published wardrobe if there is no draft. Under **Wardrobe & presets**, choose **Edit** on the preset, then **Apply changes** to keep its ID and context assignments or **Cancel** to leave it unchanged. To publish, choose **Review & export**, then **Publish wardrobe**.

### Optional wardrobe export

For Anastasya Layers v1.3, choose **Wardrobe & presets** (**Wardrobe** if space is tight) below the parts in Studio. Use **Back to parts** to adjust the next look.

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

## Silver Palace

**The game does not load added models yet. Install and Switch are unavailable in Studio and on the command line.** You can preview, convert and manage models in the local library.

### Saving models in Studio

1. Choose Silver Palace. Mesh Tool finds the game through the launcher or remembers your choice in `rt_sp/game_folder.txt`. Choose a scripts folder containing `rt_sp` outside the game folder. For conversion, see **Archive keys** below.
2. Drop a rigged `.glb` on the window, check the preview and name, then choose **Convert**. For a finished mod, select one complete set and choose **Add to library** instead. Both actions save the model under `rt_sp/assets/models` in the scripts folder.
3. Select a picture card to open the saved model. Use the same [preview controls](#preview-controls) as for a source model, without the pose selector.

New conversions save 3D preview data in `preview.bin`. You can view a saved preview without the original mod. If an older model has only a picture, choose **Make 3D preview** when available. Mesh Tool may ask for the original mod if the saved files are not enough.

### Game folder and file status

Studio reports files on disk, not whether Silver Palace loads a model. **Linked in the game folder** means the files share data with the library through hard links. **Copied to the game folder** means they are separate copies. If neither is present, Studio omits the line.

Close Silver Palace before removing files. **Remove** and **Remove all from game folder** appear only when Mesh Tool finds files it recognises as its own. They remove those links or copies for one model or all models, leaving the library intact. Mesh Tool can recognise a hard link by its file ID. A copy must match the name, size and hash in its receipt under `rt_sp/installed`. Without the receipt, Mesh Tool leaves the copy alone.

### After a game update

A game update can replace files **without changing the build number**. New conversions save SHA-256 hashes of the game packages they use or replace. Mesh Tool compares them at startup and when you refresh the library.

- **Up to date** means the checked packages still match the saved hashes.
- **Convert again** means a checked package has changed. Convert the original `.glb` again.
- **Not checked** means an older conversion lacks package hashes. Convert the original again to record them.
- **Finished mod: game version unknown** means the set was already packaged. Mesh Tool cannot tell which version it was made for.

### Command line

The command line returns JSON on standard output:

```text
rt_meshtool_cli inspect MOD --game GAME [--scripts SCRIPTS]
rt_meshtool_cli preview MOD --game GAME --scripts SCRIPTS [--out FOLDER] [--size PIXELS] [--yaw DEGREES]
rt_meshtool_cli convert MODEL.glb --game GAME --scripts SCRIPTS [--name TEXT] [--progress]
rt_meshtool_cli library --scripts SCRIPTS --game GAME
rt_meshtool_cli add MOD --game GAME --scripts SCRIPTS [--set PATH.utoc] [--name TEXT]
rt_meshtool_cli status [MODEL] --game GAME --scripts SCRIPTS
rt_meshtool_cli remove MODEL --game GAME --scripts SCRIPTS
rt_meshtool_cli remove --all --game GAME --scripts SCRIPTS
```

`MODEL` is the `folder` returned by `convert`, `add` or `status`: `character/model` relative to `rt_sp/assets/models`, for example `susan/blue` or `finished/blue`. Omit `MODEL` from `status` to check the whole library. Each row reports `presence`, `fit` and the folder path. `status` only checks files. `remove` and `remove --all` remove only links or copies that Mesh Tool recognises as its own and keep the library intact.

For `add`, give a `.utoc`, folder or archive. If there are several sets, use `--set` with the relative `.utoc` path from `inspect`.

### Supported mods and output

- **Conversion:** One rigged `.glb` with its images inside and at most five materials takes the place of Susan's default body; her own face and hair stay. Base colour, normal, metallic/roughness, occlusion and emission maps are used. Anything else is refused with a reason. Cloth needs `metallicFactor` 0: glTF counts a missing value as full metal. Half-transparent parts become cut-outs. If there are more than five, materials that differ only in their name become one, and a note says which.
- **Result:** `rt_sp/assets/models/susan/<name>/` with a `.pak`, `.utoc` and `.ucas`, `card.png`, `preview.bin` and `manifest.json`. `library` compares the files of all converted models with their manifests and writes nothing.
- **Options:** A `.json` with the name of the `.glb` beside it can say more, for example `{"bones": {"upperarm_l": "Arm.L"}, "materials": {"Cloth": 0}, "skin": ["Face"], "head": "keep"}`.

- **Loose meshes:** Select one hero and one outfit in a local folder, `.zip`, `.7z`, `.rar` or single `.glb`, `.fbx` or `.uasset`. Supported subsets include self-contained GLB 2.0 triangles, ASCII or binary 7.x FBX geometry and UE 5.4 Zen skeletal mesh metadata (`.uasset`, also `.zen` inside folders or archives).
- **Packaged mods:** A folder, archive or `.utoc` of a mod that is already in the game's format is recognised as finished: nothing to convert. Its sets (an unencrypted, unsigned v6 or v7 `.utoc` with its matching `.ucas` and optional same-stem `.pak`) are listed with size and what they replace. The preview first shows all of them together, if no two replace the same mesh; choose one to preview it alone. Preview does not install anything. Adding a set to the library requires all three files, including the `.pak`. An extensionless `README` is allowed. Do not mix in loose meshes. For multiple outfits of one hero, use the **Outfit** dropdown to switch previews.
- **Parts:** Use `Hero/<Hero>/<Variant>/SK_<Hero><Variant>_C_<Part><NN>` with a two-digit number, e.g. `Hero/Ada/Default/SK_AdaDefault_C_Body01.glb`. `U` can replace `C`, and `Weapon` can replace the numbered part. A single GLB or FBX can have any name. Names alone do not confirm a match.
- **Inspection:** In each `parts` entry, `matched` means one installed mesh matched the export name and any supplied package path, not that the rigs agree. `bones` and `target_bones` count source and installed bones respectively. `material_slots` lists source slots. A same-stem GLB or FBX takes precedence over cooked data for source bones and slots.
- **Rig:** `rig_match: compatible` means the full bone names (case-insensitive) and parent links agree regardless of order. It does not verify bind poses, skin weights or mount compatibility. `incompatible` indicates a hierarchy, skeleton reference or package path conflict. `unknown` means insufficient or ambiguous evidence, not a mismatch.
- **Preview:** A mod is shown on its character with its own materials and textures. What it does not bring, such as the face or hair, is read from the installed game and needs the archive keys; without them one line says what is missing. Parts that a mod hides on purpose stay hidden. The game's shaders are not run: light is neutral, and glowing effects like fire are left out. Only supported inline LOD0 geometry draws from cooked meshes. External bulk data is metadata-only. A same-folder GLB or FBX with the same stem takes precedence for preview. If a piece is unsupported or cannot be drawn, Mesh Tool warns that the outfit preview is partial. A picture does not verify materials, rigging or skin weights.
- **Output:** Point `--scripts` at the folder containing `rt_sp`, outside the installation. Archives require it even for inspection; temporary files go under `rt_sp/assets/models`. CLI preview writes `default.png` for one outfit or numbered files (`0.png`, `1.png`, ...) for multiple outfits in `rt_sp/assets/models/_preview/` (256 px; `--size` accepts 16–1024). Use `--out` to choose another direct child of `rt_sp/assets/models`. The destination must be new or empty and not reserved. `--unpack` is Genshin-only.

**Identity:** Genshin manifests use format 3 and `index_sha256`. Silver Palace uses format 4 with `game.id` and `build_fingerprint`. `inspect` reports `game_id: silver_palace` and the first 40 hex digits of SHA-256 over the uppercase PE `TIMESTAMP_CHECKSUM` string. Preview does not create a manifest.

**Archive keys:** Conversion, and inspection of encrypted references, need your own keys. Put them into `rt_sp/archive_keys.txt` in the scripts folder, or set `RT_MESHTOOL_SP_KEYS` to the absolute path of another local UTF-8 file (not to a key); the variable wins. Mesh Tool neither contains nor shows keys. Use one `GUID|KEY` or `filename|GUID|KEY` per line (filename only, no path). Use 64 hex digits for the key (optional `0x` prefix). Enter the GUID as 32 raw hex digits in on-disk byte order or as a UE `FGuid` in `8-8-8-8` or `8-4-4-4-12` hex groups. Keep this file private.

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

The program is then `build\bin\Release\rt_meshtool.exe`. For the command line, tests and the demo see `rt_meshtool_cli --help`, `tests/` and `src/demo`; the model format is described in `src/core/manifest.h`. See [Preview checks](tests/preview/README.md) for the standalone CPU tests and the limits of their coverage.

## Licence

GPL-3.0-or-later, see [LICENSE](LICENSE). Work of others: [THIRD_PARTY.md](THIRD_PARTY.md). Not affiliated with HoYoverse. Mods are not included; convert your own.
