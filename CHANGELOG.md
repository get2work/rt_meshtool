# Changelog

## 0.1.8 (released 2027-01-01)

- Studio opens the library automatically after you choose a valid scripts folder for the selected game. Search the cards, drop a mod anywhere or choose **+ Add model**. Both games now accept `.7z` and `.rar` as well as `.zip`.
- Live and saved 3D previews use DX11 with a CPU fallback. Vertical mouse orbit is reversed. Supported live rigs offer preview-only arm poses. Studio remembers your view and UI size.
- Genshin Impact: the game selector distinguishes **Global** and **China**. **Edit** restores the selected model's saved settings. The wardrobe editor opens on the selected preset and lets you adjust each state independently.
- Genshin Impact: live and saved DX11 previews and conversion can keep more detail from compatible BC7 textures, including non-power-of-two sizes and some shared atlases. **Reconvert older models** or republish the wardrobe to get the sharper textures and saved previews.
- Silver Palace: preview outfits, convert a rigged `.glb` offline or add a finished set to the library. Check saved models against the installed game files. **Install and Switch remain unavailable** in Studio and on the command line.

## 0.1.7 (released 2026-12-31)

- Genshin Impact: when a mod's parts match more than one character in the installed game, Mesh Tool now picks the character that covers the most parts instead of the first partial match. Mods whose accessory mesh is shared between characters convert fully to the right character.
- Genshin Impact: toggling off an accessory that draws nothing no longer blanks the whole preview or refuses conversion. That part is hidden with a note and the rest still draws. Preview and conversion are refused only when every part is empty.

## 0.1.6 (released 2026-12-31)

- When a preview or conversion fails, Mesh Tool now shows the actual reason instead of a generic "the game is being updated" message. A failed preview offers **Copy details** to copy the full report. File paths are replaced with `(path)` in these messages.
- Genshin Impact: a game mesh whose renderer has more or fewer material slots than mesh parts now converts and previews with a note instead of being refused. Extra slots stay unused; a shortage uses the last material for the remaining parts, as the game does. A mesh with no materials is still refused.

## 0.1.5 (released 2026-12-31)

- Genshin Impact: when a mod references a missing optional normal map, Mesh Tool now warns and continues conversion. It keeps the game's normal map where available. Missing required mesh resources still stop conversion.

## 0.1.4 (released 2026-12-30)

- Genshin Impact: browse Anastasya Layers v1.3 choices in tabs with thumbnails. The main preview takes priority while thumbnails load for smoother rotation.
- Save wardrobe drafts, assign presets to multiple contexts and choose defaults. A shared preset needs only one converted model.
- Choose **Edit** in **Converted models** to reopen a model or wardrobe with the original mod. Editing a preset preserves its ID and context assignments.
- **Review & export** builds and checks the selected presets. Review warnings and library size before choosing **Publish wardrobe**, or go back without changing published models. Switching looks still requires a character reload.

## 0.1.3 (source only, 2026-12-30)

- Genshin Impact mods can now use part overrides without a separate index buffer (IB) section. Custom triangle ranges can share a mesh with the game's original ranges. Parts the mod leaves alone keep their original triangles.
- When several draws in one range use different textures, Mesh Tool bakes them into one atlas. The usual size and tiling limits still apply. Different material maps cannot be packed together.
- If a texture filter depends on pixel shader inputs unavailable offline, Mesh Tool warns and uses the mod author's `else` textures. Without an `else`, it keeps the previous textures.
- Mesh Tool hides two-way in-game comparison switches when the alternate option disables all replacement meshes. Selecting that option could leave the preview blank and trigger a missing position buffer error.
- Genshin Impact: the Anastasya Layers v1.3 layout now supports manual Everyday, Swim and Honor outfit choices and their layers. Preview or convert one offline snapshot at a time.
- Silver Palace: inspect loose meshes and packaged mods offline and preview supported outfit parts. Mesh Tool warns when a preview is partial. Conversion, packaging, library rebuilds and mounting are disabled.

## 0.1.2 (released 2026-12-28)

- The Vermilion preview is larger and brighter, with smoother dragging. Choose **Enlarge** to take a closer look. Drag to rotate and tilt, switch to **Pan**, zoom with **-** and **+**, or turn on **Auto-rotate**. Click **Back** or press **Esc** to return.
- Choose **View** beside a converted model to open its saved preview. New conversions can save a 3D view. If an older conversion shows only the front picture, convert the original mod again to enable rotation.
- Fixed startup updates to follow GitHub release download redirects. The app shows progress and errors, checks the download against `SHA256SUMS.txt` and waits until idle to install it. If your older updater missed the release, download `rt_meshtool.exe` v0.1.2 manually.

## 0.1.1 (released 2026-12-26)

- Parts that "have to share a texture" are now put into one picture, up to 4096 x 2048 or 2048 x 4096, and scaled down with a note if that is too small. A mod is still refused if these pictures repeat too often, do not fit even then, or have too many pieces.
- A part whose vertices a mod replaces without its triangles, like the eyes of some mods, is drawn with the game's own triangles as in the mod loader, or stays the game's with a note.

## 0.1.0 (released 2026-12-25, updated 2026-12-25)

- Converts character mods for Genshin Impact, from a folder or a `.zip`: meshes with their weights, diffuse textures, light maps, normal maps and the face texture. The character is found by comparing with the installed game.
- The window: it finds the scripts folder and Genshin, takes a mod by button or drag and drop, and lists, updates and removes converted models with a picture of each.
- The command line `rt_meshtool_cli` with JSON output, for tests and developers.
- A picture of the model for any choice of options, without writing files (`open_preview` in `core/convert.h`, `rt_meshtool_cli preview`): under 1 s for the first, about 10 to 100 ms for each further one at 256 pixels.
- The large model preview turns: it spins slowly on its own while idle and can be dragged to turn it by hand (yaw and pitch); the small option cards stay still. A turn reuses the already-assembled figure, so only the picture is redrawn.
- Converts what the mod loader tolerates, with a note: textures whose sides are no power of two or larger than 8192 are scaled down to the next power of two (a Mitchell filter, colours in linear light); textures in the other colour format are converted; the vertex count of a draw may exceed the buffer; buffers of different lengths; vertices without weights move with the nearest one; commands that do not change the shape, draws beyond the index file, and meshes of another character are left out.
- Names: the parts of a merged mod are named after their folders ("2 - AetherMaskless" is "Aether Maskless"); choices that change nothing to see, and variables that change by themselves, are not offered; characters have the names players know (PlayerBoy is Aether); the proposed model name skips "source", "mod" and numbers.
- Every problem has a plain sentence for the user (`s_problem::m_text`).
- Traveler: the second copy of the body mesh that the game ships is converted too, with its own ids.
- The window app updates itself: at its start it asks the official GitHub release for a newer version, verifies the download against `SHA256SUMS.txt` (SHA-256, only github.com and objects.githubusercontent.com), replaces itself under the same name so shortcuts keep working, and starts again. The old file is removed at the next start. Offline or on any mismatch it stays as it is. `--no-update` and a "check for updates" checkbox (kept in `rt_meshtool.cfg` in the scripts folder) turn it off. The command line and the demo do not update themselves.
- The checksums file is read even when it carries a UTF-8 BOM (`sums_hash` skips the mark); the release `SHA256SUMS.txt` itself is UTF-8 without BOM.
- Writes the one library the script opens (`rt_genshin\models\_live\<first 8 of its sha256>.blk` and `library.json`, format 1) after every conversion and removal: the game's own 808-byte host block first, then every `model.blk` whole. `library.json` is written last by rename; old libraries are deleted only while the game is not running, and a library written during a session is used after the next start. A model whose `model.blk` does not match its manifest is left out with a note; the library is refused above 1 GB. `rt_meshtool_cli library --scripts FOLDER --game FOLDER` rebuilds it.
