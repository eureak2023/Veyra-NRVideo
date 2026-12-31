#pragma once

// Which subtitle tracks the player turns on by itself, and which it refuses to.
//
// A subtitle file sitting next to the video is something the user put there on
// purpose; the tracks inside the container are whatever the release happened to
// carry. So an external file wins outright: it takes the primary line, and while
// it is on, nothing embedded is shown beside it. Without that second half the
// "second subtitle language" preference would quietly pair the external file
// with the container's first track and print both over each other.
//
// This governs automatic selection only. Picking a track by hand (the subtitle
// menu, or the cycle hotkey) still reaches every usable track, embedded ones
// included - a player that silently ignored the track you asked for would be
// worse than one that shows the wrong language.

#include <cstddef>
#include <span>

namespace veyra::ui {

// One track as this policy sees it; the player fills it from its own list.
struct SubtitleTrackFacts {
    bool usable = false;    // decoded to something displayable
    bool embedded = true;   // inside the container, not a file beside it
    bool chinese = false;   // language/name looks Chinese (the fallback preference)
};

// True when this track is an external file the player can actually show.
constexpr bool usableExternalSubtitle(const SubtitleTrackFacts& track) {
    return track.usable && !track.embedded;
}

// Index of the first usable external track, or -1.
constexpr int firstExternalSubtitle(std::span<const SubtitleTrackFacts> tracks) {
    for (size_t k = 0; k < tracks.size(); ++k)
        if (usableExternalSubtitle(tracks[k])) return int(k);
    return -1;
}

// The track for the second subtitle line beside `primary`, or -1 for none.
// While the video has an external subtitle file at all, only another external
// file may take this line; otherwise the first usable track not already shown.
constexpr int secondSubtitleTrack(std::span<const SubtitleTrackFacts> tracks, int primary) {
    const bool externalOnly = firstExternalSubtitle(tracks) >= 0;
    for (size_t k = 0; k < tracks.size(); ++k) {
        const auto& track = tracks[k];
        if (!track.usable || int(k) == primary) continue;
        if (externalOnly && track.embedded) continue;
        return int(k);
    }
    return -1;
}

// The track for the primary subtitle line, or -1 when there is nothing to show:
// an external file first, then a Chinese track, then anything usable.
constexpr int primarySubtitleTrack(std::span<const SubtitleTrackFacts> tracks) {
    if (const int external = firstExternalSubtitle(tracks); external >= 0) return external;
    int firstUsable = -1, firstChinese = -1;
    for (size_t k = 0; k < tracks.size(); ++k) {
        if (!tracks[k].usable) continue;
        if (firstUsable < 0) firstUsable = int(k);
        if (firstChinese < 0 && tracks[k].chinese) { firstChinese = int(k); break; }
    }
    return firstChinese >= 0 ? firstChinese : firstUsable;
}

} // namespace veyra::ui
