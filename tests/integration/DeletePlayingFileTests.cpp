// Delete key and PgUp / PgDn on real playback: veyra_delete_file_tests <video> <new folder>.
// A drive with a Recycle Bin uses it; elsewhere, for example on a network path
// (\\localhost\\...), the files are deleted for good. Neither asks.
#include "veyra/Log.h"
#include "veyra/engine/EngineController.h"
#include "veyra/ui/PlaylistModel.h"
#include "veyra/ui/QmlPlayerBridge.h"
#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTest>
#include <QWindow>
#include <cstdio>
#include <filesystem>

int main(int argc, char** argv) {
    QApplication app(argc, argv);
    const QStringList args = QCoreApplication::arguments();
    if (args.size() != 3 || QFileInfo::exists(args[2])) return 2;
    const QString root = QDir::fromNativeSeparators(args[2]);
    if (!QDir().mkpath(root + "/media/b.folder") || !QDir().mkpath(root + "/profile")) return 2;
    veyra::Logger::instance().openFile((std::filesystem::path(root.toStdWString()) / L"test.log").wstring());
    int checks = 0, failures = 0;
    const auto check = [&](bool ok, const char* name) { ++checks; failures += !ok; std::printf("%s %s\n", ok ? "PASS" : "FAIL", name); std::fflush(stdout); };
    const auto file = [&](const char* name) { return root + "/media/" + QString::fromUtf8(name); };
    for (const char* name : {"a.mp4", "aa.mp4", "b.mkv", "b.mp4", "c.mp4"}) if (!QFile::copy(args[1], file(name))) return 2;
    for (const char* name : {"a.nfo", "a.JPG", "a.ko.srt", "b.png", "c.txt"}) { QFile f(file(name)); if (!f.open(QIODevice::WriteOnly)) return 2; f.write("x"); }

    // Viewing history as an older build left it.
    {
        const QString a = QDir::toNativeSeparators(file("a.mp4"));
        const QJsonObject last{{"kind", "file"}, {"label", a}};
        const QJsonObject positions{{a, QJsonObject{{"at", 20.0}, {"t", 1}}}};
        QFile f(root + "/profile/qml-preferences.v1.json");
        if (!f.open(QIODevice::WriteOnly)) return 2;
        f.write(QJsonDocument(QJsonObject{{"positions", positions}, {"lastSource", last}, {"rememberPosition", true}, {"autoResume", true}, {"volume", 40}}).toJson());
    }
    QWindow video; video.resize(320, 180); video.show();
    veyra::engine::EngineController engine;
    veyra::ui::QmlPlayerBridge bridge(engine, std::filesystem::path((root + "/profile").toStdWString()));
    bridge.attachVideoWindow(video.winId());
    bridge.setMuted(true);
    auto* playlist = qobject_cast<veyra::ui::PlaylistModel*>(bridge.playlist());
    QString page;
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

    const auto traces = [&] {   // files of the profile that name a video
        QStringList found;
        auto entries = QDir(root + "/profile").entryInfoList(QDir::Files | QDir::Hidden);
        for (const auto& info : entries) {
            QFile f(info.filePath());
            if (f.open(QIODevice::ReadOnly)) { const auto bytes = f.readAll(); if (bytes.contains(".mp4") || bytes.contains(".mkv")) found << info.fileName(); }
        }
        return found;
    };
    check(traces().isEmpty() && bridge.lastSource().isEmpty(), "history of an older build is removed on start");
    bridge.openPath(QDir::toNativeSeparators(file("a.mp4")));
    check(playing("a.mp4"), "a.mp4 plays");
    check(engine.snapshot().position < 10, "a.mp4 starts from the beginning, not from the old position");
    bridge.seekTo(20);
    check(QTest::qWaitFor([&] { return engine.snapshot().position > 19; }, 8000), "a.mp4 is watched up to 20 s");
    check(bridge.playAdjacentTrack(1) && playing("aa.mp4"), "PgDn goes to the next file of the folder");
    check(bridge.playAdjacentTrack(1) && playing("b.mkv"), "PgDn at the end of the list goes on with the folder");
    check(bridge.playAdjacentTrack(-1) && playing("aa.mp4"), "PgUp goes back");
    check(bridge.playAdjacentTrack(-1) && playing("a.mp4"), "PgUp goes back to the first file");
    check(engine.snapshot().position < 10, "a.mp4 opened again starts from the beginning");
    check(playlist->count() == 3 && playlist->save() && traces().isEmpty() && bridge.lastSource().isEmpty(),
          "nothing in the profile names the videos that were played");
    {
        QFile log(root + "/test.log");
        const bool opened = log.open(QIODevice::ReadOnly);
        const auto bytes = log.readAll();
        check(opened && bytes.contains("scan file=*") && !bytes.contains("aa.mp4") && !bytes.contains("b.mkv"), "the log does not name the videos that were played");
    }
    check(QDir(root + "/media").entryList(QDir::Files).size() == 10, "PgUp / PgDn delete nothing");

    bridge.deletePlayingFile();
    bridge.deletePlayingFile();   // the next file is still opening
    check(playing("aa.mp4"), "the next item of the list plays after delete");
    check(gone({"a.mp4", "a.nfo", "a.JPG"}), "a.mp4, a.nfo and a.JPG are deleted");
    check(QFileInfo::exists(file("aa.mp4")) && QFileInfo::exists(file("a.ko.srt")), "other names stay, also when Delete is pressed twice");
    check(QTest::qWaitFor([&] { return playlist->indexOfPath(file("a.mp4")) < 0; }, 3000), "deleted file leaves the list");
    bridge.deletePlayingFile();
    check(playing("b.mkv") && gone({"aa.mp4"}), "aa.mp4 deleted, b.mkv plays");
    bridge.deletePlayingFile();
    check(playing("c.mp4"), "same-name b.mp4 is not chosen as the next file");
    check(gone({"b.mkv", "b.mp4", "b.png"}) && QFileInfo(file("b.folder")).isDir(), "both b videos and b.png deleted, folder b.folder stays");
    bridge.deletePlayingFile();
    check(gone({"c.mp4", "c.txt"}) && page == "min" && !playlist->count(), "last file deleted, playback stops on the simple page");
    check(QDir(root + "/media").entryList(QDir::Files) == QStringList{"a.ko.srt"}, "only a.ko.srt is left");
    check(bridge.lastSource().isEmpty(), "the deleted file is not kept as the last source");
    bridge.deletePlayingFile(); QTest::qWait(300);
    check(QFileInfo::exists(file("a.ko.srt")), "Delete with nothing playing does nothing");
    std::printf("DELETE checks=%d failures=%d\n", checks, failures);
    return failures ? 1 : 0;
}
