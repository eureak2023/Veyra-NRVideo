#pragma once

#include <QQuickImageProvider>
#include <QString>

#include <cstdint>
#include <memory>
#include <mutex>
#include <vector>

namespace veyra::ui {

// Key-frame times of the playing source, as the thumbnail reader's demuxer has
// indexed them (MKV cues after its first seek, MP4 sample tables at open).
// Seekbar dragging seeks to these: a key-frame target decodes one frame instead
// of the whole GOP. Shared with the bridge, so it outlives either owner.
class KeyframeIndex {
public:
    void reset(const QString& path);
    void set(const QString& path, std::vector<int64_t> microseconds);
    // The key frame at or before seconds (timeline seconds, container start
    // subtracted), or a negative value when the index has nothing for it.
    double atOrBefore(double seconds) const;
    // The key frame closest to seconds on either side, for a skip that should
    // land near where it was aimed rather than always before or always after it.
    double nearest(double seconds) const;
private:
    mutable std::mutex mutex_;
    QString path_;
    std::vector<int64_t> microseconds_;   // sorted
};

// Image.asynchronous keeps demux and software decode off the QML render thread.
// This decoder owns its own FFmpeg context and never reads the playback swapchain.
class ThumbnailProvider final : public QQuickImageProvider {
public:
    ThumbnailProvider();
    ~ThumbnailProvider() override;
    void setSource(const QString& path);
    std::shared_ptr<KeyframeIndex> keyframes() const { return keyframes_; }
    struct Reader;   // an open demuxer + key-frame decoder
    QImage requestImage(const QString& id, QSize* size, const QSize& requestedSize) override;

private:
    QImage frameAt(const QString& path, int64_t milliseconds);
    void publishKeyframes(Reader& reader);
    void primeKeyframes(const QString& path);
    static QImage coverArt(const QString& path);
    std::mutex mutex_;
    QString source_;
    std::mutex readerMutex_;
    std::unique_ptr<Reader> reader_;   // kept open between requests
    std::shared_ptr<KeyframeIndex> keyframes_ = std::make_shared<KeyframeIndex>();
};

} // namespace veyra::ui
