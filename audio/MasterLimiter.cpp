#include "MasterLimiter.h"
#include <algorithm>
#include <bit>
#include <cmath>

namespace deejai
{
namespace
{
constexpr int taps = 2 * MasterLimiter::neighbours;
// Samples louder than +120 dBFS are damage, not music. NaN fails the comparison too.
constexpr float loudestValid = 1e6f;

// Weight of each neighbour at 1/16, 2/16 ... 15/16 of the way to the next sample. The last
// column stays zero and only rounds the inner loop up to a size compilers vectorise. A crest
// halfway between two points reads at most 0.04 dB low, at the highest possible frequency.
struct Interpolator
{
    static constexpr int points = 16;
    float weights[taps][points]{};

    // Kaiser window. This shape keeps the response flat up to 20 kHz even at 44.1 kHz, where a
    // rounder window would miss bright peaks.
    static double window(double x) noexcept
    {
        constexpr double shape = 4;
        const double half = shape / 2 * std::sqrt(std::max(0.0, 1 - x * x));
        double sum = 1, term = 1;
        for (int k = 1; k < 20; ++k)
        {
            term *= half / k * (half / k);
            sum += term;
        }
        return sum;
    }

    Interpolator() noexcept
    {
        constexpr double pi = 3.14159265358979323846;
        for (int point = 0; point < points - 1; ++point)
        {
            double sum = 0;
            for (int tap = 0; tap < taps; ++tap)
            {
                const double x = tap - (MasterLimiter::neighbours - 1) - (point + 1) / double(points);
                weights[tap][point] =
                    static_cast<float>(std::sin(pi * x) / (pi * x) * window(x / MasterLimiter::neighbours));
                sum += weights[tap][point];
            }
            for (auto &tap : weights)
                tap[point] = static_cast<float>(tap[point] / sum);
        }
    }
};
const Interpolator interpolator;
} // namespace

MasterLimiter::MasterLimiter(int sampleRate)
    // Holding for one cycle of 40 Hz keeps the gain still inside each cycle of a bass note.
    : hold(sampleRate / 40), recovery(std::exp(-1.0 / (0.1 * sampleRate)))
{
    // The window has hold + attack + 1 frames, and a new one enters before the oldest leaves.
    needs.resize(std::bit_ceil(static_cast<std::uint32_t>(hold + attack + 2)));
    release();
}

// Back to a gain of 1, with no peak known.
void MasterLimiter::release() noexcept
{
    gain = 1;
    steps.fill(unity);
    sum = std::int64_t{unity} * (attack + 1);
    needs.front() = {written - neighbours - 1, 1.0f};
    first = 0;
    last = 1;
}

// Highest point of the wave between a frame and the next one.
float MasterLimiter::between(const Channel &channel, std::int64_t frame) const noexcept
{
    const auto *wave = channel.wave.data() + ((frame - neighbours + 1) & (ring - 1));
    float values[Interpolator::points]{};
    for (int tap = 0; tap < taps; ++tap)
        for (int point = 0; point < Interpolator::points; ++point)
            values[point] += wave[tap] * interpolator.weights[tap][point];
    float peak = 0;
    for (float value : values)
        peak = std::max(peak, std::abs(value));
    return peak;
}

// Queues the gain that a frame needs. All its neighbours must have arrived.
void MasterLimiter::measure(std::int64_t frame) noexcept
{
    float loudest = 0;
    for (auto &channel : channels)
    {
        const float next = between(channel, frame);
        loudest = std::max({loudest, std::abs(channel.wave[frame & (ring - 1)]), channel.previous, next});
        channel.previous = next;
    }
    // The extra headroom comes in gradually, so crossing the threshold is not a step.
    const float level = std::max(target, 2 * threshold - loudest);
    const float need = loudest > threshold ? level / loudest : 1.0f;
    const auto mask = static_cast<std::uint32_t>(needs.size() - 1);
    while (first != last && needs[(last - 1) & mask].gain >= need)
        --last;
    needs[last++ & mask] = {frame, need};
}

// Applies the final gain to a frame.
void MasterLimiter::settle(std::int64_t frame) noexcept
{
    const auto mask = static_cast<std::uint32_t>(needs.size() - 1);
    // Around a splice the gain only looks ahead, which is all the ceiling needs. Sound made of
    // two pieces must not hold down what comes after it.
    const bool splicing = frame < spliceEnd;
    const auto oldest = splicing ? frame : frame - hold;
    while (last - first > 1 && needs[first & mask].frame < oldest)
        ++first;
    const double lowest = needs[first & mask].gain;
    gain = lowest < gain || splicing ? lowest : lowest + (gain - lowest) * recovery;
    // Below float resolution. Returning exactly to 1 leaves quiet music untouched.
    if (1 - gain < 1e-8)
        gain = 1;
    auto &step = steps[frame % (attack + 1)];
    sum -= step;
    step = static_cast<std::int32_t>(gain * unity);
    sum += step;
    // Averaging the last attack frames of targets turns each drop into a ramp that ends
    // exactly on the peak that caused it.
    const auto applied = static_cast<float>(static_cast<double>(sum) / (std::int64_t{unity} * (attack + 1)));
    const auto slot = frame & (ring - 1);
    for (auto &channel : channels)
        channel.wave[slot] = channel.wave[slot + ring] = channel.wave[slot] * applied;
}

void MasterLimiter::process(const float *const *in, int frames, float *const *out) noexcept
{
    for (int i = 0; i < frames; ++i)
    {
        const auto slot = written & (ring - 1);
        for (int ch = 0; ch < 2; ++ch)
        {
            const float sample = std::abs(in[ch][i]) < loudestValid ? in[ch][i] : 0.0f;
            channels[ch].wave[slot] = channels[ch].wave[slot + ring] = sample;
        }
        measure(written - neighbours);
        const auto ready = written - lookAhead;
        settle(ready);
        for (int ch = 0; ch < 2; ++ch)
            out[ch][i] = channels[ch].wave[ready & (ring - 1)];
        ++written;
    }
}

void MasterLimiter::splice(int frames, float *heard) noexcept
{
    // The frames still inside get their gain now. From here on they count as sound recorded at
    // that level, so the new sound starts from a gain of 1 without a step in the wave.
    for (auto frame = written - lookAhead; frame < written; ++frame)
        settle(frame);
    release();
    spliceEnd = written + frames;
    // The last ones wait for neighbours from the other side of the cut. If those raise a peak,
    // there is still a whole ramp ahead to bring it down.
    for (int ch = 0; ch < 2; ++ch)
    {
        heard[ch] = channels[ch].wave[(written - 1) & (ring - 1)];
        channels[ch].previous = between(channels[ch], written - neighbours - 1);
    }
}
} // namespace deejai
