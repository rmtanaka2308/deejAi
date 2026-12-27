// Optimized in Debug too, for the same reason and in the same way as TimeStretch.cpp.
#if defined(_MSC_VER) && defined(_DEBUG)
#pragma runtime_checks("", off)
#pragma optimize("gt", on)
#endif

#include "Resampler.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace deejai::media::detail
{
namespace
{
// A low-pass filter (windowed sinc) centered on each output frame. This length closes it within 2.5 kHz at a rate of
// 48000, so moving a song up by 2 semitones keeps everything up to 18.9 kHz of the original, which becomes 21 kHz.
constexpr std::size_t kTaps = 96;
constexpr std::int64_t kHalf = kTaps / 2;
// Kaiser window: what is stopped stays about 80 dB down. The transition is the width that this shape and length give,
// as a fraction of the sample rate.
constexpr double kBeta = 7.86;
constexpr double kTransition = 5.0 / kTaps;
// The filter is computed at this many points between two input frames, with a straight line between them. The error of
// the line is below -100 dB.
constexpr std::size_t kPhases = 512;

// Modified Bessel function of order zero. The standard one is missing in some libraries.
double bessel0(double x)
{
    double sum = 1;
    double term = 1;
    for (int k = 1; term > sum * 1e-12; ++k)
    {
        term *= (x / (2 * k)) * (x / (2 * k));
        sum += term;
    }
    return sum;
}

std::vector<float> makeFilter(double step)
{
    // Fully closed where the output, or the input when it is read slower, can hold no more: beyond it, a tone would
    // come back as another note.
    const double cutoff = std::min(1.0, 1.0 / step) - kTransition; // as a fraction of half the rate, at -6 dB
    std::vector<float> filter;
    filter.reserve((kPhases + 1) * kTaps);
    for (std::size_t phase = 0; phase <= kPhases; ++phase)
    {
        std::array<double, kTaps> taps{};
        double sum = 0;
        for (std::size_t t = 0; t < kTaps; ++t)
        {
            const double x = static_cast<double>(t) - static_cast<double>(kHalf - 1) -
                             static_cast<double>(phase) / static_cast<double>(kPhases);
            const double edge = x / static_cast<double>(kHalf);
            const double angle = std::numbers::pi * x;
            const double sinc = x == 0 ? cutoff : std::sin(angle * cutoff) / angle;
            taps[t] = sinc * bessel0(kBeta * std::sqrt(std::max(0.0, 1 - edge * edge)));
            sum += taps[t];
        }
        for (const double tap : taps) // The same level at every phase, or a steady sound would tremble.
            filter.push_back(static_cast<float>(tap / sum));
    }
    return filter;
}
} // namespace

Resampler::Resampler(std::size_t channels, double step, std::int64_t firstInput)
    : channels_(channels), step_(step), first_(firstInput - kHalf), filter_(makeFilter(step)),
      held_(channels, std::vector<float>(static_cast<std::size_t>(kHalf))) // silence before the first frame
{
}

std::int64_t Resampler::inputNeededFor(std::size_t frames) const noexcept
{
    const auto last = position_ + static_cast<std::int64_t>(frames) - 1;
    return static_cast<std::int64_t>(std::floor(static_cast<double>(last) * step_)) + kHalf + 1;
}

std::int64_t Resampler::inputEnd() const noexcept
{
    return first_ + static_cast<std::int64_t>(held_[0].size());
}

void Resampler::push(const float *interleaved, std::size_t frames)
{
    for (std::size_t c = 0; c < channels_; ++c)
        for (std::size_t i = 0; i < frames; ++i)
            held_[c].push_back(interleaved[i * channels_ + c]);
}

void Resampler::read(float *interleaved, std::size_t frames)
{
    std::array<float, kTaps> taps{};
    for (std::size_t i = 0; i < frames; ++i)
    {
        // Always computed from the start of the song, so rounding never adds up.
        const double at = static_cast<double>(position_ + static_cast<std::int64_t>(i)) * step_;
        const double whole = std::floor(at);
        const double phase = (at - whole) * static_cast<double>(kPhases);
        const auto row = std::min(kPhases - 1, static_cast<std::size_t>(phase));
        const auto fraction = static_cast<float>(phase - static_cast<double>(row));
        const float *near = &filter_[row * kTaps];
        const float *next = near + kTaps;
        for (std::size_t t = 0; t < kTaps; ++t)
            taps[t] = near[t] + fraction * (next[t] - near[t]);

        const auto from = static_cast<std::size_t>(static_cast<std::int64_t>(whole) - kHalf + 1 - first_);
        for (std::size_t c = 0; c < channels_; ++c)
        {
            const float *input = &held_[c][from];
            // Eight sums side by side, which the compiler can turn into one vector instruction. It may not reorder
            // the additions of a single sum by itself.
            std::array<float, 8> sums{};
            for (std::size_t t = 0; t < kTaps; t += sums.size())
                for (std::size_t lane = 0; lane < sums.size(); ++lane)
                    sums[lane] += input[t + lane] * taps[t + lane];
            float sum = 0;
            for (const float part : sums)
                sum += part;
            interleaved[i * channels_ + c] = sum;
        }
    }
    position_ += static_cast<std::int64_t>(frames);

    const auto oldest = static_cast<std::int64_t>(std::floor(static_cast<double>(position_) * step_)) - kHalf + 1;
    const auto unused = std::clamp<std::int64_t>(oldest - first_, 0, static_cast<std::int64_t>(held_[0].size()));
    for (auto &channel : held_)
        channel.erase(channel.begin(), channel.begin() + unused);
    first_ += unused;
}
} // namespace deejai::media::detail
