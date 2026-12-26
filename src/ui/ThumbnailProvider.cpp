#include "veyra/ui/ThumbnailProvider.h"

#include <QFileInfo>
#include <QImage>

#include "veyra/engine/PosterFrame.h"
#include "veyra/Log.h"

#include <format>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/avutil.h>
#include <libavutil/pixdesc.h>
}

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <thread>
#include <vector>

namespace veyra::ui {
namespace {
AVPixelFormat softwareFormat(AVCodecContext*, const AVPixelFormat* formats) {
    for (const AVPixelFormat* format = formats; *format != AV_PIX_FMT_NONE; ++format) {
        const AVPixFmtDescriptor* desc = av_pix_fmt_desc_get(*format);
        if (desc && !(desc->flags & AV_PIX_FMT_FLAG_HWACCEL)) return *format;
    }
    return AV_PIX_FMT_NONE;
}
} // namespace

ThumbnailProvider::ThumbnailProvider() : QQuickImageProvider(QQuickImageProvider::Image) {}

void ThumbnailProvider::setSource(const QString& path) {
    bool changed = false;
    {
        std::lock_guard lock(mutex_);
        changed = source_ != path;
        source_ = path;
    }
    keyframes_->reset(path);
    if (changed) primeKeyframes(path);
}

void KeyframeIndex::reset(const QString& path) {
    std::lock_guard lock(mutex_);
    if (path_ == path) return;
    path_ = path;
    microseconds_.clear();
}

void KeyframeIndex::set(const QString& path, std::vector<int64_t> microseconds) {
    std::lock_guard lock(mutex_);
    if (path_ != path) return;   // the source changed while the reader was busy
    microseconds_ = std::move(microseconds);
}

double KeyframeIndex::nearest(double seconds) const {
    if (!(seconds >= 0)) return -1;
    const auto target = int64_t(seconds * 1000000.0);
    std::lock_guard lock(mutex_);
    if (microseconds_.size() < 2 || target > microseconds_.back()) return -1;
    auto it = std::upper_bound(microseconds_.begin(), microseconds_.end(), target);
    if (it == microseconds_.begin()) return -1;
    const int64_t before = *std::prev(it);
    // The key frame after the target is the closer one once the target is past
    // the middle of the pair. Asking only for the one before means a skip is
    // always short of where it was aimed by up to a whole GOP, and asking from
    // half a step ahead - which is what this replaced - means it always
    // overshoots: a 10 s skip measured 16 s on a 4 s GOP.
    const int64_t pick = it != microseconds_.end() && *it - target < target - before ? *it : before;
    // One microsecond past the key frame: the engine's backward demux seek still
    // lands on it, and its picture is not discarded as "before the target".
    return double(pick + 1) / 1000000.0;
}

double KeyframeIndex::atOrBefore(double seconds) const {
    if (!(seconds >= 0)) return -1;
    const auto target = int64_t(seconds * 1000000.0);
    std::lock_guard lock(mutex_);
    // Only inside the indexed range: past the last entry the index may simply
    // not have reached that part of the file yet.
    if (microseconds_.size() < 2 || target > microseconds_.back()) return -1;
    auto it = std::upper_bound(microseconds_.begin(), microseconds_.end(), target);
    if (it == microseconds_.begin()) return -1;
    // One microsecond past the key frame: the engine's backward demux seek still
    // lands on it, and its picture is not discarded as "before the target".
    return double(*std::prev(it) + 1) / 1000000.0;
}

// Ids:  "<gen>/<ms>"                   a frame of the playing source
//       "cover/<gen>"                   the playing source's embedded cover art
//       "file/<gen>/<base64url>/<ms>"   a frame of any file (export queue rows)
QImage ThumbnailProvider::requestImage(const QString& id, QSize* size, const QSize&) {
    if (size) *size = {};
    QString path;
    {
        std::lock_guard lock(mutex_);
        path = source_;
    }
    QImage result;
    if (id.startsWith(QLatin1String("cover/"))) {
        result = coverArt(path);
        // No cover: a transparent pixel, so the plate stays black without the
        // image element reporting a provider failure for every file.
        if (result.isNull()) { result = QImage(1, 1, QImage::Format_ARGB32); result.fill(Qt::transparent); }
    } else if (id.startsWith(QLatin1String("file/"))) {
        bool ok = false;
        const int64_t ms = id.section(QLatin1Char('/'), 3, 3).toLongLong(&ok);
        const QString file = QString::fromUtf8(QByteArray::fromBase64(id.section(QLatin1Char('/'), 2, 2).toLatin1(),
                                                                      QByteArray::Base64UrlEncoding));
        if (ok && ms >= 0 && !file.isEmpty()) result = frameAt(file, ms);
    } else {
        bool validTime = false;
        const int64_t milliseconds = id.section(QLatin1Char('/'), 1, 1).toLongLong(&validTime);
        if (!path.isEmpty() && validTime && milliseconds >= 0) result = frameAt(path, milliseconds);
    }
    if (size) *size = result.size();
    return result;
}

// The attached picture a container carries (MP4 covr / ID3 APIC, and MKV
// image attachments, which FFmpeg exposes the same way). Decoded with FFmpeg so
// no Qt image plugin is involved. Empty when the file has none: the bar then
// stays black rather than showing a stand-in.
QImage ThumbnailProvider::coverArt(const QString& path) {
    QImage result;
    if (path.isEmpty()) return result;
    AVFormatContext* format = nullptr;
    AVCodecContext* decoder = nullptr;
    AVFrame* frame = nullptr;
    const QByteArray encodedPath = path.toUtf8();
    if (avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) < 0) return result;
    for (unsigned i = 0; i < format->nb_streams && result.isNull(); ++i) {
        AVStream* stream = format->streams[i];
        if (!(stream->disposition & AV_DISPOSITION_ATTACHED_PIC) || stream->attached_pic.size <= 0) continue;
        const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
        // The bundled FFmpeg carries no PNG decoder: Qt reads the attached bytes
        // itself (PNG is built into QtGui; JPEG when the image plugin is present).
        const auto fromBytes = [&]() {
            QImage image = QImage::fromData(stream->attached_pic.data, stream->attached_pic.size);
            if (!image.isNull()) result = image.scaled(160, 160, Qt::KeepAspectRatio, Qt::SmoothTransformation);
            veyra::log::info("thumb-cover", std::format("stream={} qt-decoded={}", i, !result.isNull()));
        };
        if (!codec) { fromBytes(); continue; }
        decoder = avcodec_alloc_context3(codec);
        frame = av_frame_alloc();
        if (decoder) decoder->thread_count = 1;   // one picture: no frame threading to wait on
        int received = -1;
        if (decoder && frame && avcodec_parameters_to_context(decoder, stream->codecpar) >= 0 &&
            avcodec_open2(decoder, codec, nullptr) >= 0 &&
            avcodec_send_packet(decoder, &stream->attached_pic) >= 0) {
            // Drain: a single-picture decoder may hold its frame until the end of stream.
            received = avcodec_receive_frame(decoder, frame);
            if (received == AVERROR(EAGAIN)) { avcodec_send_packet(decoder, nullptr); received = avcodec_receive_frame(decoder, frame); }
        }
        veyra::log::info("thumb-cover", std::format("stream={} codec={} decoded={}", i, codec->name, received >= 0));
        if (received < 0) fromBytes();
        else {
            std::vector<uint8_t> rgba;
            uint32_t width = 0, height = 0;
            if (engine::makePosterFrame(frame, 160, 160, rgba, width, height))
                result = QImage(rgba.data(), int(width), int(height), int(width * 4), QImage::Format_RGBA8888).copy();
        }
        av_frame_free(&frame);
        avcodec_free_context(&decoder);
    }
    avformat_close_input(&format);
    return result;
}

// One demuxer + decoder per source, kept open between hover requests: opening
// a file (and probing its streams) per thumbnail costs hundreds of ms on a
// network share and competes with playback for the same link.
struct ThumbnailProvider::Reader {
    QString path;
    AVFormatContext* format = nullptr;
    AVCodecContext* decoder = nullptr;
    AVPacket* packet = nullptr;
    AVFrame* frame = nullptr;
    int streamIndex = -1;
    int indexedEntries = -1;   // index size the key-frame list was last built from
    ~Reader() {
        av_frame_free(&frame);
        av_packet_free(&packet);
        avcodec_free_context(&decoder);
        avformat_close_input(&format);
    }
    bool open(const QString& file) {
        path = file;
        const QByteArray encodedPath = file.toUtf8();
        if (avformat_open_input(&format, encodedPath.constData(), nullptr, nullptr) < 0) return false;
        if (avformat_find_stream_info(format, nullptr) < 0) return false;
        streamIndex = av_find_best_stream(format, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (streamIndex < 0) return false;
        // Only the video stream is read: audio/subtitle packets are skipped by the demuxer.
        for (unsigned i = 0; i < format->nb_streams; ++i)
            if (int(i) != streamIndex) format->streams[i]->discard = AVDISCARD_ALL;
        AVStream* stream = format->streams[streamIndex];
        const AVCodec* codec = avcodec_find_decoder(stream->codecpar->codec_id);
        if (!codec) return false;
        decoder = avcodec_alloc_context3(codec);
        if (!decoder || avcodec_parameters_to_context(decoder, stream->codecpar) < 0) return false;
        decoder->get_format = softwareFormat;
        // A key frame is enough for a 144x81 preview: non-key frames are never
        // decoded, and two slice threads keep the CPU free for playback.
        decoder->skip_frame = AVDISCARD_NONKEY;
        decoder->thread_count = 2;
        decoder->thread_type = FF_THREAD_SLICE;
        if (avcodec_open2(decoder, codec, nullptr) < 0) return false;
        packet = av_packet_alloc();
        frame = av_frame_alloc();
        return packet && frame;
    }
};

ThumbnailProvider::~ThumbnailProvider() = default;

namespace {
// The key frame at or before the target: the first picture the decoder gives.
bool decodeFirstFrame(ThumbnailProvider::Reader& r, int64_t target) {
    if (av_seek_frame(r.format, r.streamIndex, target, AVSEEK_FLAG_BACKWARD) < 0) return false;
    avcodec_flush_buffers(r.decoder);
    bool got = false;
    for (int n = 0; n < 240 && !got && av_read_frame(r.format, r.packet) >= 0; ++n) {
        if (r.packet->stream_index == r.streamIndex && avcodec_send_packet(r.decoder, r.packet) >= 0)
            got = avcodec_receive_frame(r.decoder, r.frame) >= 0;
        av_packet_unref(r.packet);
    }
    if (!got && avcodec_send_packet(r.decoder, nullptr) >= 0)   // drain a decoder that holds its frame
        got = avcodec_receive_frame(r.decoder, r.frame) >= 0;
    return got;
}

QImage thumbnailFrom(ThumbnailProvider::Reader& r, int64_t milliseconds) {
    AVStream* stream = r.format->streams[r.streamIndex];
    const int64_t target = av_rescale_q(milliseconds, AVRational{1, 1000}, stream->time_base) +
        (stream->start_time == AV_NOPTS_VALUE ? 0 : stream->start_time);
    bool got = decodeFirstFrame(r, target);
    if (!got && r.decoder->skip_frame != AVDISCARD_DEFAULT) {
        // A stream without flagged key frames: decode normally from now on.
        r.decoder->skip_frame = AVDISCARD_DEFAULT;
        got = decodeFirstFrame(r, target);
    }
    QImage result;
    if (got && r.frame->width > 0 && r.frame->height > 0) {
        std::vector<uint8_t> rgba;
        uint32_t width = 0, height = 0;
        if (engine::makePosterFrame(r.frame, 144, 81, rgba, width, height))
            result = QImage(rgba.data(), int(width), int(height), int(width * 4), QImage::Format_RGBA8888).copy();
    }
    av_frame_unref(r.frame);
    avcodec_flush_buffers(r.decoder);
    return result;
}
} // namespace

namespace {
// The container's key-frame times, on the engine timeline: engine timestamps
// subtract the container start (MediaFileSource framePts).
std::vector<int64_t> keyframeTimes(const AVFormatContext* format, AVStream* stream) {
    const int count = avformat_index_get_entries_count(stream);
    const int64_t startUs = format->start_time == AV_NOPTS_VALUE ? 0 : format->start_time;
    std::vector<int64_t> keyframes;
    keyframes.reserve(size_t(count));
    for (int i = 0; i < count; ++i) {
        const AVIndexEntry* entry = avformat_index_get_entry(stream, i);
        if (!entry || !(entry->flags & AVINDEX_KEYFRAME) || entry->timestamp == AV_NOPTS_VALUE) continue;
        const int64_t us = av_rescale_q(entry->timestamp, stream->time_base, AV_TIME_BASE_Q) - startUs;
        if (us >= 0) keyframes.push_back(us);
    }
    std::sort(keyframes.begin(), keyframes.end());
    keyframes.erase(std::unique(keyframes.begin(), keyframes.end()), keyframes.end());
    return keyframes;
}
} // namespace

void ThumbnailProvider::publishKeyframes(Reader& r) {
    AVStream* stream = r.format->streams[r.streamIndex];
    const int count = avformat_index_get_entries_count(stream);
    if (count == r.indexedEntries) return;
    r.indexedEntries = count;
    std::vector<int64_t> keyframes = keyframeTimes(r.format, stream);
    veyra::log::info("thumb-keyframes", std::format("entries={} keyframes={}", count, keyframes.size()));
    keyframes_->set(r.path, std::move(keyframes));
}

// The index used to appear only once a thumbnail had been drawn, so a skip could
// not land on a key frame until the seek bar had been touched: both the held-key
// snap and "jump to key frame" were there and inert for a whole session of plain
// skipping. Priming it costs one file open on a worker and decodes nothing.
void ThumbnailProvider::primeKeyframes(const QString& path) {
    if (path.isEmpty()) return;
    std::thread([index = keyframes_, path] {
        // A stream would pay for a second connection and carries no index
        // anyway. Off the caller's thread: on a network share even this stat
        // blocks, and the caller is the UI thread.
        if (!QFileInfo::exists(path)) return;
        const auto started = std::chrono::steady_clock::now();
        Reader reader;
        if (!reader.open(path)) return;
        AVStream* stream = reader.format->streams[reader.streamIndex];
        // Matroska defers its Cues, and asking for the entry count is not what
        // makes it read them - a seek is. It opens holding one entry, not zero,
        // so this cannot be skipped on "the index is already there": measured on
        // a 180 s clip, 1 key frame before the seek against the file's own 45.
        // MP4 carries its sample tables, where the seek costs an I/O seek.
        av_seek_frame(reader.format, reader.streamIndex, 0, AVSEEK_FLAG_BACKWARD);
        std::vector<int64_t> keyframes = keyframeTimes(reader.format, stream);
        veyra::log::info("thumb-keyframes", std::format("primed keyframes={} elapsedMs={:.1f}",
            keyframes.size(),
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count()));
        index->set(path, std::move(keyframes));   // dropped if the source moved on
    }).detach();
}

QImage ThumbnailProvider::frameAt(const QString& path, int64_t milliseconds) {
    bool playing = false;
    {
        std::lock_guard lock(mutex_);
        playing = path == source_;
    }
    if (!playing) {   // export queue rows: a one-off reader, the playing source's stays open
        Reader reader;
        return reader.open(path) ? thumbnailFrom(reader, milliseconds) : QImage();
    }
    std::lock_guard lock(readerMutex_);
    const auto started = std::chrono::steady_clock::now();
    const bool opened = !reader_ || reader_->path != path;
    if (opened) {
        reader_.reset();
        auto reader = std::make_unique<Reader>();
        if (!reader->open(path)) return {};
        reader_ = std::move(reader);
    }
    QImage result = thumbnailFrom(*reader_, milliseconds);
    publishKeyframes(*reader_);
    if (result.isNull()) reader_.reset();   // reopened next time rather than reused broken
    veyra::log::info("thumb-frame", std::format("ms={} opened={} ok={} elapsedMs={:.1f}", milliseconds, opened,
        !result.isNull(), std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count()));
    return result;
}

} // namespace veyra::ui
