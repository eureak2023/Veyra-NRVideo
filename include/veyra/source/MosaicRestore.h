#pragma once

// MosaicRestore - real-time mosaic (pixelation) removal for local video files.
//
// The restorer is a neural pipeline (detector + BasicVSR++ restoration, run on
// TensorRT by the "jasna" engine). It is Python/PyTorch and cannot run inside this
// process, so it lives in a long-lived sidecar executable that we drive over pipes:
// it opens the SAME file on its own, restores frames and streams them back as packed
// RGB24 with their container timestamps. Veyra keeps everything else - demux, audio,
// the clock, subtitles, seek - and only swaps the picture.
//
// Why this shape, and not a pipeline pass:
//
//   * The engine's hard constraint is no pixel readbacks and no per-pass CPU fence
//     waits. A restorer that needs the decoded picture on the CPU would break it.
//     Letting the sidecar decode the file itself costs a second decode but keeps the
//     GPU path untouched - and decode was never the bottleneck for this workload.
//   * The swap therefore happens at the SOURCE, as a decorator around the file
//     source (MosaicRestoreSource). Everything downstream - NR, SR, colour, frame
//     generation, overlays, export of the live picture - sees an ordinary frame and
//     needs no change at all.
//   * Restored frames are handed over as NV12, converted on the reader thread. The
//     graph's ingress already accepts a CPU NV12 frame and a D3D12VA/D3D11VA surface
//     interchangeably from one frame to the next (EnhanceGraph.cpp picks the SRV slot
//     per frame from frame->format), so hardware decode stays on and the graph is
//     never rebuilt: a restored frame and an original frame differ only in which
//     ingress branch uploads them.
//
// Degrade, never stall: if the restored frame for the displayed timestamp has not
// arrived, the original frame is passed through unchanged. That is the whole failure
// policy - a missing sidecar, a dead sidecar, an ineligible source or a throughput
// shortfall all end in "the original picture, and one log line".
//
// Not wired into video export: an export job owns its own MediaFileSource and must
// produce every frame, which the "show the original on underrun" rule cannot promise.

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <thread>

#include "veyra/pipeline/ColorMetadata.h"
#include "veyra/source/IFrameSource.h"

struct AVFrame;
struct SwsContext;

namespace veyra::source {

// The wire the sidecar speaks, as plain functions so a test can hold them to the
// Python side of the protocol without a process, a GPU or a model.
namespace mosaic_wire {

// One frame header: magic 'LADA' | u32 generation | i32 width | i32 height | f64 pts
// | i32 length, little-endian and packed, then `length` bytes of RGB24. The Python
// side writes struct("<4sIiidi"), so the size and every offset below are a contract
// with it - ffplay-fsr1 reads the same stream from the same sidecar.
inline constexpr uint32_t kHeaderBytes = 28;

struct Header {
    uint32_t generation = 0;
    int32_t width = 0;      // -1 READY (models loaded), -2 INFO (model known)
    int32_t height = 0;
    double pts = 0.0;       // seconds on the CONTAINER timeline
    int32_t length = 0;     // 0 ends this generation
};

// False when the magic does not match, i.e. the stream lost sync.
bool parseHeader(const uint8_t* bytes, Header& out);

// True when the payload length does not describe a packed RGB24 picture of that size.
bool headerIsCorrupt(const Header& header);

// One queued restored frame, timestamp only - enough to decide what to show.
struct Candidate {
    uint32_t generation = 0;
    double pts = 0.0;
};

// An entry that can never be used again: it belongs to a pass we have replaced, or
// the display has already gone past it.
bool isStale(const Candidate& candidate, uint32_t generation, double seconds, double tolerance);

// Index of the entry closest to `seconds` within `tolerance`, or `count` when none
// matches. Restored frames do not arrive in timestamp order - the engine emits them
// in small batches and shuffles within a batch - so this searches the whole queue
// rather than its front. Reading only the front discarded the last frame of every
// batch just before the display reached it, and the mosaic area flickered between
// restored and original with fifty frames still queued.
size_t bestMatch(const Candidate* candidates, size_t count, double seconds, double tolerance);

} // namespace mosaic_wire

enum class MosaicRestoreState : uint8_t {
    Off = 0,       // the setting is off
    Unavailable,   // on, but the sidecar was not found or the source is not eligible
    Starting,      // process launched, nothing reported yet
    Loading,       // the sidecar named its model and is loading it (tens of seconds cold)
    Waiting,       // models ready, restoring ahead of playback; originals still on screen
    Active,        // restored pictures are reaching the graph
    Buffering,     // playback is held while the restorer rebuilds its cushion
    Failed,        // the sidecar died; originals from here on
};

struct MosaicRestoreStatus {
    MosaicRestoreState state = MosaicRestoreState::Off;
    std::string model;        // detection model the sidecar reported, "" until known
    std::wstring notice;      // why it is Unavailable, for the UI; empty otherwise
    uint64_t restored = 0;    // frames whose picture was replaced
    uint64_t missed = 0;      // frames that fell back to the original after restoration began
};

// The sidecar process and its restored-frame FIFO. One per application: the models
// cost tens of seconds to load and are per-process, not per-file, so opening another
// file is an OPEN command rather than a restart. Owned by EngineController; the
// per-session decorator below only borrows it.
class MosaicRestoreSidecar {
public:
    MosaicRestoreSidecar();
    ~MosaicRestoreSidecar();

    MosaicRestoreSidecar(const MosaicRestoreSidecar&) = delete;
    MosaicRestoreSidecar& operator=(const MosaicRestoreSidecar&) = delete;

    // Where the sidecar bundle lives, when the user configured one. Empty falls back
    // to the search in sidecarPath(). Takes effect on the next start().
    void setBundleDirectory(std::wstring directory);

    // Resolved path of the sidecar executable, or empty when none was found. Pure
    // probing: safe to call from the UI thread to grey the setting out.
    static std::wstring locate(const std::wstring& configuredDirectory);

    // Launch the sidecar if it is not already running. False means the bundle is
    // missing or the process would not start - the caller reports Unavailable and
    // carries on without restoration. Idempotent.
    bool start();

    // Kill the sidecar and free everything. Safe when nothing is running.
    void shutdown();

    bool running() const { return running_.load(std::memory_order_acquire); }
    bool failed() const { return died_.load(std::memory_order_acquire); }
    bool ready() const { return ready_.load(std::memory_order_acquire); }
    std::string model() const;

    // Colour of the frames we will be asked to produce. The restored payload is
    // RGB24; this is how it is written back into the YUV the graph expects, and it
    // must match what the ingress was told about the source, or the restored areas
    // come back with a different cast than the rest of the picture.
    void setOutputColor(pipeline::YuvMatrix matrix, pipeline::ColorRange range);

    // Point the sidecar at `path` and start restoring `atSeconds` into it. That is an
    // offset from the start of the FILE, not a container timestamp (see the comment in
    // MosaicRestoreSource::read). Frames in flight for an older generation are dropped.
    void openFile(const std::wstring& path, double atSeconds);

    // Restart the pass `atSeconds` into the file, keeping the models and the file.
    void seekTo(double atSeconds);

    // Stop the current pass and drop what is buffered; the process stays up.
    void stopStream();

    // The restored frame whose timestamp matches `seconds` within `tolerance`, as an
    // NV12 AVFrame owned by this object and valid until the next call. Null when
    // nothing matches - the caller shows the original. `seconds` is the stamp the
    // CONTAINER carries, which is not the same timeline openFile/seekTo take.
    const AVFrame* frameFor(double seconds, double tolerance);

    // Frames restored / missed since the last openFile(), for the status line.
    uint64_t restoredCount() const { return restored_.load(std::memory_order_relaxed); }
    uint64_t missedCount() const { return missed_.load(std::memory_order_relaxed); }

    // How many restored frames are queued at or after `seconds` for the current pass.
    // This is what the buffer gate watches: it is the cushion playback can draw on.
    int bufferedAhead(double seconds) const;
    // Frames this pass has delivered at all. Zero means it has not started producing
    // yet (a cold open or a pass still spinning up), which must not be read as a
    // shortfall - there is nothing to wait for.
    uint64_t arrivals() const { return arrivals_.load(std::memory_order_relaxed); }
    // The sidecar reported the last frame of the current pass. No cushion will ever
    // build again, so anything waiting for one has to stop waiting.
    bool generationEnded() const { return generationEnded_.load(std::memory_order_acquire); }
    // Frames the FIFO can hold, once known from the first one; 0 until then.
    int capacity() const;

private:
    struct Entry {
        uint32_t generation = 0;
        double pts = 0.0;
        AVFrame* frame = nullptr;   // NV12, owned
    };

    void readerLoop();
    bool readExactly(void* buffer, uint32_t bytes);
    void sendCommand(const std::string& line);
    void flushLocked();
    AVFrame* toNv12(const uint8_t* rgb, int width, int height);

    // Win32 handles, kept as void* so this header stays free of <windows.h>.
    void* process_ = nullptr;
    void* job_ = nullptr;          // kill-on-close, so a crash cannot orphan the sidecar
    void* commandWrite_ = nullptr;
    void* frameRead_ = nullptr;
    std::thread reader_;

    std::atomic<bool> running_{false};
    std::atomic<bool> quit_{false};
    std::atomic<bool> died_{false};
    std::atomic<bool> ready_{false};
    std::atomic<uint64_t> restored_{0}, missed_{0}, arrivals_{0};
    std::atomic<bool> generationEnded_{false};

    mutable std::mutex mutex_;
    std::condition_variable space_;
    std::deque<Entry> fifo_;
    size_t bytes_ = 0;
    size_t maxBytes_ = 0;
    std::string model_;
    uint32_t generation_ = 0;
    Entry held_{};                 // the frame handed out last, kept alive for repaints

    // Reader thread only.
    SwsContext* convert_ = nullptr;
    int convertWidth_ = 0, convertHeight_ = 0;
    std::atomic<int> matrix_{0};   // pipeline::YuvMatrix, read by the reader thread
    std::atomic<int> range_{0};    // pipeline::ColorRange
    int convertMatrix_ = -1, convertRange_ = -1;

    std::wstring bundle_;
};

// Per-session decorator around the file source. Forwards everything; on read() it
// replaces the decoded picture with the restored one when there is a match.
class MosaicRestoreSource final : public IFrameSource {
public:
    // `inner` is the real source and must outlive this object. `sidecar` may be null,
    // in which case this is a pure pass-through. `enabled` is the live setting, read
    // once per frame so the user can toggle restoration during playback.
    MosaicRestoreSource(IFrameSource& inner, MosaicRestoreSidecar* sidecar,
                        const std::atomic<bool>& enabled);
    ~MosaicRestoreSource() override;

    bool open(const SourceOpenDesc& desc) override;
    const SourceInfo& info() const override { return inner_.info(); }
    SourceReadStatus read(pipeline::FramePacket& out, const AVFrame** decodedFrame) override;
    bool seek(const pipeline::Rational& targetSeconds) override;
    void close() noexcept override;

    // The container's own start time, in seconds. The engine timeline has it
    // subtracted already (MediaFileSource::framePts) and the sidecar seeks on that
    // same timeline, but it stamps the frames it returns with the container's own
    // values - so this is added back for matching, and only for matching.
    void setContainerStart(double seconds) { containerStart_ = seconds; }

    MosaicRestoreStatus status() const;

    // True while playback should stand still so the restorer can refill. The engine
    // reads this once a turn and freezes the media clock, exactly as it does for a
    // network source that ran dry; see the comment on the gate state below.
    bool holding() const { return holding_; }

private:
    void evaluateEligibility();
    // Checks that can only be made once a frame exists: the decoded pixel format (a
    // software 10-bit format never reaches SourceInfo at all, and the deinterlacer
    // opens lazily inside the first read). Returns false once it has disabled.
    bool frameEligible(const AVFrame* frame);
    // `reason` is shown in the UI; `tag` is the short ASCII the log carries, because
    // this fork keeps played files out of its log and a wide notice is not loggable.
    void disable(const char* tag, std::wstring reason);
    void reportTotals();

    IFrameSource& inner_;
    MosaicRestoreSidecar* sidecar_ = nullptr;
    const std::atomic<bool>& enabled_;

    std::wstring path_;
    double containerStart_ = 0.0;
    bool eligible_ = false;
    // The sidecar would not start. Separate from `eligible_`, which is about the
    // source: switching the setting off and on again retries, so pointing the bundle
    // setting at the right folder does not need the file to be reopened.
    bool startFailed_ = false;
    // Set by the off -> on transition and cleared by the first frame that acts on it.
    // A sidecar that died is only relaunched here, so a crash loop cannot turn into
    // one relaunch per frame.
    bool freshEnable_ = false;
    bool opened_ = false;          // OPEN has been sent for the current enable
    bool wasEnabled_ = false;
    bool applying_ = false;        // restored frames are currently reaching the graph
    bool announced_ = false;
    std::wstring notice_;

    // Seek coalescing. A seek-bar scrub fires one demuxer seek per intermediate
    // position; each SEEK makes the sidecar tear its pass down and build it again,
    // so acting on every one leaves it permanently behind. The latest target is
    // recorded and the SEEK is sent once the position has stopped moving, aimed at
    // where playback has actually reached by then rather than at the target the scrub
    // passed through.
    bool seekPending_ = false;
    uint64_t seekAtMs_ = 0;
    uint64_t seekSentAtMs_ = 0;   // when the SEEK went out, for the recovery log

    // Last colour handed to the sidecar, so the per-frame check costs a comparison.
    int sentMatrix_ = -1, sentRange_ = -1;

    // Buffer gate. Restoration is not reliably faster than playback on real content:
    // every OPEN and SEEK makes the restorer rebuild its pass, and from a standing
    // start its first picture lands behind the display, which then stays in front of
    // it for the rest of the file. Showing originals for ever is what that looks like
    // from the sofa. So playback waits - visibly and briefly - for a cushion, the way
    // it already waits for a network source that ran dry. Bounded in every direction,
    // because a gate that can hang is worse than no restoration at all.
    bool holding_ = false;
    bool holdGaveUp_ = false;      // this pass is hopeless; do not hold again until the next one
    uint64_t holdStartMs_ = 0;     // when the current hold began (hard cap)
    uint64_t holdGrewMs_ = 0;      // when its cushion last grew (stall watchdog)
    int holdBestAhead_ = 0;
    uint64_t emptySinceMs_ = 0;    // when the cushion first ran dry, 0 while it has frames
    double lastStamp_ = 0.0;       // container stamp of the last frame handed over
    double frameSeconds_ = 1.0 / 30.0;
    bool havePosition_ = false;
    uint64_t holds_ = 0, heldMs_ = 0;   // for the session-end line

    // Decides the hold from the position of the frame already on screen. Separate
    // from read() because it must also run while holding, when nothing is read.
    void evaluateHold();
    void releaseHold(const char* why);

    mutable std::mutex statusMutex_;
    MosaicRestoreStatus status_;
    void publish();
};

} // namespace veyra::source
