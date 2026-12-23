#include "Loudness.h"
#include "ProjectModel.h"

#include <algorithm>
#include <cmath>
#include <numbers>
#include <stdexcept>

namespace deejai::media
{
namespace
{
// 24 dB above full scale. WavReader only removes what lies 120 dB above it, and its limit has to stay there because it
// also changes what the time stretch plays. But one damaged sample between the two limits would make the whole song
// measure as extremely loud, and the gain would almost silence it.
constexpr double kLoudestSample = 16;

constexpr double kAbsoluteGateLufs = -70;
constexpr double kRelativeGate = 0.1; // -10 LU
constexpr std::size_t kStepsPerBlock = 4;

// b0, b1, b2 or 1, a1, a2 of the second order filters in BS.1770-4.
using Coefficients = std::array<double, 3>;
constexpr double kTableRate = 48000;
constexpr Coefficients kHeadB{1.53512485958697, -2.69169618940638, 1.19839281085285};
constexpr Coefficients kHeadA{1.0, -1.69065929318241, 0.73248077421585};
constexpr Coefficients kHighPassB{1.0, -2.0, 1.0};
constexpr Coefficients kHighPassA{1.0, -1.99004745483398, 0.99007225036621};
// Where each of them bends the most, in Hz. Being a little off changes nothing that can be measured.
constexpr double kHeadCorner = 1682;
constexpr double kHighPassCorner = 38;

// The standard only has a table for 48 kHz and asks for the same frequency response at the other rates. This undoes the
// bilinear transform of the table and applies it again with every frequency multiplied by ratio.
Coefficients stretched(const Coefficients &table, double ratio)
{
    const double constant = table[0] + table[1] + table[2];
    const double linear = 2 * (table[0] - table[2]) * ratio;
    const double square = (table[0] - table[1] + table[2]) * ratio * ratio;
    return {constant + linear + square, 2 * (constant - square), constant - linear + square};
}

// The 0.691 cancels what the filters add to a tone of 997 Hz.
double lufs(double power)
{
    return -0.691 + 10 * std::log10(power);
}

// Mean of the blocks above the gate, or 0 without any.
double meanAbove(const std::vector<double> &blocks, double gate)
{
    double sum = 0;
    std::size_t count = 0;
    for (const double power : blocks)
        if (power > gate)
        {
            sum += power;
            ++count;
        }
    return count > 0 ? sum / static_cast<double>(count) : 0;
}
} // namespace

LoudnessMeter::LoudnessMeter(int sampleRate, int channels)
    : rate_(sampleRate), channels_(static_cast<std::size_t>(channels)), filters_{}, memory_{}
{
    if (sampleRate <= 0 || channels < 1 || channels > 2)
        throw std::invalid_argument("Invalid sample rate or number of channels");
    const auto design = [&](const Coefficients &tableB, const Coefficients &tableA, double corner) {
        // The response is exact at this frequency. A rate too low to have the corner matches the middle of its band.
        const double matched = std::numbers::pi * std::min(corner, sampleRate / 4.0);
        const double ratio = std::tan(matched / kTableRate) / std::tan(matched / sampleRate);
        const auto b = stretched(tableB, ratio);
        const auto a = stretched(tableA, ratio);
        return Filter{b[0] / a[0], b[1] / a[0], b[2] / a[0], a[1] / a[0], a[2] / a[0]};
    };
    filters_ = {design(kHeadB, kHeadA, kHeadCorner), design(kHighPassB, kHighPassA, kHighPassCorner)};
}

std::int64_t LoudnessMeter::stepStart(std::size_t step) const
{
    return static_cast<std::int64_t>(step) * rate_ / 10;
}

void LoudnessMeter::add(std::span<const float> interleaved)
{
    auto stepEnd = stepStart(energies_.size() + 1);
    for (std::size_t i = 0; i < interleaved.size(); i += channels_)
    {
        for (std::size_t channel = 0; channel < channels_; ++channel)
        {
            double sample = interleaved[i + channel];
            if (!(std::abs(sample) <= kLoudestSample)) // Also true for NaN.
                sample = 0;
            peak_ = std::max(peak_, std::abs(sample));
            for (std::size_t stage = 0; stage < filters_.size(); ++stage)
            {
                const auto &filter = filters_[stage];
                auto &memory = memory_[channel][stage];
                const double out = filter.b0 * sample + memory.first;
                memory.first = filter.b1 * sample - filter.a1 * out + memory.second;
                memory.second = filter.b2 * sample - filter.a2 * out;
                sample = out;
            }
            stepEnergy_ += sample * sample;
        }
        if (++frames_ == stepEnd)
        {
            energies_.push_back(stepEnergy_);
            stepEnergy_ = 0;
            stepEnd = stepStart(energies_.size() + 1);
        }
    }
}

Loudness LoudnessMeter::result() const
{
    Loudness result;
    if (peak_ > 1e-6)
        result.peakDbfs = 20 * std::log10(peak_);

    // Blocks of 400 ms, one every 100 ms. What does not fill the last one stays out, as the standard asks.
    std::vector<double> blocks;
    for (std::size_t first = 0; first + kStepsPerBlock <= energies_.size(); ++first)
    {
        double energy = 0;
        for (std::size_t step = first; step < first + kStepsPerBlock; ++step)
            energy += energies_[step];
        const auto frames = static_cast<double>(stepStart(first + kStepsPerBlock) - stepStart(first));
        blocks.push_back((channels_ == 1 ? 2 : 1) * energy / frames);
    }
    const double absoluteGate = std::pow(10, (kAbsoluteGateLufs + 0.691) / 10);
    const double ungated = meanAbove(blocks, absoluteGate);
    if (ungated > 0)
        result.integratedLufs = lufs(meanAbove(blocks, std::max(absoluteGate, ungated * kRelativeGate)));
    return result;
}

double gainToTarget(const Loudness &loudness)
{
    static_assert(kMaxLoudnessGainDb <= kMaxVolumeDb);
    if (!loudness.integratedLufs)
        return 0;
    return std::clamp(kTargetLufs - *loudness.integratedLufs, kMinVolumeDb, kMaxLoudnessGainDb);
}
} // namespace deejai::media
