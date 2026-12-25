# Changelog

## 0.1.0 (released 2026-12-25)

- Converts character mods for Genshin Impact, from a folder or a `.zip`: meshes with their weights, diffuse textures, light maps, normal maps and the face texture. The character is found by comparing with the installed game.
- The window: it finds the scripts folder and Genshin, takes a mod by button or drag and drop, and lists, updates and removes converted models with a picture of each.
- The command line `rt_meshtool_cli` with JSON output, for tests and developers.
- A picture of the model for any choice of options, without writing files (`open_preview` in `core/convert.h`, `rt_meshtool_cli preview`): under 1 s for the first, about 10 to 100 ms for each further one at 256 pixels.
- Converts what the mod loader tolerates, with a note: textures whose sides are no power of two or larger than 8192 are scaled down to the next power of two (a Mitchell filter, colours in linear light); textures in the other colour format are converted; the vertex count of a draw may exceed the buffer; buffers of different lengths; vertices without weights move with the nearest one; commands that do not change the shape, draws beyond the index file, and meshes of another character are left out.
- Names: the parts of a merged mod are named after their folders ("2 - AetherMaskless" is "Aether Maskless"); choices that change nothing to see, and variables that change by themselves, are not offered; characters have the names players know (PlayerBoy is Aether); the proposed model name skips "source", "mod" and numbers.
- Every problem has a plain sentence for the user (`s_problem::m_text`).
- Writes the one library the script opens (`rt_genshin\models\_live\<first 8 of its sha256>.blk` and `library.json`, format 1) after every conversion and removal: the game's own 808-byte host block first, then every `model.blk` whole. `library.json` is written last by rename; old libraries are deleted only while the game is not running, and a library written during a session is used after the next start. A model whose `model.blk` does not match its manifest is left out with a note; the library is refused above 1 GB. `rt_meshtool_cli library --scripts FOLDER --game FOLDER` rebuilds it.
