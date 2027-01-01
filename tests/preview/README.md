# Preview checks

## Standalone CPU checks

These three programs are separate from CTest. They do not open a window, create a graphics device or run the converter. In an x64 MSVC developer prompt from the project root, use a fresh output folder:

```bat
mkdir build\preview_checks
set "opts=/nologo /std:c++20 /EHsc /W4 /WX /permissive- /sdl /utf-8 /MT /O2 /MP4 /DNOMINMAX /DUNICODE /D_UNICODE /D_MSVC_STL_HARDENING=1"
cl %opts% /Itests\preview /Isrc tests\preview\worker.cpp src\app\preview_pictures.cpp /Fobuild\preview_checks\ /Febuild\preview_checks\worker.exe
build\preview_checks\worker.exe
cl %opts% /Itests\preview /Isrc tests\preview\cards.cpp src\app\card_pictures.cpp /Fobuild\preview_checks\ /Febuild\preview_checks\cards.exe ole32.lib windowscodecs.lib
build\preview_checks\cards.exe
cl %opts% /Isrc /Iexternal\flashgui\flashgui\include tests\preview\turn.cpp /Fobuild\preview_checks\ /Febuild\preview_checks\turn.exe
build\preview_checks\turn.exe
```

Only `worker` and `cards` should see the `tests/preview` include directory. It substitutes a renderer that records image uploads and releases.

`cards` supplies missing, blocked and in-memory BMP reads to the real asynchronous card cache. It uses Windows Imaging Component (WIC) to decode, scale and convert the synthetic picture. It checks background reads, full-view priority, stale request cancellation, scrolling away before upload, retry after a missing picture or refused upload, DPI changes, eviction at 48 thumbnails plus one independent full view, and shutdown. It does not read a real library or test PNG files on disk.

`worker` uses the real frame API and scheduler with synthetic sources. Each controlled draw waits for release or cancellation. Timeouts only bound hangs.

- `drag` checks that the first main picture has priority. The next turn and thumbnail may start in either order on separate threads with separate sources. With the thumbnail still blocked, the turn must publish and the latest angle must start. The released thumbnail must then appear and stay cached.
- `switch_and_shutdown` changes the source serial with both draws blocked, then destroys the viewer with both busy again. Cancelled draws deliberately return pixels. Only the two initial pictures should wake the viewer and upload, and neither should outlive it.
- `warm_drag` and `warm_switch_and_shutdown` repeat these checks with a source that can fork after a completed main draw. Each thumbnail must use a distinct instance from the current main source, with only one open per revision. The default source cannot fork, so `drag` requires two independent opens.
- `first_upload_retry` and `same_angle_retry` check refused uploads before and after the first successful picture. `upload_backoff` advances simulated time through longer refusal and recovery. `refinement` keeps a picture visible through a size change and retries an over-budget draw at 320 pixels. `linked_source` switches the second viewer between the loaded and saved openers while retaining the original picture.
- `model_pass` and `prepared_pose` use a fake preview target. They check off-thread preparation, stale work cancellation, reuse of an upload for camera or pose changes, and pose availability. `model_unavailable` and `model_draw_failure` distinguish an unsupported source from a failed draw, including CPU fallback and retry after a transient failure. They do not run shaders or simulate a driver reset.

`turn` exercises the real headers with synthetic inputs and a simulated clock: camera movement, fractional wheel zoom, pause, reset, per-state views, visibility timing, matching older saved choices and restoring a library selection. Editor cases cover version locks, shared Top/Bottom categories, optional states, independent undo, one-time Copy Normal and cancelling edits. These are not window input or layout tests.

## Related checks

- CTest `unit`: `tests/studio_settings_tests.cpp` covers preference round trips, invalid data and storage locations. `tests/build/arm_pose_tests.cpp` and `tests/sp_cooked_geometry_tests.cpp` cover source rig data and unsupported cases. `tests/build/bc_preview_tests.cpp`, `tests/build/saved_preview_tests.cpp` and `tests/sp_look_tests.cpp` cover selected live BC mip chains, decoded fallback and saved preview bytes. CTest `mod` includes DDS coverage in `tests/mod/tolerance_tests.cpp`.
- The manual `rt_meshtool_gpu_proof` and [Studio resource check](../studio_run/README.md) are separate from these CPU tests. Their graphics runs require a real window. CPU results do not establish GPU performance, appearance, input routing, clipping, device recovery or game behaviour.
