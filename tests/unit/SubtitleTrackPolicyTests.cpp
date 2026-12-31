// Which subtitle tracks the player turns on by itself: external files win the
// primary line, and no container track is shown beside one. See
// src/ui/SubtitleTrackPolicy.h.
#include "../../src/ui/SubtitleTrackPolicy.h"

#include <array>
#include <cstdio>

using namespace veyra::ui;

namespace {
// Shorthand for the three facts the policy reads.
constexpr SubtitleTrackFacts embedded(bool usable = true, bool chinese = false) { return {usable, true, chinese}; }
constexpr SubtitleTrackFacts external(bool usable = true, bool chinese = false) { return {usable, false, chinese}; }

template <size_t N>
constexpr int primaryOf(const std::array<SubtitleTrackFacts, N>& tracks) {
    return primarySubtitleTrack(std::span<const SubtitleTrackFacts>(tracks));
}
template <size_t N>
constexpr int secondOf(const std::array<SubtitleTrackFacts, N>& tracks, int primary) {
    return secondSubtitleTrack(std::span<const SubtitleTrackFacts>(tracks), primary);
}

// The player's own order: user-loaded files, auto-found sidecars, then the
// container's tracks (SubtitleLoader publishes them that way).
constexpr std::array<SubtitleTrackFacts, 0> noTracks{};
constexpr std::array embeddedOnly = std::to_array({embedded(), embedded(), embedded()});
constexpr std::array oneExternal = std::to_array({external(), embedded(), embedded()});
constexpr std::array twoExternal = std::to_array({external(), external(), embedded()});
// A sidecar that decoded to nothing (wrong encoding, empty VobSub) must not
// take the line and leave the viewer with no subtitles at all.
constexpr std::array deadExternal = std::to_array({external(false), embedded(), embedded()});
constexpr std::array deadSecondExternal = std::to_array({external(), external(false), embedded()});
constexpr std::array chineseEmbedded = std::to_array({embedded(), embedded(true, true), embedded()});
// An English sidecar next to a Chinese container track: the file still wins.
constexpr std::array chineseBesideExternal = std::to_array({external(), embedded(true, true)});
constexpr std::array unusableOnly = std::to_array({embedded(false), external(false)});

// Nothing to show.
static_assert(primaryOf(noTracks) == -1 && secondOf(noTracks, -1) == -1);
static_assert(primaryOf(unusableOnly) == -1 && secondOf(unusableOnly, -1) == -1);

// Container tracks only: first usable, or the Chinese one, and the second line
// may pair two of them.
static_assert(primaryOf(embeddedOnly) == 0 && secondOf(embeddedOnly, 0) == 1);
static_assert(primaryOf(chineseEmbedded) == 1 && secondOf(chineseEmbedded, 1) == 0);

// An external file takes the primary line...
static_assert(primaryOf(oneExternal) == 0);
static_assert(primaryOf(twoExternal) == 0);
static_assert(primaryOf(chineseBesideExternal) == 0);
// ...and nothing embedded joins it, however many container tracks there are.
static_assert(secondOf(oneExternal, 0) == -1);
static_assert(secondOf(chineseBesideExternal, 0) == -1);
static_assert(secondOf(deadSecondExternal, 0) == -1);
// A second external file may.
static_assert(secondOf(twoExternal, 1) == 0);
static_assert(secondOf(twoExternal, 0) == 1);

// A sidecar that decoded to nothing falls back to the container.
static_assert(primaryOf(deadExternal) == 1 && secondOf(deadExternal, 1) == 2);

// Picking a container track by hand still works. The second line then goes to
// the subtitle file rather than another container track: as long as the video
// has an external file, that is the only thing the player adds by itself.
static_assert(secondOf(oneExternal, 1) == 0);
static_assert(secondOf(twoExternal, 2) == 0);
// With no file in sight two container tracks may still pair up.
static_assert(secondOf(embeddedOnly, 1) == 0 && secondOf(deadExternal, 2) == 1);

// The predicates the bridge shares with the picker.
static_assert(firstExternalSubtitle(std::span<const SubtitleTrackFacts>(twoExternal)) == 0);
static_assert(firstExternalSubtitle(std::span<const SubtitleTrackFacts>(embeddedOnly)) == -1);
static_assert(firstExternalSubtitle(std::span<const SubtitleTrackFacts>(deadExternal)) == -1);
// Out of range (a stale index after a rescan) must not read past the list.
static_assert(secondOf(oneExternal, 99) == 0 && secondOf(embeddedOnly, 99) == 0);
} // namespace

int main() {
    std::puts("Subtitle track policy passed");
    return 0;
}
