#include "veyra/source/MosaicRestore.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <format>
#include <vector>

#include <windows.h>

#include "veyra/Log.h"
#include "veyra/media/NetworkScheme.h"

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/imgutils.h>
#include <libavutil/pixdesc.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

namespace veyra::source {
namespace {


// Kernel buffer for the frame pipe. A restored 1080p frame is 6.2 MB of raw RGB, so a
// 60 fps source pushes ~370 MB/s through it; with CreatePipe's 4 KB default each frame
// crosses in ~1500 blocking chunks and both processes wake for every one, which is
// enough overhead on its own to make playback stutter. Five frames' worth lets the
// sidecar write a whole frame without stalling. The size is a hint - the kernel
// allocates lazily and falls back to the default if it cannot honour it.
constexpr uint32_t kPipeBytes = 32u * 1024 * 1024;

// How much restored video to hold. The sidecar then blocks on the pipe (natural
// backpressure) instead of growing without bound. NV12 is 1.5 bytes a pixel, so this is
// ~330 1080p frames (~11 s at 30 fps).
constexpr size_t kBufferBytes = 1024ull * 1024 * 1024;

// Restoration starts this far AHEAD of the current position, because the sidecar needs a
// moment to emit its first restored frame (decode, detect, fill the first clip). By
// opening ahead, the upcoming seconds are already restored by the time playback reaches
// them, so the picture goes from original to restored once instead of catching up.
// Measured for this engine on an RTX 5080 at 1080p29.97: ~115 fps, 3.8x real time, with
// a first-frame latency of 0.2-1.6 s. Two seconds clears that with margin.
constexpr double kLeadSeconds = 2.0;
// Above 1080p nothing is measured and the work is far heavier, so keep a long head start.
constexpr double kLeadSecondsLarge = 7.0;

// A settled seek aims at the position itself, with no lead: the buffer gate holds
// playback until the cushion is there, so the restorer no longer has to guess how far
// the display will have run by the time it produces anything. A lead here would only
// mean the frames either side of the seek point are never restored.
constexpr double kSeekLeadSeconds = 0.0;

// A seek-bar scrub fires one seek per intermediate position and each one makes the
// sidecar rebuild its pass, so only the position it settles on is sent.
constexpr uint64_t kSeekSettleMs = 350;

// The buffer gate's bounds.
//
// kResumeSeconds is the cushion playback resumes on, in seconds of restored video
// rather than a frame count: 45 frames is 1.5 s at 30 fps but only 0.75 s at 60, and
// a 60 fps source resumed on half the intended cushion drains straight back into
// another hold.
//
// kDrainGraceMs exists because the cushion dips to zero quite normally - restored
// frames arrive out of order and in batches - and holding on the first empty sample
// makes playback judder far worse than a few original pictures would.
//
// The last two are the escape hatches. A hold that stops growing is a restorer that
// is not coming back, and a hold that simply runs long is one playback should not
// keep waiting for; both end the hold and leave the original picture on screen. A
// gate that can hang is worse than no restoration.
constexpr double kResumeSeconds = 1.5;
constexpr uint64_t kDrainGraceMs = 300;
constexpr uint64_t kHoldStallMs = 10000;
constexpr uint64_t kHoldMaxMs = 15000;

uint64_t nowMs() {
    return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count());
}

std::string utf8Of(const std::wstring& text) {
    if (text.empty()) return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string out(size_t(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.c_str(), int(text.size()), out.data(), bytes, nullptr, nullptr);
    return out;
}

bool fileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

bool directoryExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}

std::wstring applicationDirectory() {
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD n = GetModuleFileNameW(nullptr, buffer, DWORD(std::size(buffer)));
    if (n == 0 || n >= std::size(buffer)) return {};
    std::wstring path(buffer, n);
    const auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring{} : path.substr(0, slash);
}

std::wstring environmentValue(const wchar_t* name) {
    wchar_t buffer[MAX_PATH * 4] = {};
    const DWORD n = GetEnvironmentVariableW(name, buffer, DWORD(std::size(buffer)));
    return (n == 0 || n >= std::size(buffer)) ? std::wstring{} : std::wstring(buffer, n);
}

// The child gets its own PATH with the sidecar's own torch\lib first and every inherited
// directory that carries a cuDNN of its own removed.
//
// cudnn64_9.dll does not link its sublibraries (cudnn_graph/ops/cnn/engines_*64_9.dll) -
// it LoadLibrary()s them lazily, by BARE NAME, which searches the exe directory, system32
// and PATH but never torch\lib (torch registers that with AddDllDirectory, which bare-name
// loads ignore). A CUDA Toolkit on our PATH can therefore answer that load with a
// DIFFERENT cuDNN than the sidecar bundles, and every convolution then dies with
// CUDNN_STATUS_SUBLIBRARY_VERSION_MISMATCH. Putting torch\lib first does not help, because
// the hijacking file is one the bundled version does not ship at all and the search falls
// through to the toolkit: the foreign directories have to be removed.
//
// Returns a "K=V\0...\0\0" block for CreateProcess, or an empty string to inherit ours.
std::wstring childEnvironment(const std::wstring& torchLib) {
    if (torchLib.empty()) return {};
    wchar_t* block = GetEnvironmentStringsW();
    if (block == nullptr) return {};
    std::wstring out;
    bool patched = false;
    for (const wchar_t* entry = block; *entry != L'\0'; entry += wcslen(entry) + 1) {
        const std::wstring_view view{entry};
        if (!patched && view.size() > 5 && _wcsnicmp(entry, L"PATH=", 5) == 0) {
            std::wstring rebuilt = L"PATH=" + torchLib;
            size_t at = 5;
            while (at <= view.size()) {
                const size_t end = view.find(L';', at);
                const auto directory = view.substr(at, (end == std::wstring_view::npos ? view.size() : end) - at);
                at = (end == std::wstring_view::npos) ? view.size() + 1 : end + 1;
                if (directory.empty()) continue;
                if (fileExists(std::wstring(directory) + L"\\cudnn64_9.dll")) continue;
                rebuilt += L';';
                rebuilt += directory;
            }
            out.append(rebuilt);
            out.push_back(L'\0');
            patched = true;
            continue;
        }
        out.append(entry);
        out.push_back(L'\0');
    }
    FreeEnvironmentStringsW(block);
    if (!patched) {
        out.append(L"PATH=" + torchLib);
        out.push_back(L'\0');
    }
    out.push_back(L'\0');
    return out;
}

// The matrix to write the restored RGB back with. It has to be the one the RESTORER
// read the picture with, not the one this engine reads it with: an untouched pixel is
// only returned to its original YUV if our RGB->YUV inverts jasna's YUV->RGB. Tagged
// video is no trouble - both read the tag - but the two disagree on untagged video:
//
//   jasna (media/probe.py, probed_color_space_name): 709 from 1280 wide or above 576 lines
//   this engine (pipeline/ColorMetadata.h):          709 from 700 lines
//
// so a 1280x544 or a 1024x600 encode would come back colour-shifted. Measured on two
// untagged clips, comparing the restored NV12 with the source's own planes: at
// 1280x720 BT.709 gives a mean luma error of 2.6 against BT.601's 13.3, and at 640x360
// BT.601 gives 0.14 against BT.709's 17.8 - jasna's rule both times.
pipeline::YuvMatrix restorerMatrix(const pipeline::ColorDescription& color, uint32_t width, uint32_t height) {
    if (!color.matrixAssumed && color.matrix != pipeline::YuvMatrix::Unknown) return color.matrix;
    return (width >= 1280 || height > 576) ? pipeline::YuvMatrix::BT709 : pipeline::YuvMatrix::BT601;
}

int swsColorSpace(pipeline::YuvMatrix matrix) {
    switch (matrix) {
    case pipeline::YuvMatrix::BT601: return SWS_CS_ITU601;
    case pipeline::YuvMatrix::BT2020NCL:
    case pipeline::YuvMatrix::BT2020CL: return SWS_CS_BT2020;
    default: return SWS_CS_ITU709;
    }
}

} // namespace

namespace mosaic_wire {

// The magic is historical: the protocol was first written for the "lada" restorer and
// ffplay-fsr1 reads the same stream from the same sidecar, so these bytes cannot change.
constexpr char kMagic[4] = {'L', 'A', 'D', 'A'};

bool parseHeader(const uint8_t* bytes, Header& out) {
    if (std::memcmp(bytes, kMagic, 4) != 0) return false;
    std::memcpy(&out.generation, bytes + 4, 4);
    std::memcpy(&out.width, bytes + 8, 4);
    std::memcpy(&out.height, bytes + 12, 4);
    std::memcpy(&out.pts, bytes + 16, 8);
    std::memcpy(&out.length, bytes + 24, 4);
    return true;
}

bool headerIsCorrupt(const Header& header) {
    if (header.width < 0) return false;   // READY / INFO carry a name, not a picture
    if (header.length == 0) return false; // end of this generation
    return header.width <= 0 || header.height <= 0 ||
           int64_t(header.length) != int64_t(header.width) * header.height * 3;
}

bool isStale(const Candidate& candidate, uint32_t generation, double seconds, double tolerance) {
    return candidate.generation != generation || candidate.pts < seconds - tolerance;
}

size_t bestMatch(const Candidate* candidates, size_t count, double seconds, double tolerance) {
    size_t best = count;
    double bestDistance = tolerance;
    for (size_t i = 0; i < count; ++i) {
        const double distance = std::fabs(candidates[i].pts - seconds);
        if (distance <= bestDistance) { bestDistance = distance; best = i; }
    }
    return best;
}

} // namespace mosaic_wire


// ---------------------------------------------------------------------------
// MosaicRestoreSidecar
// ---------------------------------------------------------------------------

MosaicRestoreSidecar::MosaicRestoreSidecar() = default;

MosaicRestoreSidecar::~MosaicRestoreSidecar() { shutdown(); }

void MosaicRestoreSidecar::setBundleDirectory(std::wstring directory) {
    std::lock_guard lock(mutex_);
    bundle_ = std::move(directory);
}

std::wstring MosaicRestoreSidecar::locate(const std::wstring& configuredDirectory) {
    // The bundle is a multi-gigabyte GPU runtime with its own model weights: it is never
    // shipped in this repository and never in the installer. It is found, in order, at
    //   1. VEYRA_MOSAIC_SIDECAR            - a full path to the executable (tests, A/B)
    //   2. the configured directory        - 设置 → 播放 → 马赛克修复
    //   3. <app>/runtime/jasna_sidecar     - a release package that carries it
    //   4. <app>/runtime_local/jasna_sidecar - a local drop, never in Git
    //   5. the ffplay-fsr1 bundle on this machine - the player it was built for, probed
    //      last so a checkout that happens to have it works with no configuration. It is
    //      a probe, not a requirement: absent, the feature simply reports unavailable.
    const auto fromEnv = environmentValue(L"VEYRA_MOSAIC_SIDECAR");
    if (!fromEnv.empty() && fileExists(fromEnv)) return fromEnv;

    const std::wstring exeName = L"\\jasna_sidecar.exe";
    if (!configuredDirectory.empty()) {
        const auto direct = configuredDirectory + exeName;
        if (fileExists(direct)) return direct;
        const auto nested = configuredDirectory + L"\\jasna_sidecar" + exeName;
        if (fileExists(nested)) return nested;
    }
    const auto app = applicationDirectory();
    if (!app.empty()) {
        for (const wchar_t* sub : {L"\\runtime\\jasna_sidecar", L"\\runtime_local\\jasna_sidecar"}) {
            const auto candidate = app + sub + exeName;
            if (fileExists(candidate)) return candidate;
        }
    }
    const std::wstring ffplay = L"D:\\Source_AI\\ffplay-fsr1\\bin\\jasna_sidecar" + exeName;
    if (fileExists(ffplay)) return ffplay;
    return {};
}

bool MosaicRestoreSidecar::start() {
    // A sidecar that died stays "running" until someone reaps it, so without this the
    // switch could be turned off and on again all day and never get a live process.
    if (died_.load(std::memory_order_acquire)) shutdown();
    if (running_.load(std::memory_order_acquire)) return true;

    std::wstring configured;
    {
        std::lock_guard lock(mutex_);
        configured = bundle_;
    }
    const auto executable = locate(configured);
    if (executable.empty()) {
        veyra::log::info("mosaic-restore", "no restoration sidecar found; feature unavailable");
        return false;
    }
    const auto directory = std::filesystem::path(executable).parent_path().wstring();
    const auto workDirectory = std::filesystem::path(directory).parent_path().wstring();
    const auto weights = directory + L"\\model_weights";
    const auto torchLib = directory + L"\\_internal\\torch\\lib";

    SECURITY_ATTRIBUTES sa{};
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;

    HANDLE commandRead = nullptr, commandWrite = nullptr;
    HANDLE frameRead = nullptr, frameWrite = nullptr;
    // The command pipe carries one short line at a time and keeps the default size.
    if (!CreatePipe(&frameRead, &frameWrite, &sa, kPipeBytes) ||
        !CreatePipe(&commandRead, &commandWrite, &sa, 0)) {
        veyra::log::warn("mosaic-restore", "pipe creation failed");
        if (frameRead) CloseHandle(frameRead);
        if (frameWrite) CloseHandle(frameWrite);
        if (commandRead) CloseHandle(commandRead);
        if (commandWrite) CloseHandle(commandWrite);
        return false;
    }
    SetHandleInformation(frameRead, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(commandWrite, HANDLE_FLAG_INHERIT, 0);

    // No --log. The sidecar logs the basename of whatever it opens, and this fork
    // deliberately keeps no viewing history: with the option absent it writes no file
    // at all, and its stderr goes nowhere in a windowed build. VEYRA_MOSAIC_SIDECAR_LOG
    // turns the file back on, for diagnosing a sidecar that will not run.
    std::wstring command = L'"' + executable + L"\" --model-weights \"" + weights + L'"';
    if (!environmentValue(L"VEYRA_MOSAIC_SIDECAR_LOG").empty())
        command += L" --log \"" + directory + L"\\jasna_sidecar.log\"";
    const auto environment = childEnvironment(directoryExists(torchLib) ? torchLib : std::wstring{});

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = commandRead;
    si.hStdOutput = frameWrite;
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION pi{};
    const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
        environment.empty() ? nullptr : const_cast<wchar_t*>(environment.c_str()),
        workDirectory.empty() ? nullptr : workDirectory.c_str(), &si, &pi);
    CloseHandle(frameWrite);
    CloseHandle(commandRead);
    if (!started) {
        veyra::log::warn("mosaic-restore", "the restoration sidecar would not start");
        CloseHandle(frameRead);
        CloseHandle(commandWrite);
        return false;
    }
    // Kill-on-close job: if Veyra exits for any reason at all, including a crash or a
    // force-kill where our own teardown never runs, Windows closes the job handle and
    // terminates the sidecar with it. A multi-gigabyte torch/CUDA process must never be
    // left orphaned.
    job_ = CreateJobObjectW(nullptr, nullptr);
    if (job_ != nullptr) {
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
        limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(job_, JobObjectExtendedLimitInformation, &limits, sizeof(limits));
        AssignProcessToJobObject(job_, pi.hProcess);
    }
    CloseHandle(pi.hThread);

    process_ = pi.hProcess;
    frameRead_ = frameRead;
    commandWrite_ = commandWrite;
    quit_.store(false, std::memory_order_release);
    died_.store(false, std::memory_order_release);
    ready_.store(false, std::memory_order_release);
    running_.store(true, std::memory_order_release);
    reader_ = std::thread([this] { readerLoop(); });
    // The path, because which of the four candidate locations answered is otherwise
    // only visible by inspecting the running process - and it decides which model
    // weights and which torch build are in play. A component directory, not a
    // played file: this fork still records no viewing history.
    veyra::log::info("mosaic-restore", std::format(
        "restoration sidecar started; loading models ({})", utf8Of(executable)));
    return true;
}

void MosaicRestoreSidecar::shutdown() {
    if (!running_.load(std::memory_order_acquire) && process_ == nullptr) return;
    // Under the mutex: the reader can be between its predicate check and the sleep
    // inside space_.wait(), and a notify that lands there is lost. Closing the pipe
    // does not wake a condition variable, so join() would then never return.
    {
        std::lock_guard lock(mutex_);
        quit_.store(true, std::memory_order_release);
    }
    space_.notify_all();
    // Kill rather than ask: a Python + torch/CUDA process takes a second or more to
    // unwind and holds nothing worth saving, and closing it the hard way closes the
    // child's pipe ends so the reader's ReadFile returns at once.
    if (process_ != nullptr) {
        TerminateProcess(process_, 0);
        CloseHandle(process_);
        process_ = nullptr;
    }
    if (job_ != nullptr) { CloseHandle(job_); job_ = nullptr; }
    if (commandWrite_ != nullptr) { CloseHandle(commandWrite_); commandWrite_ = nullptr; }
    if (frameRead_ != nullptr) { CloseHandle(frameRead_); frameRead_ = nullptr; }
    if (reader_.joinable()) reader_.join();
    {
        std::lock_guard lock(mutex_);
        flushLocked();
        if (held_.frame != nullptr) av_frame_free(&held_.frame);
        held_ = {};
    }
    if (convert_ != nullptr) { sws_freeContext(convert_); convert_ = nullptr; }
    convertWidth_ = convertHeight_ = 0;
    convertMatrix_ = convertRange_ = -1;
    running_.store(false, std::memory_order_release);
}

std::string MosaicRestoreSidecar::model() const {
    std::lock_guard lock(mutex_);
    return model_;
}

void MosaicRestoreSidecar::setOutputColor(pipeline::YuvMatrix matrix, pipeline::ColorRange range) {
    matrix_.store(int(matrix), std::memory_order_relaxed);
    range_.store(int(range), std::memory_order_relaxed);
}

void MosaicRestoreSidecar::flushLocked() {
    for (auto& entry : fifo_) av_frame_free(&entry.frame);
    fifo_.clear();
    bytes_ = 0;
    space_.notify_all();
}

void MosaicRestoreSidecar::sendCommand(const std::string& line) {
    if (commandWrite_ == nullptr) return;
    DWORD written = 0;
    WriteFile(commandWrite_, line.data(), DWORD(line.size()), &written, nullptr);
}

void MosaicRestoreSidecar::openFile(const std::wstring& path, double atSeconds) {
    if (!running_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    ++generation_;
    flushLocked();
    if (held_.frame != nullptr) av_frame_free(&held_.frame);
    held_ = {};
    restored_.store(0, std::memory_order_relaxed);
    missed_.store(0, std::memory_order_relaxed);
    arrivals_.store(0, std::memory_order_relaxed);
    generationEnded_.store(false, std::memory_order_release);
    sendCommand(std::format("OPEN\t{:.6f}\t{}\t{}\n", atSeconds, generation_, utf8Of(path)));
}

void MosaicRestoreSidecar::seekTo(double atSeconds) {
    if (!running_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    ++generation_;
    flushLocked();
    if (held_.frame != nullptr) av_frame_free(&held_.frame);
    held_ = {};
    arrivals_.store(0, std::memory_order_relaxed);
    generationEnded_.store(false, std::memory_order_release);
    sendCommand(std::format("SEEK\t{:.6f}\t{}\n", atSeconds, generation_));
}

void MosaicRestoreSidecar::stopStream() {
    if (!running_.load(std::memory_order_acquire)) return;
    std::lock_guard lock(mutex_);
    ++generation_;
    sendCommand("STOP\n");
    flushLocked();
    if (held_.frame != nullptr) av_frame_free(&held_.frame);
    held_ = {};
}

bool MosaicRestoreSidecar::readExactly(void* buffer, uint32_t bytes) {
    auto* at = static_cast<uint8_t*>(buffer);
    uint32_t got = 0;
    while (got < bytes) {
        DWORD read = 0;
        if (!ReadFile(frameRead_, at + got, bytes - got, &read, nullptr) || read == 0) return false;
        got += read;
    }
    return true;
}

AVFrame* MosaicRestoreSidecar::toNv12(const uint8_t* rgb, int width, int height) {
    const int matrix = matrix_.load(std::memory_order_relaxed);
    const int range = range_.load(std::memory_order_relaxed);
    if (convert_ == nullptr || convertWidth_ != width || convertHeight_ != height ||
        convertMatrix_ != matrix || convertRange_ != range) {
        if (convert_ != nullptr) sws_freeContext(convert_);
        // SWS_POINT, like the graph's own plane conversion: this is a format change at
        // the same size, so there is nothing to filter and nothing to gain from a
        // better kernel.
        convert_ = sws_getContext(width, height, AV_PIX_FMT_RGB24, width, height,
                                  AV_PIX_FMT_NV12, SWS_POINT, nullptr, nullptr, nullptr);
        if (convert_ == nullptr) return nullptr;
        const int* coefficients = sws_getCoefficients(swsColorSpace(pipeline::YuvMatrix(matrix)));
        const int full = range == int(pipeline::ColorRange::Full) ? 1 : 0;
        // The payload is full-range RGB; `full` describes the YUV we write, and has to
        // agree with what the ingress was told about the source or the restored picture
        // comes back at a different level than the frames around it.
        sws_setColorspaceDetails(convert_, coefficients, 1, coefficients, full, 0, 1 << 16, 1 << 16);
        convertWidth_ = width;
        convertHeight_ = height;
        convertMatrix_ = matrix;
        convertRange_ = range;
    }
    AVFrame* frame = av_frame_alloc();
    if (frame == nullptr) return nullptr;
    frame->format = AV_PIX_FMT_NV12;
    frame->width = width;
    frame->height = height;
    if (av_frame_get_buffer(frame, 0) < 0) { av_frame_free(&frame); return nullptr; }
    const uint8_t* source[4] = {rgb, nullptr, nullptr, nullptr};
    const int sourceStride[4] = {width * 3, 0, 0, 0};
    if (sws_scale(convert_, source, sourceStride, 0, height, frame->data, frame->linesize) != height) {
        av_frame_free(&frame);
        return nullptr;
    }
    return frame;
}

void MosaicRestoreSidecar::readerLoop() {
    std::vector<uint8_t> payload;
    uint8_t bytes[mosaic_wire::kHeaderBytes];
    while (!quit_.load(std::memory_order_acquire)) {
        if (!readExactly(bytes, mosaic_wire::kHeaderBytes)) break;
        mosaic_wire::Header header;
        if (!mosaic_wire::parseHeader(bytes, header)) {
            veyra::log::warn("mosaic-restore", "lost sync with the sidecar stream");
            break;
        }
        const uint32_t generation = header.generation;
        const int32_t width = header.width, height = header.height, length = header.length;
        const double pts = header.pts;

        if (width < 0) {
            // READY (-1) or INFO (-2). Read the payload unconditionally: bytes left in
            // the pipe would desync the next header.
            std::string name;
            if (length > 0 && length < 256) {
                name.resize(size_t(length));
                if (!readExactly(name.data(), uint32_t(length))) break;
            } else if (length != 0) {
                break;
            }
            {
                std::lock_guard lock(mutex_);
                if (!name.empty()) model_ = name;
            }
            if (width == -1) {
                ready_.store(true, std::memory_order_release);
                veyra::log::info("mosaic-restore", std::format("models ready ({})", name));
            }
            continue;
        }
        if (mosaic_wire::headerIsCorrupt(header)) {
            veyra::log::warn("mosaic-restore", std::format("bad frame header {}x{} len={}", width, height, length));
            break;
        }
        if (length == 0) {
            // The last frame of this pass. Recording it matters: anything waiting for
            // the buffer to grow would otherwise wait for ever - which is what a seek
            // close to the end of the file produces.
            std::lock_guard lock(mutex_);
            if (generation == generation_) generationEnded_.store(true, std::memory_order_release);
            continue;
        }
        payload.resize(size_t(length));
        if (!readExactly(payload.data(), uint32_t(length))) break;

        AVFrame* frame = toNv12(payload.data(), width, height);
        if (frame == nullptr) {
            veyra::log::warn("mosaic-restore", "restored frame could not be converted");
            break;
        }
        const size_t frameBytes = size_t(width) * height * 3 / 2;
        std::unique_lock lock(mutex_);
        if (maxBytes_ == 0) maxBytes_ = std::max<size_t>(kBufferBytes, frameBytes * 4);
        space_.wait(lock, [&] { return quit_.load(std::memory_order_acquire) || bytes_ + frameBytes <= maxBytes_; });
        if (quit_.load(std::memory_order_acquire)) { av_frame_free(&frame); break; }
        fifo_.push_back(Entry{generation, pts, frame});
        bytes_ += frameBytes;
        if (generation == generation_) arrivals_.fetch_add(1, std::memory_order_relaxed);
    }
    if (!quit_.load(std::memory_order_acquire)) {
        died_.store(true, std::memory_order_release);
        veyra::log::warn("mosaic-restore",
            "the restoration sidecar stopped; the original picture is shown from here "
            "(set VEYRA_MOSAIC_SIDECAR_LOG=1 to make it write a log)");
    }
}

int MosaicRestoreSidecar::bufferedAhead(double seconds) const {
    std::lock_guard lock(mutex_);
    int ahead = 0;
    for (const auto& entry : fifo_)
        if (entry.generation == generation_ && entry.pts >= seconds) ++ahead;
    return ahead;
}

int MosaicRestoreSidecar::capacity() const {
    std::lock_guard lock(mutex_);
    if (maxBytes_ == 0 || fifo_.empty()) return 0;
    const auto* frame = fifo_.front().frame;
    const size_t each = size_t(frame->width) * size_t(frame->height) * 3 / 2;
    return each == 0 ? 0 : int(maxBytes_ / each);
}

const AVFrame* MosaicRestoreSidecar::frameFor(double seconds, double tolerance) {
    if (!running_.load(std::memory_order_acquire)) return nullptr;
    std::lock_guard lock(mutex_);

    // A repaint of the picture we handed out last.
    if (held_.frame != nullptr && held_.generation == generation_ &&
        std::fabs(held_.pts - seconds) <= tolerance) {
        return held_.frame;
    }

    // Restored frames do not arrive in timestamp order: the engine emits them in small
    // batches and shuffles within a batch (measured on a 59.94 fps source: n+1, n+2, n,
    // n+4, n+5, n+3, ...). Reading only the front of the queue therefore discarded the
    // last frame of each batch just before the display reached it, and the mosaic area
    // flickered between restored and original with fifty frames still queued. So sweep
    // the whole queue: drop what is behind wherever it sits, then take the closest match
    // from what is left.
    const auto frameBytes = [](const AVFrame* f) { return size_t(f->width) * size_t(f->height) * 3 / 2; };
    for (auto& entry : fifo_) {
        if (!mosaic_wire::isStale({entry.generation, entry.pts}, generation_, seconds, tolerance)) continue;
        bytes_ -= frameBytes(entry.frame);
        av_frame_free(&entry.frame);
    }
    std::erase_if(fifo_, [](const Entry& entry) { return entry.frame == nullptr; });

    std::vector<mosaic_wire::Candidate> candidates;
    candidates.reserve(fifo_.size());
    for (const auto& entry : fifo_) candidates.push_back({entry.generation, entry.pts});
    const size_t best = mosaic_wire::bestMatch(candidates.data(), candidates.size(), seconds, tolerance);
    space_.notify_all();
    if (best >= fifo_.size()) {
        if (restored_.load(std::memory_order_relaxed) > 0) missed_.fetch_add(1, std::memory_order_relaxed);
        return nullptr;
    }
    if (held_.frame != nullptr) av_frame_free(&held_.frame);
    held_ = fifo_[best];
    bytes_ -= frameBytes(held_.frame);
    fifo_.erase(fifo_.begin() + ptrdiff_t(best));
    space_.notify_all();
    restored_.fetch_add(1, std::memory_order_relaxed);
    return held_.frame;
}

// ---------------------------------------------------------------------------
// MosaicRestoreSource
// ---------------------------------------------------------------------------

MosaicRestoreSource::MosaicRestoreSource(IFrameSource& inner, MosaicRestoreSidecar* sidecar,
                                         const std::atomic<bool>& enabled)
    : inner_(inner), sidecar_(sidecar), enabled_(enabled) {}

MosaicRestoreSource::~MosaicRestoreSource() {
    reportTotals();
    if (sidecar_ != nullptr && opened_) sidecar_->stopStream();
}

// How much of the session actually ran restored. Without this the only evidence is
// one "now being shown" line, which says nothing about whether it then held up: a
// session that restored four frames and fell back for the rest looks identical.
void MosaicRestoreSource::reportTotals() {
    if (sidecar_ == nullptr || !opened_) return;
    const auto restored = sidecar_->restoredCount();
    const auto missed = sidecar_->missedCount();
    if (restored == 0 && missed == 0) return;
    veyra::log::info("mosaic-restore", std::format(
        "session end: {} pictures restored, {} fell back to the original, "
        "playback held {} times for {} ms in total", restored, missed, holds_, heldMs_));
}

bool MosaicRestoreSource::open(const SourceOpenDesc& desc) {
    path_ = desc.path;
    const bool ok = inner_.open(desc);
    if (ok) evaluateEligibility();
    publish();
    return ok;
}

void MosaicRestoreSource::disable(const char* tag, std::wstring reason) {
    eligible_ = false;
    notice_ = std::move(reason);
    veyra::log::info("mosaic-restore", std::format("not available for this source: {}", tag));
}

void MosaicRestoreSource::evaluateEligibility() {
    const auto& information = inner_.info();
    eligible_ = true;
    notice_.clear();
    // Fail closed, and say so once. The restored payload is 8-bit RGB, so an HDR or
    // 10-bit source would come back flattened; a deinterlaced source produces fields the
    // sidecar's own decode never emits, so no timestamp would ever match; and anything
    // that is not a plain local file (a stream, a capture, an image) has no second
    // decode to run.
    // SourceKind::File also covers a network address, which MediaFileSource opens
    // through the same demuxer; the sidecar can only open a path on this machine.
    if (information.kind != pipeline::SourceKind::File || media::networkMediaInput(path_)) {
        disable("not-a-local-file", L"仅支持本地视频文件");
    } else if (information.color.isHdrPath() || information.dolbyVision.present) {
        disable("hdr-or-dolby-vision", L"HDR / Dolby Vision 视频不支持马赛克修复");
    } else if (information.width == 0 || information.height == 0) {
        disable("unknown-extent", L"视频尺寸未知");
    }
    // Bit depth and deinterlacing are NOT decided here: a software 10-bit format is
    // not one SourceInfo can name (it reports Unknown), and the deinterlacer opens
    // lazily on the first interlaced frame. frameEligible() settles both.
}

// Everything the graph's ingress decides from `frame->format`, decided the same way.
// Accept only 8-bit planar YUV: that is exactly the case where the graph uploads
// through its NV12 buffers, so a restored NV12 frame takes the same branch. A 10- or
// 16-bit format puts it on the P010/P016 path, and an RGB or packed one on a path
// whose contract check would reject our frame and drop the picture entirely.
bool MosaicRestoreSource::frameEligible(const AVFrame* frame) {
    if (inner_.info().deinterlaced) {
        disable("deinterlaced", L"隔行视频去隔行后不支持马赛克修复");
        return false;
    }
    auto format = AVPixelFormat(frame->format);
    if (format == AV_PIX_FMT_D3D12 || format == AV_PIX_FMT_D3D11) {
        if (frame->hw_frames_ctx == nullptr) { disable("no-hw-frames-ctx", L"视频格式不支持马赛克修复"); return false; }
        format = reinterpret_cast<const AVHWFramesContext*>(frame->hw_frames_ctx->data)->sw_format;
    }
    const AVPixFmtDescriptor* description = av_pix_fmt_desc_get(format);
    const bool planarYuv8 = description != nullptr && description->nb_components >= 3 &&
        description->comp[0].depth == 8 && (description->flags & AV_PIX_FMT_FLAG_PLANAR) &&
        !(description->flags & (AV_PIX_FMT_FLAG_RGB | AV_PIX_FMT_FLAG_PAL | AV_PIX_FMT_FLAG_HWACCEL));
    if (!planarYuv8) {
        if (description != nullptr && description->comp[0].depth > 8)
            disable("above-8-bit", L"10 位以上视频不支持马赛克修复");
        else
            disable("unsupported-pixel-format", L"视频格式不支持马赛克修复");
        return false;
    }
    return true;
}

bool MosaicRestoreSource::seek(const pipeline::Rational& targetSeconds) {
    const bool ok = inner_.seek(targetSeconds);
    if (ok && opened_ && eligible_ && sidecar_ != nullptr) {
        // Record it; read() sends the SEEK once the position stops moving.
        seekPending_ = true;
        seekAtMs_ = nowMs();
        applying_ = false;
        // Let go of the gate immediately. While it holds nothing is read, so a seek
        // arriving during a hold would never be noticed from inside read() - the
        // picture would stay frozen for good.
        releaseHold("a seek arrived");
        havePosition_ = false;
        holdGaveUp_ = false;
    }
    return ok;
}

void MosaicRestoreSource::close() noexcept {
    reportTotals();
    holding_ = false;
    if (sidecar_ != nullptr && opened_) sidecar_->stopStream();
    opened_ = false;
    wasEnabled_ = false;
    applying_ = false;
    announced_ = false;
    seekPending_ = false;
    inner_.close();
    publish();
}

SourceReadStatus MosaicRestoreSource::read(pipeline::FramePacket& out, const AVFrame** decodedFrame) {
    // The gate is decided before another frame is taken, and from the position of the
    // picture already on screen: while it holds, nothing is read at all. Waiting is
    // what a live source reports when it has no new sample, and the engine already
    // keeps the last picture for it; the engine freezes the media clock alongside, so
    // sound and picture wait together.
    evaluateHold();
    if (holding_) {
        publish();
        return SourceReadStatus::Waiting;
    }
    const auto result = inner_.read(out, decodedFrame);
    const bool wanted = enabled_.load(std::memory_order_relaxed);
    if (sidecar_ == nullptr || !eligible_) {
        if (wanted != wasEnabled_) { wasEnabled_ = wanted; publish(); }
        return result;
    }
    if (!wanted) {
        if (wasEnabled_) {
            releaseHold("restoration was switched off");
            sidecar_->stopStream();
            opened_ = false;
            applying_ = false;
            announced_ = false;
            seekPending_ = false;
            startFailed_ = false;   // switching back on retries the launch
            wasEnabled_ = false;
            publish();
        }
        return result;
    }
    if (!wasEnabled_) {
        // Note what the user asked for, but do not launch anything yet: the sidecar is
        // a multi-gigabyte GPU process, and whether this source can use it at all is
        // only known once a frame has been decoded (frameEligible).
        wasEnabled_ = true;
        opened_ = false;
        startFailed_ = false;
        freshEnable_ = true;
        publish();
    }
    if (startFailed_) return result;
    if (result != SourceReadStatus::Frame || out.pts.isUnknown() || decodedFrame == nullptr ||
        *decodedFrame == nullptr) {
        return result;
    }

    // Two timelines, and the sidecar uses a different one at each end. Measured
    // against a .ts whose container start time is 90 s: OPEN/SEEK with target 0 made
    // it emit its first frame stamped pts=90.00, and target 2 made it emit 92.00. So
    //   * a SEEK target is an offset from the start of the file, which is exactly what
    //     the engine's own timeline already is (MediaFileSource::framePts subtracts a
    //     positive container start);
    //   * a frame's timestamp is the absolute stamp the container carries, so matching
    //     has to add that start back.
    // Getting this wrong is silent: every frame simply misses and the viewer sees the
    // original with the setting apparently on.
    const double position = out.pts.toDouble();                  // seek by this
    const double stamp = position + containerStart_;             // match against this
    if (!frameEligible(*decodedFrame)) { publish(); return result; }

    const auto& information = inner_.info();
    // The colour the restored RGB has to be written back into; sent only when it moves.
    const auto matrix = restorerMatrix(out.colorInfo, information.width, information.height);
    if (int(matrix) != sentMatrix_ || int(out.colorInfo.range) != sentRange_) {
        sentMatrix_ = int(matrix);
        sentRange_ = int(out.colorInfo.range);
        sidecar_->setOutputColor(matrix, out.colorInfo.range);
    }

    const bool measuredSize = int64_t(information.width) * information.height <= 1920 * 1080;
    const double lead = measuredSize ? kLeadSeconds : kLeadSecondsLarge;
    const double seekLead = measuredSize ? kSeekLeadSeconds : kLeadSecondsLarge;

    // Launch once, for the whole application: the models cost tens of seconds and are
    // per process. A sidecar that died is relaunched only on an off -> on, which
    // start() handles by reaping the dead one first.
    if (!sidecar_->running() || (freshEnable_ && sidecar_->failed())) {
        freshEnable_ = false;
        if (!sidecar_->start()) {
            startFailed_ = true;
            notice_ = L"未找到马赛克修复运行组件";
            publish();
            return result;
        }
        publish();
        return result;
    }
    freshEnable_ = false;
    if (!opened_) {
        if (!sidecar_->ready()) { publish(); return result; }   // models still loading
        sidecar_->openFile(path_, position + lead);
        opened_ = true;
        announced_ = false;
        holdGaveUp_ = false;
        emptySinceMs_ = 0;
        publish();
        return result;
    }
    if (seekPending_ && nowMs() - seekAtMs_ >= kSeekSettleMs) {
        // Aim at where playback has actually reached, with no lead: the gate holds it
        // here until the cushion exists, so there is nothing to run away from.
        sidecar_->seekTo(position + seekLead);
        seekPending_ = false;
        holdGaveUp_ = false;
        emptySinceMs_ = 0;
        seekSentAtMs_ = nowMs();
    }
    if (seekPending_) { publish(); return result; }
    if (sidecar_->failed()) { publish(); return result; }

    const double duration = out.duration.isUnknown() ? 1.0 / 30.0 : out.duration.toDouble();
    const double tolerance = std::clamp(duration * 0.5, 0.005, 0.050);
    // What the gate measures its cushion against.
    lastStamp_ = stamp;
    frameSeconds_ = duration > 0.0 ? duration : 1.0 / 30.0;
    havePosition_ = true;
    const AVFrame* restored = sidecar_->frameFor(stamp, tolerance);
    if (restored == nullptr) {
        if (applying_) {
            applying_ = false;
            veyra::log::info("mosaic-restore", "restored frames ran out; showing the original");
        }
        // No re-aiming here. An earlier version re-seeked after eight seconds without
        // a match, which measured badly on real content: every re-aim threw away the
        // catch-up already in flight and made the next one start further behind. The
        // buffer gate is what answers a shortfall now.
        publish();
        return result;
    }
    if (uint32_t(restored->width) != information.width || uint32_t(restored->height) != information.height) {
        disable("extent-mismatch", L"修复画面尺寸与视频不一致");
        publish();
        return result;
    }
    // The graph's ingress chooses its upload branch from frame->format alone and binds
    // the CPU descriptor slot for a software frame, so handing it NV12 here needs no
    // change downstream and no rebuild. The hardware surface belongs to the frame we are
    // replacing and must not travel with the substitute.
    *decodedFrame = restored;
    out.hardwareSurface = {};
    if (!applying_) {
        applying_ = true;
        if (!announced_) {
            announced_ = true;
            veyra::log::info("mosaic-restore", "restored pictures are now being shown");
        } else if (seekSentAtMs_ != 0) {
            veyra::log::info("mosaic-restore", std::format(
                "restored again {} ms after the seek", nowMs() - seekSentAtMs_));
        }
        seekSentAtMs_ = 0;
    }
    publish();
    return result;
}

void MosaicRestoreSource::releaseHold(const char* why) {
    if (!holding_) return;
    holding_ = false;
    const uint64_t held = nowMs() - holdStartMs_;
    heldMs_ += held;
    emptySinceMs_ = 0;
    veyra::log::info("mosaic-restore", std::format("resumed after {} ms ({})", held, why));
}

// Should playback stand still so the restorer can refill?
//
// Every rule here is a way of NOT holding, because the only unacceptable outcome is a
// picture that never moves again:
//   * nothing is held until this pass has actually delivered a frame, so a cold open
//     or a pass still spinning up waits on nothing;
//   * nothing is held while the models load, while a scrub is still settling, or once
//     the pass has reported its last frame (a seek near the end of the file);
//   * a cushion that dips to zero for a moment is normal and is not a shortfall;
//   * a hold that stops growing, or simply runs long, ends and leaves the original
//     picture on screen - and then this pass is not held again.
// The hold itself is the same thing playback already does for a network source that
// ran dry: the media clock stands still and picture and sound wait together.
void MosaicRestoreSource::evaluateHold() {
    const bool usable = sidecar_ != nullptr && wasEnabled_ && eligible_ && !startFailed_ &&
        opened_ && !seekPending_ && sidecar_->running() && sidecar_->ready() && !sidecar_->failed();
    if (!usable || !havePosition_) { releaseHold("restoration is not running"); return; }
    if (sidecar_->generationEnded()) { releaseHold("the restorer reached the end"); return; }
    if (sidecar_->arrivals() == 0) {
        // Not a shortfall: this pass has produced nothing yet, so there is no cushion
        // to wait for and holding would just freeze the picture on a cold start.
        releaseHold("nothing restored yet");
        return;
    }
    if (holdGaveUp_) return;

    const int ahead = sidecar_->bufferedAhead(lastStamp_);
    const int cap = sidecar_->capacity();
    int resume = frameSeconds_ > 0.0 ? int(kResumeSeconds / frameSeconds_ + 0.5) : 45;
    if (const char* env = std::getenv("VEYRA_MOSAIC_RESUME_FRAMES"); env && std::atoi(env) > 0)
        resume = std::atoi(env);
    if (cap > 0 && resume > cap) resume = cap;
    if (resume < 1) resume = 1;
    const uint64_t now = nowMs();

    if (holding_) {
        // VEYRA_MOSAIC_MIN_HOLD_MS keeps a hold open for at least that long so a test
        // can interrupt one deterministically. Real holds are over in well under a
        // second on content the restorer outruns, which is too short to aim at. It
        // delays only the "cushion is back" release - a seek, switching off, the end
        // of the pass and both caps still end the hold at once, and those are exactly
        // the paths worth testing.
        static const uint64_t minHold = [] {
            const char* env = std::getenv("VEYRA_MOSAIC_MIN_HOLD_MS");
            return env ? uint64_t(std::max(0, std::atoi(env))) : uint64_t(0);
        }();
        if (ahead >= resume && now - holdStartMs_ >= minHold) { releaseHold("the cushion is back"); return; }
        if (ahead > holdBestAhead_) { holdBestAhead_ = ahead; holdGrewMs_ = now; }
        // The two caps are checked whatever the cushion is doing. An earlier version
        // returned as soon as it had grown by one frame, so a cushion that crept up
        // without ever reaching the target skipped the time limit entirely and the
        // picture stayed frozen - the exact failure this gate exists to avoid.
        if (now - holdGrewMs_ >= kHoldStallMs) {
            holdGaveUp_ = true;
            releaseHold("the restorer stopped making progress");
        } else if (now - holdStartMs_ >= kHoldMaxMs) {
            holdGaveUp_ = true;
            releaseHold("waited long enough");
        }
        return;
    }
    // Normally the gate engages only on an empty cushion. VEYRA_MOSAIC_HOLD_BELOW_FRAMES
    // raises that line so a test can make it engage on content the restorer outruns -
    // which is every clip without real mosaic in it, the detector never firing on a
    // synthetic one. It changes when the gate engages, not what it then does.
    static const int holdBelow = [] {
        const char* env = std::getenv("VEYRA_MOSAIC_HOLD_BELOW_FRAMES");
        return env ? std::max(0, std::atoi(env)) : 0;
    }();
    if (ahead > holdBelow) { emptySinceMs_ = 0; return; }
    if (emptySinceMs_ == 0) { emptySinceMs_ = now ? now : 1; return; }
    if (now - emptySinceMs_ < kDrainGraceMs) return;
    holding_ = true;
    ++holds_;
    holdStartMs_ = now;
    holdGrewMs_ = now;
    holdBestAhead_ = ahead;
    emptySinceMs_ = 0;
    veyra::log::info("mosaic-restore", std::format(
        "holding playback at {:.1f} s to rebuild the restored cushion (want {} frames)",
        lastStamp_, resume));
}

void MosaicRestoreSource::publish() {
    MosaicRestoreStatus next;
    if (sidecar_ == nullptr || !wasEnabled_) {
        next.state = MosaicRestoreState::Off;
    } else if (!eligible_) {
        next.state = MosaicRestoreState::Unavailable;
        next.notice = notice_;
    } else if (sidecar_->failed()) {
        next.state = MosaicRestoreState::Failed;
    } else if (!sidecar_->running()) {
        next.state = MosaicRestoreState::Unavailable;
        next.notice = notice_;
    } else if (!sidecar_->ready()) {
        next.state = sidecar_->model().empty() ? MosaicRestoreState::Starting : MosaicRestoreState::Loading;
    } else if (holding_) {
        next.state = MosaicRestoreState::Buffering;
    } else if (applying_) {
        next.state = MosaicRestoreState::Active;
    } else {
        next.state = MosaicRestoreState::Waiting;
    }
    if (sidecar_ != nullptr) {
        next.model = sidecar_->model();
        next.restored = sidecar_->restoredCount();
        next.missed = sidecar_->missedCount();
    }
    std::lock_guard lock(statusMutex_);
    status_ = std::move(next);
}

MosaicRestoreStatus MosaicRestoreSource::status() const {
    std::lock_guard lock(statusMutex_);
    return status_;
}

} // namespace veyra::source
