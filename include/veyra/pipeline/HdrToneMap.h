#pragma once
#include "veyra/pipeline/FramePacket.h"
#include <algorithm>
#include <atomic>
#include <cmath>
namespace veyra::pipeline {
// HDR shown on an SDR output: the source luminance (nits) drawn as SDR white, the
// BT.2390 target peak. BT.2408's 203 nits by default; a viewer setting ("HDR video
// brightness", percent) moves it, lower nits = brighter picture. Read per frame
// when the colour pass constants are built, so a change applies from the next
// frame without rebuilding the graph. Native HDR output is not affected.
inline constexpr float kDefaultSdrReferenceWhiteNits = 203.0f;
inline std::atomic<float>& sdrReferenceWhiteNits() {
    static std::atomic<float> nits{kDefaultSdrReferenceWhiteNits};
    return nits;
}
// Up to 400 % (about 51-nit white, user request 2026-12-08): on an SDR panel 200 % still
// left the 1-50 nit range that most of a film sits in visibly darker than the same
// file in Windows HDR; 400 % lifts a 10-nit shadow from code 88 to 123 (714-nit
// source), at the cost of flatter highlights above the BT.2390 knee.
inline constexpr int kHdrSdrBrightnessMin = 50, kHdrSdrBrightnessMax = 400;
// The viewer setting's default (user decision 2026-12-06): 130 % = about 156-nit white,
// brighter than the BT.2408 standard. Tools without the UI keep the 203-nit atomic default.
inline constexpr int kHdrSdrBrightnessDefault = 130;
inline float sdrReferenceWhiteForBrightness(int percent) {
    return kDefaultSdrReferenceWhiteNits * 100.0f / float(std::clamp(percent, kHdrSdrBrightnessMin, kHdrSdrBrightnessMax));
}
struct HdrToneMapPeak {float nits;const char* source;};
inline HdrToneMapPeak hdrToneMapPeak(const ColorDescription& c){
    // HLG's existing reference OOTF defines a 1000-nit reference display.
    if(c.transfer==TransferFunction::HLG)return {1000,"HLG-reference"};
    const auto valid=[](float n){return std::isfinite(n)&&n>0&&n<=10000;};
    if(valid(c.hdrMaxCllNits)&&(!valid(c.hdrMaxFallNits)||c.hdrMaxFallNits<=c.hdrMaxCllNits))
        return {std::max(203.0f,c.hdrMaxCllNits),"MaxCLL"};
    // Mastering display capability is only an explicit fallback, not a
    // measurement of the content. Never amplify a dim source up to the target.
    if(valid(c.hdrMasteringPeakNits))return {std::max(203.0f,c.hdrMasteringPeakNits),"mastering-fallback"};
    return {1000,"assumed-fallback"};
}
}
