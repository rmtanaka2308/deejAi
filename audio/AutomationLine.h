#pragma once
#include "ProjectModel.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iterator>
#include <limits>

namespace deejai
{
// What an automation curve does from one sample on: a straight line for the next `length` samples.
// The unit is the parameter's own, so each parameter decides how to turn it into sound.
struct AutomationLine
{
    double value;
    double perSample;
    int length;
};

// Any thread, no allocation. Points follow the model: never empty, in strictly increasing beat order.
// Each call starts from the absolute sample, so no rounding builds up along the song, and costs a binary
// search, so a long curve is never walked. Call again after `length` samples.
inline AutomationLine automationAt(const std::vector<AutomationPoint> &points, std::int64_t sample,
                                   double samplesPerBeat) noexcept
{
    const double beat = double(sample) / samplesPerBeat;
    const auto next = std::upper_bound(points.begin(), points.end(), beat,
                                       [](double at, const AutomationPoint &point) { return at < point.beat; });
    if (next == points.end())
        return {points.back().value, 0, std::numeric_limits<int>::max()};

    // The first sample at or after the next point. Beats have no upper limit, so clamp before converting.
    const double remaining = std::ceil(next->beat * samplesPerBeat) - double(sample);
    const int length = static_cast<int>(std::clamp(remaining, 1.0, double(std::numeric_limits<int>::max())));
    if (next == points.begin())
        return {next->value, 0, length};
    const auto &previous = *std::prev(next);
    const double perBeat = (next->value - previous.value) / (next->beat - previous.beat);
    return {previous.value + perBeat * (beat - previous.beat), perBeat / samplesPerBeat, length};
}
} // namespace deejai
