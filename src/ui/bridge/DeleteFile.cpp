// QML bridge: deleting the file being played, with the files that share its name.
#include "../QmlPlayerBridge_p.h"

#include <QPointer>
#include <QThreadPool>

namespace veyra::ui {
namespace {
QString fileKey(const QString& path) { return QDir::cleanPath(QDir::fromNativeSeparators(path)).toCaseFolded(); }

// The file first, then every file of its folder with the same name and another
// extension: 1.mp4 takes 1.nfo and 1.jpg with it, not 1.ko.srt, 10.mp4 or a folder.
QStringList filesSharingName(const QString& path) {
    const QFileInfo main(path);
    QStringList files{QDir::toNativeSeparators(main.absoluteFilePath())};
    const QString base = main.completeBaseName();
    if (base.isEmpty()) return files;   // ".mp4" would match every dot file
    const auto entries = main.absoluteDir().entryInfoList(QDir::Files | QDir::Hidden | QDir::System, QDir::Name);
    for (const auto& info : entries)
        if (!info.suffix().isEmpty() && info.completeBaseName().compare(base, Qt::CaseInsensitive) == 0 &&
            fileKey(info.absoluteFilePath()) != fileKey(files.front()))
            files << QDir::toNativeSeparators(info.absoluteFilePath());
    return files;
}

// Only fixed drives have a Recycle Bin; a share or a USB stick deletes for good. So does
// a drive whose Recycle Bin properties say "remove files immediately" (NukeOnDelete).
bool hasRecycleBin(const QString& path) {
    wchar_t root[MAX_PATH + 1]{};
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    if (!GetVolumePathNameW(native.c_str(), root, MAX_PATH + 1) || GetDriveTypeW(root) != DRIVE_FIXED) return false;
    wchar_t volume[64]{};   // "?\Volume{guid}"
    if (!GetVolumeNameForVolumeMountPointW(root, volume, 64)) return true;
    const std::wstring name = volume;
    const auto open = name.find(L'{'), close = name.find(L'}');
    if (open == std::wstring::npos || close == std::wstring::npos) return true;
    const std::wstring key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\" + name.substr(open, close - open + 1);
    DWORD nuke = 0, size = sizeof(nuke);
    return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), L"NukeOnDelete", RRF_RT_REG_DWORD, nullptr, &nuke, &size) != ERROR_SUCCESS || !nuke;
}

// The engine closes the old source on its own threads after the next one was asked for.
bool waitUntilReleased(const QString& path) {
    const std::wstring native = path.toStdWString();
    for (const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(15);;) {
        const HANDLE file = CreateFileW(native.c_str(), DELETE, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                        nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (file != INVALID_HANDLE_VALUE) { CloseHandle(file); return true; }
        if (GetLastError() != ERROR_SHARING_VIOLATION || std::chrono::steady_clock::now() >= deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
}
}

QString QmlPlayerBridge::deletablePlayingFile() const {
    using T = engine::TransportState;
    const auto s = impl_->engine.snapshot();
    // While the next file is still opening the picture is not the file the key would delete.
    if (!impl_->playlistSession || s.sessionId != impl_->playlistSession || !impl_->liveKind.isEmpty() ||
        s.capture || s.remotePlay || s.transport == T::Opening || !QFileInfo(impl_->playlistPath).isFile())
        return {};
    return impl_->playlistPath;
}

void QmlPlayerBridge::deletePlayingFile() {
    const QString path = deletablePlayingFile();
    if (path.isEmpty()) return;
    const QStringList files = filesSharingName(path);
    deleteFiles(files, !hasRecycleBin(path));
}

void QmlPlayerBridge::deleteFiles(const QStringList& files, bool permanent) {
    if (!playInsteadOf(files)) {
        stopPlayback();
        emit navigate(QStringLiteral("home"));
    }
    veyra::log::info("ui-delete", std::format("delete files={} permanent={}", files.size(), permanent));
    QThreadPool::globalInstance()->start([files, trash = !permanent, self = QPointer<QmlPlayerBridge>(this)] {
        QStringList done, failed;
        bool inUse = false, permanent = false;
        for (const auto& file : files) {
            const bool released = waitUntilReleased(file);
            // moveToTrash never deletes for good itself: a file the Recycle Bin refuses
            // (too big, turned off) is deleted for good here.
            if (released && trash && QFile::moveToTrash(file)) { done << file; continue; }
            if (released && QFile::remove(file)) { done << file; permanent = true; continue; }
            failed << file;
            // Without the video itself, its companion files stay too.
            if (file == files.front()) { inUse = !released; break; }
        }
        QMetaObject::invokeMethod(qApp, [self, files, done, failed, permanent, inUse] {
            if (self) self->filesDeleted(files, done, failed, permanent, inUse);
        }, Qt::QueuedConnection);
    });
}

// The next item of the list, then the next file of the folder, then the ones before.
bool QmlPlayerBridge::playInsteadOf(const QStringList& files) {
    QSet<QString> skip;
    for (const auto& file : files) skip.insert(fileKey(file));
    const int at = impl_->playlist->currentIndex();
    for (const int dir : {1, -1}) {
        for (int row = at + dir; at >= 0 && row >= 0 && row < impl_->playlist->count(); row += dir) {
            const QString path = impl_->playlist->pathAt(row);
            if (skip.contains(fileKey(path)) || media::networkMediaInput(wideOf(path)) || !QFileInfo(path).isFile()) continue;
            if (impl_->playlist->play(row)) return true;
        }
        const QString sibling = adjacentFolderFile(impl_->playlistPath, dir, skip);
        if (!sibling.isEmpty()) { openPath(sibling); return true; }
    }
    return false;
}

void QmlPlayerBridge::filesDeleted(const QStringList& files, const QStringList& done, const QStringList& failed,
                                   bool permanent, bool inUse) {
    veyra::log::info("ui-delete", std::format("deleted={} failed={} permanent={} inUse={}", done.size(), failed.size(), permanent, inUse));
    const QString name = QFileInfo(files.front()).fileName();
    if (done.isEmpty()) {
        emit notice(tr("无法删除，文件可能正在使用或没有权限：%1").arg(name), true);
        return;
    }
    for (const auto& file : done) impl_->playlist->remove(impl_->playlist->indexOfPath(file));
    if (!failed.isEmpty())
        emit notice(tr("部分同名文件无法删除：%1").arg(QFileInfo(failed.front()).fileName()), true);
    else
        emit notice((permanent ? tr("已永久删除 %1（共 %2 个文件）") : tr("已移到回收站：%1（共 %2 个文件）"))
                        .arg(name).arg(done.size()), false);
}
} // namespace veyra::ui
