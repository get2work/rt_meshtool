# Studio resource check (manual only)

Not a CTest. With `BUILD_TESTING=ON` in the existing x64 build, explicitly build
`cmake --build build --config Release --target rt_meshtool_studio_run --parallel 4`.
Use Debug instead for the debug CRT. Do not launch the window for both configurations.

Only the supervising operator launches it. Before **one** graphics run, announce the
duration: **up to 8 minutes of work plus teardown**, with a **10-minute external
process limit**. The deadline is cooperative: no in-process clock can interrupt a
blocked driver, disk read or worker join. Use the exclusive build/test slot, low
priority and the machine's four permitted logical processors 16-19. No other test
windows, graphics programs under test, captures, automatic retries or sweeps. Keep
the window visible; Escape or Close cancels. Stop on any desktop health problem.

## Arguments

From a supervised shell (use absolute paths for the two arguments):

```text
build\bin\Release\rt_meshtool_studio_run.exe --preflight "<stage>" "<build>\_scratch\studio_qa_cpu01\run.log"
build\bin\Release\rt_meshtool_studio_run.exe --manual    "<stage>" "<build>\_scratch\studio_qa_f01\run.log"
```

These are separate modes, **not** a batch. `--preflight` is optional, CPU only:
load the five saved scenes and check the material change, run one isolated session
round and verify cleanup. Allow 90 seconds plus teardown. It cannot prove any UI,
GPU or long-run behavior. `--manual` has no short or repeat mode.

- Provide a private, trusted, read-only staging root outside installations. Under
  `genshin` and `sp` use `<character>/<model>/manifest.json`, `preview.bin` and
  `card.png` only. No game files, keys, scripts or live library required. The
  manifest identifies the game; the production saved reader verifies preview
  contents. The card is size-checked, not independently hash-checked. Provide five
  different preview hashes across both games. If more, the program prefers the
  largest saved files per game, aiming at three SP and two Genshin, adjusting for
  availability. Models are **not** necessarily distinct characters.
- Make a fresh, empty, private `studio_qa_<id>` directory under `_scratch` outside
  staging, installed games and scripts trees. Use only letters, digits, `_` and `-`
  for the ID. Both locations must be ordinary local fixed-drive paths; no aliases,
  junctions, symlinks or concurrent changes. The only output is create-new `run.log`;
  `operations` must not exist. The helper owns that synthetic workspace and removes
  it after joining workers. Never reuse a directory or remove unexpected files.
- Check process exit and the directory externally: only the log should remain. Exit
  0 means the selected mode completed its automatic checks; 1 failure, 2 invalid
  invocation or log creation, 3 user cancellation. A crash, timeout, partial log,
  remaining files or process is not a pass. Inspect any error before further work.

## What it exercises

Both modes first retain twelve real event handles in a local RAII scope. The same
20-to-100 comparator must reject that increase for handles, then accept the exact
original count after release, before any window is created. The expected failure
and recovery are both logged.

The window uses production page, widgets, preview workers and DX11 targets on
one standalone FlashGUI window/device. Software adapters are rejected before a
frame (FlashGUI itself can select WARP at initialization). The harness doesn't
reinitialize on failure. Vsync and at least 17 ms between frame starts, no catch-up.
Covered, minimized or cloaked: pause submissions, keep pumping messages, abort
after 15 seconds continuously hidden. Background work already started can finish.
Stop at the first detected device, target, submission, Present, debug-layer error
or CPU preview fallback; only FlashGUI's expected resize-only frame may skip.

Each ten-round block repeats the same model order, alternating games by scripted
page status, not OS input. Each round opens a real saved model and checks a GPU
camera turn, then opens it as a source and changes one piece's material gain on
the same live source target. The option is synthetic, not a wardrobe edit: no
geometry is removed. Real worker preparation, upload, rendering and image import
are required. Session work in parallel is a separate production session with the
pretend converter and synthetic local library: cancel an active conversion, finish
a conversion, remove its output. Normal session discovery may read launcher and
installation metadata. No game launch, installation, real conversion or UI action
dispatch. Round 2 goes from the app minimum to maximized and back (not exclusive
fullscreen). Round 5 **simulates** resource loss by discarding the UI, widgets,
workers and preview targets and requiring a new GPU picture on the same device.
It does not cause or prove recovery from a real driver reset.

## Reading the evidence

UTC and elapsed times accompany each row. At every tenth completed round the
session is idle, the minimum-size SP library empty, four clearing frames submitted,
a bounded GPU event completed and another 300 ms elapsed. Both sources must have
retired. Values are bytes or counts; `temp_extra` counts unexpected files **and
folders** beyond the helper's fixed baseline. Thread snapshots are at milestones;
remaining process counters and DXGI current usage are sampled after each successful
frame submission and at milestones. Private peak uses the process peak commit
counter; other peaks are sampled maxima, not exact transient peaks. Match peak
rounds to the model index and saved size in the log. GPU total is local plus
non-local at the same instant, not the sum of two maxima. Frame work includes
preview preparation on the window thread through return from `end_frame`, including
Present. Gaps count start-to-start time excluding visibility and milestone rests.
These are not scanouts, input latency or GPU timings.

Automatic failure: over 5 decimal MB additional private or combined GPU usage at
100 vs 20; handles or threads outside +/-5; GDI or USER up more than 5; any of those
six counters rising strictly at every post-20 milestone; any unexpected workspace
entries; peak private at least 500 MB or sampled graphics at least 600 MB. Review
noisy trends and individual memory segments too. Debug CRT checkpoints cover the
session and window lifetime, not global destruction. Review debug output for the
CRT exit check and any live-object reports. The standalone device may not expose
the D3D11 debug layer; `unavailable` is missing evidence, not a clean report.
