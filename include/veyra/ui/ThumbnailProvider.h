#pragma once

#include <QQuickImageProvider>
#include <QString>

#include <cstdint>
#include <memory>
#include <mutex>

namespace veyra::ui {

// Image.asynchronous keeps demux and software decode off the QML render thread.
// This decoder owns its own FFmpeg context and never reads the playback swapchain.
class ThumbnailProvider final : public QQuickImageProvider {
public:
    ThumbnailProvider();
    ~ThumbnailProvider() override;
    void setSource(const QString& path);
    struct Reader;   // an open demuxer + key-frame decoder
    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override;

private:
    QImage frameAt(const QString& path, int64_t milliseconds);
    static QImage coverArt(const QString& path);
    std::mutex mutex_;
    QString source_;
    std::mutex readerMutex_;
    std::unique_ptr<Reader> reader_;   // kept open between requests
};

} // namespace veyra::ui
