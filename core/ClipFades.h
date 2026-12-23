#pragma once
#include "ClipTime.h"
#include <algorithm>
#include <cmath>

namespace deejai
{
struct ClipFades
{
    std::int64_t inSamples, outSamples;
    bool operator==(const ClipFades &) const = default;
};

// Validated clips only, in samples as they are heard. Scale before rounding so the two
// edges keep their relative lengths, even if both exceed the entire clip.
inline ClipFades effectiveFades(const Clip &clip, int sampleRate, double bpm)
{
    const auto in = clip.fadeInBeats;
    const auto out = clip.fadeOutBeats;
    const double samplesPerBeat = sampleRate * 60.0 / bpm;
    const auto length = heardRange(clip).length();
    if ((in + out) * samplesPerBeat >= length)
    {
        const auto largest = std::max(in, out);
        const double fraction = (in / largest) / (in / largest + out / largest);
        const auto first = std::llround(fraction * length);
        return {first, length - first};
    }
    const std::int64_t first = std::llround(in * samplesPerBeat);
    return {first, std::min<std::int64_t>(length - first, std::llround(out * samplesPerBeat))};
}
} // namespace deejai
