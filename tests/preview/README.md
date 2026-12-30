# Preview checks (CPU only)

Standalone because the window and converter must not run. In an x64 MSVC developer prompt from the project root, use a fresh output folder:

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

Only `worker` and `cards` should see the `tests/preview` include directory. `cards` counts failed reads of a synthetic missing file before and after refresh in both real caches. It does not invoke the decoder.

`worker` uses the real frame API and scheduler, synthetic sources and a fake renderer that records uploads and unloads. Each draw waits for its own release or cancellation. Timeouts only bound hangs.

- `drag` checks that the first main picture has priority. The next turn and thumbnail may start in either order on separate threads with separate sources. With the thumbnail still blocked, the turn must publish and the latest angle must start. The released thumbnail must then appear and stay cached.
- `switch_and_shutdown` changes the source serial with both draws blocked, then destroys the viewer with both busy again. Cancelled draws deliberately return pixels. Only the two initial pictures should wake the viewer and upload, and neither should outlive it.
- `warm_drag` and `warm_switch_and_shutdown` repeat these checks with a source that can fork after a completed main draw. Each thumbnail must use a distinct instance from the current main source, with only one open per revision. The default source cannot fork, so `drag` requires two independent opens.
- `first_upload_retry` and `same_angle_retry` check refused uploads before and after the first successful picture. `upload_backoff` advances simulated time through longer refusal and recovery. `refinement` keeps a picture visible through a size change and retries an over-budget draw at 320 pixels. `linked_source` switches the second viewer between the loaded and saved openers while retaining the original picture.

`turn` uses the real headers and a simulated clock to check rotation, pause, pan, zoom limits, reset, bounded visibility rechecks and unambiguous matching of older saved choices. No test measures GPU performance or checks input routing, clipping or appearance.
