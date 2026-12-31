# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

## Scope of this fork

This fork is a **video player first**: the app always opens on the simple player page (`min`, `MinimalPage.qml`), whatever start page an older profile saved. The Home screen (`home`, `HomePage.qml`) is not shown (user request): `goPageTarget("home")` in `Main.qml` returns `min`, `initialPage()` returns `min` unless `--page` is given, and the start-page row in Settings is hidden and the dock's logo button (it opened Home) is removed. With nothing open, a click on the empty picture offers file, URL and playlist. `HomePage` itself is kept; keep it unreachable when merging upstream.

PS5 (Chiaki remote play), Xbox streaming, PC streaming (Moonlight/Sunshine), screen capture and **capture-card** input are **not needed** here — local/network video files only. Build with `VEYRA_ENABLE_REMOTEPLAY=OFF`, `VEYRA_ENABLE_XBOX=OFF` and `VEYRA_ENABLE_MOONLIGHT=OFF` (all default OFF), skip their Chiaki/libdatachannel/moonlight-common-c dependencies, and don't spend effort on `remoteplay` / `xbox` / `moonlight` / screen-capture / capture-card code, tests or acceptance scripts (`scripts/ui-check/xbox-*.qml` are expected to fail now). Their UI entry points are hidden (home cards — only "open video" remains — the home "resume" row for those kinds, source menus in Minimal/Pro/Node/CineBar, PS5/Xbox settings sections, capture-card steps of the onboarding guide, and GameSub — the game-audio subtitle/HUD feature merged from upstream 2.2.5: its Settings section, its subtitle/more menu items and the recording HUD switch; its plugin update check only runs for a profile that already enabled GameSub), but the code is kept, not deleted — don't remove it unless asked. The startup logo intro and the Home sponsor line are removed too. Capture-card *code* still feeds shared engine paths (colour, audio, pacing), so don't rip it out of the engine.

Upstream 2.2.6 writes an NVIDIA per-app "prefer maximum performance" driver profile at every start. This fork keeps that **off by default**: the two start-up call sites (`apps/veyra-qml/main.cpp`, `apps/veyra-portable/Launcher.cpp`) and, since 2.2.7, `QmlPlayerBridge::syncNvidiaPowerProfileAsync()` all check `nvidiaPowerProfileRequested()`, which needs `VEYRA_NVIDIA_POWER_PROFILE=1`. 2.2.7 reaches the profile from the VRR switch and from a new power-profile row in Settings as well, so that row (`set-nvidia-power-profile`) is hidden — it would do nothing. Keep all of this when merging upstream.

The app **does not check for updates**: the checker asks the upstream repository, and its update would replace this fork. `Main.qml` does not call `veyra.updates.startAutomaticCheck()` and the "check for updates" and "download route" rows in Settings → About are hidden; `UpdateChecker` itself is kept. Keep both when merging upstream.

The app **keeps no viewing history**: no saved positions, last file, recent files or auto-resume, and the log does not name played files. A network address counts as a played file: upstream 2.2.7 began remembering one in `lastSource` and offering it again at the next start (#720), so `rememberSource()` drops `network` the way it drops `file`, `loadPrefs()` deletes one an older build left, and the two `online-stream` log lines record the host instead of the page path (a path is the video id). The profile’s `subs` folder is emptied in `setupOnlineStream()`: a fetched online subtitle is the video’s text, and only `bili-*.srt` and `online-*.srt/.vtt` (both new in 2.2.7) are ever written there, so nothing else is lost. Upstream’s `PlaylistWindowTests` network-resume case is deliberately not carried over, and where upstream flushes a position (`rememberPosition(true)`, which this fork removed) this build only flushes preferences. `PlaylistModel::addPlayed` lists an opened file for the current run only; only files the user adds to the playlist are saved. `loadPrefs()` and the bridge constructor remove history left by older builds. Keep this when merging upstream. Per-title HDR tuning (`hdrTitles`) is a separate setting and stays.

Opening a video file shows the original picture first and initializes the AI effects in the background (NGX init alone takes 2–3 s), reusing the capture-card path (`captureStarting` / `CaptureGraphPreparation`). `fileCanStartRaw` in `EngineController.cpp` decides when; the bridge turns it on with `setRawFileStartEnabled(true)`. `VEYRA_TEST_FILE_RAW_START=0/1` forces it for comparisons; test: `veyra_raw_file_start_tests <video> <2 s video> <log dir>`, run from a stage folder.

When another file is already waiting, the closing file hands its device and NGX core to it (`PreviewGpuSession::carry`, NVIDIA except RTX 30/40 patched FG), so NGX initializes once per run of files; with nothing waiting everything is released. Test and timings: `veyra_file_switch_tests <folder> <log dir>` (the folder contents are listed in its header).

## Rules come first

`AGENTS.md` is the binding execution rulebook (written in Chinese) and overrides defaults. Read it before any change. The points most often violated:

- **No push / Release / issue comments / outbound messages** unless the user asks in the current turn.
- **AMD VFG and NVIDIA VFG must never mix.** `FrameGenerationBackend::AmdVfg` / `pipeline::VfgAmdDmlBackend` is AMD-only (VendorId `0x1002`); `FrameGenerationBackend::Vfg` / `pipeline::VfgBackend` (CUDA) is NVIDIA-only (`0x10DE`). Do not weaken any of the five gates (`EffectAvailability`, UI capability scan, `GraphDescription`/`ExportFeaturePolicy`, `EnhanceGraph::initAmdVfg`, `VfgAmdDmlBackend::initialize`). See `docs/AMD_VFG_DML_2026-12-02.md`.
- **Frame-pacing protected code** (`include/veyra/engine/DisplayLockedPacing.h`, `EngineController` `prepareAhead`, `PresentSink` latch calibration / `ScanoutMonitor` / `ScanoutTelemetryTracker`, `VfgBackend` sub-frame yield): any change touching these or their scheduling path must pass `ctest -R veyra_live_timing` **and** `scripts/acceptance/frame-pacing-60hz-gate.py`, with evidence kept. The UI "1% Low" must come from real DXGI scanout, never from submit stats.
- Proprietary SDKs, DLLs, models, headers, LIBs and captures never go into Git (`third_party_local/` must stay untracked). Keep the patched FFmpeg (PS5 H.264 slices256, dav1d, zlib) — never fall back to an unpatched one.
- Don't change established defaults (UI stats 33 ms / status 250 ms refresh, GPU priority high, VFG auto-tuning off) without being asked. Make minimal, boundary-respecting fixes; don't rewrite.
- Separate facts, inferences, historical results and this-session test results when reporting. Submit FPS ≠ physical refresh or end-to-end latency.

Paths in `AGENTS.md` / `docs/DEVELOPMENT.md` (`E:/项目/Veyra/...`, `C:/veyra-deps`) are the maintainer's machine layout; verify they exist before using them (they are absent on this checkout's machine). Put build/test/log output outside the source tree, never in system Temp or the Desktop.

Status and history live in `docs/CURRENT_STATUS.md`, `docs/WORKLOG.md`, `docs/history/INDEX.md`; per-feature design/decision records are the dated `docs/*_YYYY-MM-DD.md` files — grep them before redesigning something.

## Build

Windows x64 only, MSVC 2022, C++20, CMake ≥ 3.24 + Ninja, Qt 6.8.3 (msvc2022_64). Presets: `x64-debug`, `x64-release` (`CMakePresets.json`; binary dir `out/build/<preset>`).

The reproducible reference build is `.github/workflows/windows-build.yml` (SDK headers via `scripts/ci/fetch-sdks.ps1`, FFmpeg built by vcpkg with `scripts/ffmpeg/*.patch` via `scripts/ci/make-ffmpeg-overlay.py`, libdovi built from source). Its configure step is the canonical option set:

```powershell
cmake --preset x64-release -B <build> -DVEYRA_BUILD_QML_UI=ON -DVEYRA_ENABLE_EXPERIMENTAL_DLSSNR=ON `
  -DVEYRA_DLSS_SDK_ROOT=<dlss sdk> -DVEYRA_FFMPEG_ROOT=<ffmpeg> -DVEYRA_LIBASS_ROOT=<libass> `
  -DVEYRA_LIBDOVI_ROOT=<libdovi> -DVEYRA_CUDA_DRIVER_INCLUDE_DIR=<cuda include> -DCMAKE_PREFIX_PATH=<qt>
cmake --build <build> --parallel 2 --target veyra_qml_ui veyra_virtualcam_components
```

- Shaders are separate `veyra_shader_*` targets; build them too (`ninja -C <build> -t targets all` lists them). A runnable stage must contain this build's shaders: `scripts/acceptance/sync-built-shaders.py --build-dir <build> --app-dir <app> --apply --report <receipt>`, then rerun without `--apply` to verify.
- Feature options (default OFF unless noted): `VEYRA_BUILD_QML_UI`, `VEYRA_ENABLE_REMOTEPLAY` (PS5/Chiaki — keep OFF), `VEYRA_ENABLE_MOONLIGHT`, `VEYRA_ENABLE_XBOX` (keep OFF), `VEYRA_ENABLE_DLSS_SR/FG`, `VEYRA_ENABLE_NVOF`, `VEYRA_ENABLE_LIBDOVI` (required for a full build), `VEYRA_ENABLE_D3D12_DEBUG` (ON in debug).
- Maintainer wrapper: `scripts/acceptance/build-recording-handoff.py --task <id> --build-dir <dir> --root <src> ... veyra_qml_ui` (`--reconfigure` when CMake options/version change). It refuses a build dir whose cache belongs to another source root.
- Non-English Windows (e.g. Korean): CMakeLists captures MSVC's localized `/showIncludes` prefix; in CP949 it is not valid UTF-8 and CMake silently fails to write `CMakeFiles/rules.ninja`. Run configure and build from a shell with `chcp 65001` (`VSLANG=1033` only helps if the VS English language pack is installed). Use Visual Studio's own `cmake`/`ninja`, not MSYS2's (MinGW cmake crashes on the non-ASCII paths), and point `OPENSSL_ROOT_DIR` at an MSVC OpenSSL (e.g. vcpkg `openssl:x64-windows`) so MSYS2's `libcrypto.a` isn't picked up.
- A source build has no proprietary GPU runtimes, so every AI effect reports "当前包缺少此功能的运行组件" (`[effect-availability]` in the log). `scanEffectCapabilities()` in `src/ui/bridge/Hardware.cpp` looks for them under `<app>/runtime/experimental` (DLSS, NR `nr-ampere`/`nr-original`, VSR, TrueHDR, DLSS-G) and `<app>/runtime_local/{amd,intel}`; copy those folders from an official release package for local testing — never into Git.
- QML tests: `veyra_qml_quick_tests.exe` needs `tests/qml/quick` copied to `<build>/qml-tests` and Qt's `bin` on PATH; run with `-platform offscreen -input <build>/qml-tests` (or a single `tst_*.qml`). `tst_telemetry` can fail on timing during the full run but passes alone.
- AGENTS limits: ≤ 2 parallel jobs, ≤ 900 s per build, ≤ 300 s per test process.
- Run the app: `Veyra.cmd` (→ `scripts/start-veyra.ps1`); the main binary is `veyra_qml_ui.exe`. `run-test.cmd` is retired. Packaging: `scripts/package-portable-update.py`, `scripts/package-windows-installer.py`.

## Tests

Most tests are standalone executables declared with `add_executable(veyra_*_tests ...)` in the root `CMakeLists.txt` (sources in `tests/unit`, `tests/integration`, `tests/qml`, plus `tests/{moonlight,remoteplay,xbox,network,...}`). Only a few are registered with CTest (`veyra_live_timing`, `veyra_capture_audio_*`, `veyra_avermedia_carrier`, `veyra_ffx_version_select_tests`).

```powershell
cmake --build <build> --target veyra_live_timing_tests
ctest --test-dir <build> -R veyra_live_timing --output-on-failure
<build>\veyra_pipeline_tests.exe          # any other test: build its target and run the exe
```

- QML/QtQuick: `veyra_qml_quick_tests` (`tests/qml/QuickSmokeTests.cpp`, cases under `tests/qml/quick`).
- Acceptance/real-hardware scripts: `scripts/acceptance/*.py` (run with `py -3.11 -X utf8 -B -I`); frame-pacing analysis in `scripts/test-frame-pacing.ps1` and `scripts/acceptance/analyze-frame-pacing.py`.
- Tests must use a private data dir / log / cache; set TEMP/TMP only for the child process. GPU, capture-card and console tests need real hardware — don't claim untested hardware passed.
- UI text changes: the translation catalog is `i18n/catalog.json` (zh-CN / zh-TW / en); extract with `scripts/i18n/extract.py` (also scans `src/ui` and the bridge private header).

## Architecture

One real-time GPU enhancement engine shared by every source and sink: local/network video playback, capture cards, screen capture, PS5 (Chiaki) / PC (Moonlight) / Xbox streaming, image & video export, live recording and the virtual camera. Playback, capture, image and video export share the same enhancement logic, colour handling, guidance and reset semantics.

Layers (`include/veyra/<area>` ↔ `src/<area>`):

- **source / media** — FFmpeg decode (D3D12VA, patched), capture backends (DirectShow, Magewell, DeckLink, AverMedia), WASAPI, subtitles. Every input explicitly resolves range/matrix/transfer into one working texture format; the sink does exactly one output conversion.
- **pipeline** — `EnhanceGraph` builds the per-frame D3D12 graph: NR → SR (DLSS / VFX SR / FSR / NIS / RDNA3 NR worker) → AA / colour / beauty / HUD protection, then frame generation after effects (`VfgBackend` CUDA, `VfgAmdDmlBackend` DirectML, DLSS-G, FSR FG, XeSS). `ResetCoordinator` handles explicit resets on seek / PTS discontinuity / capture drop / resize / source switch / pause-resume / device lost. Queues and histories are bounded.
- **guidance** — optical flow / depth / confidence for FG (current→previous, post-SR `workingExtent` pixel units, low-confidence decay).
- **engine** — `EngineController` owns the session (playback, capture, export jobs, live recorder, screenshots, virtual camera, presets). `VideoPresenter` + `sink/PresentSink` present via DXGI with `DisplayLockedPacing` and scanout telemetry.
- **gfx / ngx** — D3D12 device, RAII resources, NGX (direct, no Streamline), adapter/VRR helpers.
- **remoteplay / moonlight / xbox** — streaming clients, each behind its CMake option (remoteplay and xbox are out of scope here).
- **virtualcam** — separate DirectShow module + installer (x86 module via its own Win32 CMake sub-project); GPU NV12 conversion and bounded async readback only while enabled, never blocking the render thread.
- **ui** — Qt/QML front end.

Hard constraints: normal enhancement and export must not add pixel readbacks, per-pass CPU fence waits or unbounded queues. Export, paused single frames and images never use the live-preview frame-drop policy. Capture/video input only has final pixels — estimated flow/depth is not game-native data, and A/B interpolation needs B to actually arrive.

### UI layer

- `apps/veyra-qml/main.cpp` creates the app; `include/veyra/ui/QmlPlayerBridge.h` is the single QML-facing object (`veyra` in QML) — its properties/methods/signals are a stable public interface.
- Implementation is split by domain under `src/ui/bridge/*.cpp` (Playback, Capture, RemotePlay, Enhancement, FrameGeneration, Colour, Subtitles, Recording, Export, Chain, Preferences, Status, View, Hardware); shared private state is in `src/ui/QmlPlayerBridge_p.h`. `src/ui/QmlPlayerBridge.cpp` only does startup/lifecycle/polling — don't pile features back into it. Details: `docs/ARCHITECTURE.md`.
- QML lives in `qml/Veyra/`. `Main.qml` holds the page model: `root.page` is one of `home` (`HomePage`), `min` (`MinimalPage`, the simple/minimal player), `pro` (`ProPage`), `node` (`NodePage`, pro with `nodeMode == 1`), plus export/settings. Pro/Node/Export/Settings are lazy-loaded `Loader`s. Startup page comes from `veyra.initialPage`; the bridge mirrors the current page in `veyra.currentPage` and drives navigation via the `navigate(page)` signal (e.g. opening a file from home navigates before the open so the presenter sees a real window size).
- Dialogs are routed through `DialogHost.qml` / `DialogLayer.qml`; shared look via `Theme.qml` and the `Dialog*` / `Pro*` components. Keep existing `objectName`s — tests and acceptance scripts address controls by them.
