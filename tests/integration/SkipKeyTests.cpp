// Left / Right skips on real playback: veyra_skip_key_tests <video, 100 s or longer> <new folder>.
#include "veyra/Log.h"
#include "veyra/engine/EngineController.h"
#include "veyra/ui/QmlPlayerBridge.h"
#include <QApplication>
#include <QDir>
#include <QKeyEvent>
#include <QTest>
#include <QWindow>
#include <cmath>
#include <cstdio>
#include <filesystem>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() != 3 || QFileInfo::exists(args[2]) || !QDir().mkpath(args[2] + "/profile")) return 2;
    const std::filesystem::path root(args[2].toStdWString());
    veyra::Logger::instance().openFile((root / L"test.log").wstring());
    int failures = 0;
    const auto check = [&](bool ok, const char* name) { failures += !ok; std::printf("%s %s\n", ok ? "PASS" : "FAIL", name); std::fflush(stdout); };
    QWindow video; video.resize(640, 360); video.show();
    veyra::engine::EngineController engine;
    veyra::ui::QmlPlayerBridge bridge(engine, root / L"profile");
    bridge.attachVideoWindow(video.winId());
    bridge.setMuted(true);
    bridge.openPath(QDir::toNativeSeparators(args[1]));
    check(QTest::qWaitFor([&] { const auto s = engine.snapshot(); return s.transport == veyra::engine::TransportState::Playing && s.frames > 2 && bridge.duration() > 99; }, 15000), "the video plays");
    const auto settled = [&] {
        QTest::qWait(60);   // a queued skip starts within a few ms of the last picture
        return QTest::qWaitFor([&] { const auto s = engine.snapshot(); return s.seekRequested == s.seekPresented; }, 5000);
    };
    const auto press = [&](double seconds, bool repeat) {
        QKeyEvent key(QEvent::ShortcutOverride, seconds < 0 ? Qt::Key_Left : Qt::Key_Right, Qt::NoModifier, QString(), repeat);
        QCoreApplication::sendEvent(&video, &key);
        bridge.seekBy(seconds);
    };
    const auto hold = [&](double seconds, int ms) {   // Windows repeats a held key about every 30 ms
        press(seconds, false);
        for (int at = 0; at < ms; at += 30) { QTest::qWait(30); press(seconds, true); }
        return settled();
    };
    const auto from = [&](double seconds) { bridge.seekTo(seconds); return settled(); };
    const auto at = [&] { return engine.snapshot().position; };

    check(from(10), "seek to 10 s");
    for (int i = 0; i < 6; ++i) { press(5, false); QTest::qWait(20); }
    check(settled() && std::abs(at() - 40) < 2, "six quick presses skip 30 s");
    std::printf("  position %.2f\n", at());
    for (int i = 0; i < 4; ++i) { press(-5, false); QTest::qWait(20); }
    check(settled() && std::abs(at() - 20) < 2.5, "four quick presses back skip 20 s");
    std::printf("  position %.2f\n", at());
    press(5, false); QTest::qWait(20); press(5, false); bridge.seekTo(60);
    check(settled() && std::abs(at() - 60) < 2, "a seek elsewhere drops the waiting skip");

    check(from(2), "seek to 2 s");
    auto presented = engine.snapshot().seekPresented;
    check(hold(5, 700) && at() > 17 && at() < 60, "a held key moves on while it is held, not too fast to aim");
    std::printf("  0.7 s held: %.1f s skipped, %llu seeks\n", at() - 2, engine.snapshot().seekPresented - presented);
    bridge.setKeyframeLookup([](double s) { return s > 96 ? -1.0 : std::floor(s / 8) * 8 + 1e-6; });
    check(from(2), "seek to 2 s");
    check(hold(5, 700) && at() > 17 && at() < 65, "a held key steps about as far with key frames");
    std::printf("  0.7 s held, key frames: %.1f s skipped\n", at() - 2);
    check(from(90) && hold(-5, 700) && at() < 70, "a held key goes back over key frames");
    std::printf("  0.7 s held back, key frames: %.1f s skipped\n", 90 - at());
    check(from(3) && hold(-5, 300) && at() < 2, "a held key stops at the beginning");
    bridge.setKeyframeLookup([](double s) { return s < 0 ? -1.0 : std::floor(s) + 1e-6; });
    check(from(12) && hold(-5, 900) && engine.snapshot().seekTarget == 0, "a held key reaches the beginning past close key frames");
    const auto session = engine.snapshot().sessionId;
    const double end = bridge.duration();
    check(from(end - 15) && hold(5, 1000) && engine.snapshot().sessionId == session &&
          engine.snapshot().transport == veyra::engine::TransportState::Playing && at() > end - 11, "a held key stops before the end");
    std::printf("  held at the end: %.1f of %.1f s\n", at(), end);
    QDir().mkpath(args[2] + "/media");
    QFile::copy(args[1], args[2] + "/media/a.mp4"); QFile::copy(args[1], args[2] + "/media/b.mp4");
    const auto opened = [&](uint64_t before) { return QTest::qWaitFor([&] { const auto s = engine.snapshot(); return s.sessionId > before && s.transport == veyra::engine::TransportState::Playing && s.frames > 2 && bridge.duration() > 99; }, 15000); };
    bridge.openPath(QDir::toNativeSeparators(args[2] + "/media/a.mp4"));
    check(opened(session), "the first file of a folder plays");
    press(5, false); settled();
    const auto first = engine.snapshot().sessionId;
    check(bridge.playAdjacentTrack(1) && opened(first), "the next file plays");
    for (int i = 0; i < 10; ++i) { press(5, true); QTest::qWait(30); }
    check(engine.snapshot().seekRequested == 0, "a key held on from the last file does not skip in this one");
    press(5, false);
    check(settled() && at() > 4.9, "a new press does");
    std::printf("SKIP failures=%d\n", failures);
    return failures ? 1 : 0;
}
