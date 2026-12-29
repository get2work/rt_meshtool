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

Only `worker` and `cards` should see the `tests/preview` include directory. `cards` counts failed reads of a synthetic missing file before and after refresh in both real caches. It does not invoke the decoder. `worker` uses a fake renderer to record uploads and unloads. The real frame API, scheduler and thread run against a synthetic source that waits for explicit releases. Timeouts only bound hangs. `first_upload_retry` and `same_angle_retry` check refused uploads before and after the first successful picture. `upload_backoff` advances simulated time through longer refusal and recovery. `refinement` keeps a picture visible through a size change and retries an over-budget draw at moving resolution. `linked_source` switches the second worker between the loaded and saved openers while retaining the original picture. `turn` uses the real headers and a simulated clock to check rotation, pause, pan, zoom limits, reset, bounded visibility rechecks and unambiguous matching of older saved choices. No test measures GPU performance or checks input routing, clipping or appearance.
