// Delete key and PgUp / PgDn on real playback: veyra_delete_file_tests <video> <new folder> [--asks].
// A folder on a drive with a Recycle Bin uses it; a network path (\\localhost\...) or a
// drive set to remove files immediately (--asks) asks first and deletes for good. Both must leave the same files behind.
#include "veyra/Log.h"
#include "veyra/engine/EngineController.h"
#include "veyra/ui/PlaylistModel.h"
#include "veyra/ui/QmlPlayerBridge.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTest>
#include <QWindow>
#include <cstdio>
#include <filesystem>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() < 3 || QFileInfo::exists(args[2])) return 2;
    const QString root = QDir::fromNativeSeparators(args[2]);
    if (!QDir().mkpath(root + "/media/b.folder") || !QDir().mkpath(root + "/profile")) return 2;
    veyra::Logger::instance().openFile((std::filesystem::path(root.toStdWString()) / L"test.log").wstring());
    int checks = 0, failures = 0;
    const auto check = [&](bool ok, const char* name) { ++checks; failures += !ok; std::printf("%s %s\n", ok ? "PASS" : "FAIL", name); std::fflush(stdout); };
    const auto file = [&](const char* name) { return root + "/media/" + QString::fromUtf8(name); };
    for (const char* name : {"a.mp4", "aa.mp4", "b.mkv", "b.mp4", "c.mp4"}) if (!QFile::copy(args[1], file(name))) return 2;
    for (const char* name : {"a.nfo", "a.JPG", "a.ko.srt", "b.png", "c.txt"}) { QFile f(file(name)); if (!f.open(QIODevice::WriteOnly)) return 2; f.write("x"); }

    QWindow video; video.resize(320, 180); video.show();
    veyra::engine::EngineController engine;
    veyra::ui::QmlPlayerBridge bridge(engine, std::filesystem::path((root + "/profile").toStdWString()));
    bridge.attachVideoWindow(video.winId());
    bridge.setMuted(true);
    auto* playlist = qobject_cast<veyra::ui::PlaylistModel*>(bridge.playlist());
    QStringList asked; QString page;
    QObject::connect(&bridge, &veyra::ui::QmlPlayerBridge::permanentDeleteRequested, [&](const QStringList& names) { asked = names; });
    QObject::connect(&bridge, &veyra::ui::QmlPlayerBridge::navigate, [&](const QString& to) { page = to; });
    const auto playing = [&](const char* name) {
        return QTest::qWaitFor([&] {
            const auto s = engine.snapshot();
            return !playlist->busy() && s.transport == veyra::engine::TransportState::Playing && s.frames > 2 &&
                   playlist->pathAt(playlist->currentIndex()).endsWith(QString("/") + name);
        }, 15000);
    };
    const auto gone = [&](std::initializer_list<const char*> names) {
        return QTest::qWaitFor([&] { return std::ranges::none_of(names, [&](const char* n) { return QFileInfo::exists(file(n)); }); }, 17000);
    };
    const bool network = root.startsWith("//") || args.contains("--asks");
    const auto remove = [&](int expected) {
        asked.clear();
        bridge.deletePlayingFile();
        if (!network) { check(asked.isEmpty(), "Recycle Bin: no question"); return; }
        check(asked.size() == expected && QFileInfo::exists(file(asked.value(0).toUtf8())), "network: asks with every name and deletes nothing yet");
        bridge.confirmPermanentDelete();
    };

    bridge.openPath(QDir::toNativeSeparators(file("a.mp4")));
    check(playing("a.mp4"), "a.mp4 plays");
    check(bridge.playAdjacentTrack(1) && playing("aa.mp4"), "PgDn goes to the next file of the folder");
    check(bridge.playAdjacentTrack(1) && playing("b.mkv"), "PgDn at the end of the list goes on with the folder");
    check(bridge.playAdjacentTrack(-1) && playing("aa.mp4"), "PgUp goes back");
    check(bridge.playAdjacentTrack(-1) && playing("a.mp4"), "PgUp goes back to the first file");
    check(QDir(root + "/media").entryList(QDir::Files).size() == 10, "PgUp / PgDn delete nothing");

    if (network) {
        bridge.deletePlayingFile(); bridge.cancelPermanentDelete(); bridge.confirmPermanentDelete(); QTest::qWait(500);
        check(QFileInfo::exists(file("a.mp4")) && playing("a.mp4"), "cancel keeps the file and playback");
    }
    remove(3);
    bridge.deletePlayingFile(); bridge.cancelPermanentDelete();   // the next file is still opening
    check(playing("aa.mp4"), "the next item of the list plays after delete");
    check(gone({"a.mp4", "a.nfo", "a.JPG"}), "a.mp4, a.nfo and a.JPG are deleted");
    check(QFileInfo::exists(file("aa.mp4")) && QFileInfo::exists(file("a.ko.srt")), "other names stay, also when Delete is pressed twice");
    check(QTest::qWaitFor([&] { return playlist->indexOfPath(file("a.mp4")) < 0; }, 3000), "deleted file leaves the list");
    const auto recent = bridge.recentFiles();
    check(std::ranges::none_of(recent, [](const QVariant& v) { return v.toMap().value("path").toString().endsWith("\\a.mp4"); }), "deleted file leaves the recent files");
    remove(1);
    check(playing("b.mkv") && gone({"aa.mp4"}), "aa.mp4 deleted, b.mkv plays");
    remove(3);
    check(playing("c.mp4"), "same-name b.mp4 is not chosen as the next file");
    check(gone({"b.mkv", "b.mp4", "b.png"}) && QFileInfo(file("b.folder")).isDir(), "both b videos and b.png deleted, folder b.folder stays");
    remove(2);
    check(gone({"c.mp4", "c.txt"}) && page == "home" && !playlist->count(), "last file deleted, playback stops and Home opens");
    check(QDir(root + "/media").entryList(QDir::Files) == QStringList{"a.ko.srt"}, "only a.ko.srt is left");
    check(bridge.lastSource().isEmpty(), "Home does not offer to resume the deleted file");
    if (network) {
        // The question is open while playback moves on, first to another file, then to one of the listed files.
        for (const char* name : {"d.mkv", "d.mp4", "e.mp4"}) QFile::copy(args[1], file(name));
        bridge.openPath(QDir::toNativeSeparators(file("d.mkv")));
        check(playing("d.mkv"), "d.mkv plays");
        bridge.deletePlayingFile();
        check(bridge.playAdjacentTrack(1) && playing("d.mp4"), "playback moves to d.mp4 while the question is open");
        bridge.confirmPermanentDelete();
        check(gone({"d.mkv", "d.mp4"}) && playing("e.mp4"), "both d videos deleted, e.mp4 plays");
        QFile::copy(args[1], file("f.mp4"));
        bridge.deletePlayingFile();
        check(bridge.playAdjacentTrack(1) && playing("f.mp4"), "playback moves to f.mp4 while the question is open");
        const auto session = engine.snapshot().sessionId;
        bridge.confirmPermanentDelete();
        check(gone({"e.mp4"}) && playing("f.mp4") && engine.snapshot().sessionId == session, "e.mp4 deleted, f.mp4 plays on undisturbed");
        bridge.deletePlayingFile(); bridge.confirmPermanentDelete();
        check(gone({"f.mp4"}), "f.mp4 deleted");
    }
    bridge.deletePlayingFile(); QTest::qWait(300);
    check(QFileInfo::exists(file("a.ko.srt")), "Delete with nothing playing does nothing");
    std::printf("DELETE checks=%d failures=%d\n", checks, failures);
    return failures ? 1 : 0;
}
