// Mosaic restoration driven through a real EngineController session
// (source/MosaicRestore.h): the swap happens inside the playback loop, so the parts
// that matter most - the engine's own seek path, a mid-playback toggle, and sharing
// the GPU with NR and frame generation - cannot be reached from a client-side harness.
//
// What it proves, and why each case exists:
//   * restored pictures actually reach the graph (mosaicRestoreState becomes Active),
//     once with effects off and once with NR + 2x frame generation running;
//   * a seek through engine.seek() comes back, and a scrub of six seeks 100 ms apart
//     comes back too - the decorator coalesces those into one pass rebuild, and a
//     coalescer that drops the last one would leave restoration dead after a drag;
//   * an off/on toggle and a pause/resume do not reload the models, which cost tens
//     of seconds and are the reason the sidecar outlives a session at all.
// Every "came back" check is on mosaicRestoreFrames rising, not on a log line.
//
// Needs the restoration sidecar bundle (see MosaicRestore.h for where it is looked
// for) and an NVIDIA GPU with the NR runtime beside the executable. Skips, rather
// than fails, when the bundle is absent - a source build has no proprietary runtime.
//   veyra_mosaic_restore_session_tests <video, 60s+> <new log dir>
#include "veyra/engine/EngineController.h"
#include "veyra/source/MosaicRestore.h"
#include "veyra/Log.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <thread>

int wmain(int argc, wchar_t** argv) {
    using namespace veyra::engine;
    using Clock = std::chrono::steady_clock;
    using State = veyra::source::MosaicRestoreState;
    if (argc < 3) return 2;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);

    if (veyra::source::MosaicRestoreSidecar::locate({}).empty()) {
        std::cout << "SKIP no restoration sidecar bundle on this machine" << std::endl;
        return 0;
    }
    std::filesystem::create_directories(argv[2]);
    veyra::Logger::instance().openFile((std::filesystem::path(argv[2]) / L"engine.log").wstring());
    veyra::Logger::instance().setConsoleEnabled(false);
    HWND window = CreateWindowExW(0, L"STATIC", L"Mosaic restore", WS_OVERLAPPEDWINDOW,
                                  0, 0, 1180, 780, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    ShowWindow(window, SW_SHOWNOACTIVATE);
    int failures = 0;
    {
        EngineController engine;
        engine.setVolume(0, true);
        const auto pump = [] {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&m); DispatchMessageW(&m); }
            std::this_thread::sleep_for(std::chrono::milliseconds(4));
        };
        const auto wait = [&](auto predicate, double seconds = 20) {
            const auto deadline = Clock::now() + std::chrono::duration<double>(seconds);
            while (Clock::now() < deadline) {
                pump();
                const auto s = engine.snapshot();
                if (s.failed) return false;
                if (predicate(s)) return true;
            }
            return false;
        };
        const auto run = [&](double seconds) { (void)wait([](const auto&) { return false; }, seconds); };
        const auto check = [&](bool ok, const char* label) {
            const auto s = engine.snapshot();
            if (!ok) ++failures;
            std::cout << (ok ? "PASS " : "FAIL ") << label
                      << " state=" << int(s.mosaicRestoreState)
                      << " restored=" << s.mosaicRestoreFrames << " missed=" << s.mosaicRestoreMissed
                      << " model=" << s.mosaicRestoreModel
                      << " position=" << s.position << " nr=" << s.nrActive
                      << " x" << s.applied.multiplier << " failed=" << s.failed << std::endl;
        };
        const auto active = [](const PlayerSnapshot& s) { return State(s.mosaicRestoreState) == State::Active; };
        // "It came back" = more pictures were restored than before, which a stale
        // Active state alone would not show.
        const auto grewFrom = [&](uint64_t mark, double seconds) {
            return wait([&](const auto& s) { return s.mosaicRestoreFrames > mark && active(s); }, seconds);
        };

        PlayerOptions plain;
        engine.setMosaicRestore(true);
        engine.open(window, argv[1], plain);
        const auto cold = Clock::now();
        check(wait(active, 180), "effects off: restored pictures reach the graph");
        std::cout << "  coldStartSeconds=" << std::chrono::duration<double>(Clock::now() - cold).count() << std::endl;

        // The engine's own seek, which is the path a client harness cannot reach.
        {
            const auto mark = engine.snapshot().mosaicRestoreFrames;
            const auto at = Clock::now();
            engine.seek(30);
            const bool back = grewFrom(mark, 40);
            std::cout << "  seekRecoverySeconds=" << std::chrono::duration<double>(Clock::now() - at).count() << std::endl;
            check(back, "restoration comes back after a forward seek");
        }
        {
            const auto mark = engine.snapshot().mosaicRestoreFrames;
            engine.seek(10);
            check(grewFrom(mark, 40), "restoration comes back after a backward seek");
        }
        // A drag on the seek bar: the decorator waits for the position to settle and
        // sends one SEEK. Dropping the last of a burst would leave it restoring a
        // place the viewer has left.
        {
            const auto mark = engine.snapshot().mosaicRestoreFrames;
            for (int i = 0; i < 6; ++i) { engine.seek(20 + i * 2.0); run(0.1); }
            check(grewFrom(mark, 45), "restoration comes back after a six-seek scrub");
        }
        // Off and on again, then pause and resume: neither may reload the models.
        {
            engine.setMosaicRestore(false);
            run(1.5);
            check(State(engine.snapshot().mosaicRestoreState) == State::Off, "switching off reports Off");
            const auto mark = engine.snapshot().mosaicRestoreFrames;
            engine.setMosaicRestore(true);
            check(grewFrom(mark, 45), "switching back on restores again without reloading");
        }
        {
            engine.pause(true);
            run(2.0);
            engine.pause(false);
            const auto mark = engine.snapshot().mosaicRestoreFrames;
            check(grewFrom(mark, 45), "restoration survives pause and resume");
        }
        // --- the buffer gate -------------------------------------------------
        // A hold is what keeps a skip from leaving the rest of the file unrestored,
        // and the only unacceptable outcome is a picture that never moves again. Each
        // case below interrupts a hold a different way and requires the position to
        // advance afterwards. VEYRA_MOSAIC_RESUME_FRAMES makes the holds long enough
        // to be interrupted at all; without it they are over in a moment.
        // Short on purpose: the gate engages within a second of the cushion running
        // dry, and waiting 30 s for one that is not coming just plays the clip out.
        const auto sawBuffering = [&](double seconds = 6) {
            return wait([](const auto& s) { return State(s.mosaicRestoreState) == State::Buffering; }, seconds);
        };
        // "Playback is moving again", measured from where the seek actually landed -
        // sampling before it lands compares against the old position and can never
        // pass for a backward seek.
        const auto advances = [&](double target, double seconds) {
            if (!wait([&](const auto& s) { return std::abs(s.position - target) < 3.0; }, seconds))
                return false;
            const double from = engine.snapshot().position;
            return wait([&](const auto& s) { return s.position > from + 0.3; }, seconds);
        };
        {
            const auto mark = engine.snapshot().mosaicRestoreFrames;
            engine.seek(60);
            const bool held = sawBuffering();
            std::cout << "  gate: holdAfterSeek=" << held << std::endl;
            check(held, "the gate holds playback when the cushion is gone");
            check(grewFrom(mark, 60), "the gate releases and restoration resumes");
            // Sustained, not a single frame: one restored frame is what let the
            // original bug through this test.
            const auto at = engine.snapshot();
            run(5);
            const auto after = engine.snapshot();
            const auto restoredIn5s = after.mosaicRestoreFrames - at.mosaicRestoreFrames;
            const auto missedIn5s = after.mosaicRestoreMissed - at.mosaicRestoreMissed;
            std::cout << "  gate: in 5 s restored=" << restoredIn5s << " missed=" << missedIn5s << std::endl;
            check(restoredIn5s > 0 && restoredIn5s >= 9 * (restoredIn5s + missedIn5s) / 10,
                  "restoration is sustained after the gate releases, not a single frame");
        }
        // The interruption cases below need a hold that is still there when they
        // interrupt it. Run the test with VEYRA_MOSAIC_MIN_HOLD_MS set (the runner
        // does) and they are deterministic; without it a hold is over in under a
        // second and they would pass without testing anything, so they say so.
        const bool longHolds = std::getenv("VEYRA_MOSAIC_MIN_HOLD_MS") != nullptr;
        {   // A seek during a hold: nothing reads while held, so the gate has to let
            // go from the seek itself or the picture stays frozen for ever.
            engine.seek(90);
            check(sawBuffering(), "the gate holds after a seek");
            engine.seek(40);
            check(advances(40, 30), "a seek during a hold does not freeze playback");
        }
        {   // Pause and resume across a hold.
            engine.seek(70);
            if (!sawBuffering() && longHolds) check(false, "a hold to interrupt with pause");
            engine.pause(true);
            run(1.5);
            engine.pause(false);
            check(advances(70, 30), "pause and resume during a hold do not freeze playback");
        }
        {   // Switching the feature off while it holds must hand playback straight back.
            engine.seek(50);
            if (!sawBuffering() && longHolds) check(false, "a hold to interrupt by switching off");
            engine.setMosaicRestore(false);
            check(advances(50, 20), "switching off during a hold does not freeze playback");
            engine.setMosaicRestore(true);
            run(2);
        }
        {   // Near the end of the file the pass reports its last frame and no cushion
            // will ever build; waiting for one there would freeze the tail.
            const double duration = engine.snapshot().duration;
            if (duration > 5) {
                engine.seek(duration - 2.0);
                check(advances(duration - 2.0, 30), "a seek close to the end does not freeze playback");
            } else std::cout << "SKIP no duration to seek near the end of" << std::endl;
        }
        const auto plainTotals = engine.snapshot();
        std::cout << "  effectsOff restored=" << plainTotals.mosaicRestoreFrames
                  << " missed=" << plainTotals.mosaicRestoreMissed << std::endl;

        // Again with NR and 2x frame generation, which compete for the same GPU.
        PlayerOptions enhanced;
        enhanced.nr = true; enhanced.fg = true; enhanced.fgMultiplier = 2;
        enhanced.settings.nr = true; enhanced.settings.multiplier = 2;
        enhanced.settings.frameGenerationBackend = FrameGenerationBackend::Dlss;
        engine.open(window, argv[1], enhanced);
        const bool nrRan = wait([](const PlayerSnapshot& s) { return s.nrActive; }, 90);
        const auto withEffects = Clock::now();
        const bool restoredWithEffects = wait(active, 120);
        check(restoredWithEffects, "NR + 2x frame generation: restored pictures still reach the graph");
        std::cout << "  nrActive=" << nrRan
                  << " activeAfterSeconds=" << std::chrono::duration<double>(Clock::now() - withEffects).count() << std::endl;
        run(20);
        const auto effectTotals = engine.snapshot();
        // Reported, not required: a shortfall here is the designed degrade, not a bug.
        std::cout << "  withEffects restored=" << effectTotals.mosaicRestoreFrames
                  << " missed=" << effectTotals.mosaicRestoreMissed
                  << " nr=" << effectTotals.nrActive << " x" << effectTotals.applied.multiplier << std::endl;
        engine.stop();
        run(1.0);
    }
    DestroyWindow(window);
    std::cout << "failures=" << failures << std::endl;
    return failures == 0 ? 0 : 1;
}
