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

// Weight of each neighbour at 1/8, 2/8 ... 7/8 of the way to the next sample. The eighth
// column stays zero and only rounds the inner loop up to a size compilers vectorise.
struct Interpolator
{
    float weights[taps][8]{};

    // Kaiser window. At this length and shape the response stays within 0.04 dB up to 20 kHz
    // even at 44.1 kHz, where a rounder window would miss bright peaks.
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
        for (int point = 0; point < 7; ++point)
        {
            double sum = 0;
            for (int tap = 0; tap < taps; ++tap)
            {
                const double x = tap - (MasterLimiter::neighbours - 1) - (point + 1) / 8.0;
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
    needs.resize(std::bit_ceil(static_cast<std::uint32_t>(hold + attack + 1)));
    restart();
}

void MasterLimiter::restart() noexcept
{
    channels = {};
    first = last = 0;
    written = 0;
}

// Highest point of the wave between a frame and the next one.
float MasterLimiter::between(const Channel &channel, std::int64_t frame) const noexcept
{
    const auto *wave = channel.wave.data() + ((frame - neighbours + 1) & (ring - 1));
    float values[8]{};
    for (int tap = 0; tap < taps; ++tap)
        for (int point = 0; point < 8; ++point)
            values[point] += wave[tap] * interpolator.weights[tap][point];
    float peak = 0;
    for (float value : values)
        peak = std::max(peak, std::abs(value));
    return peak;
}

int MasterLimiter::process(const float *const *in, int frames, float *const *out, float *const *peaks) noexcept
{
    const auto mask = static_cast<std::uint32_t>(needs.size() - 1);
    int ready = 0;
    for (int i = 0; i < frames; ++i)
    {
        const auto slot = written & (ring - 1);
        // The newest frame whose neighbours have all arrived.
        const auto known = written - neighbours;
        float loudest = 0;
        for (int ch = 0; ch < 2; ++ch)
        {
            auto &channel = channels[ch];
            const float sample = std::abs(in[ch][i]) < loudestValid ? in[ch][i] : 0.0f;
            channel.wave[slot] = channel.wave[slot + ring] = sample;
            const float next = between(channel, known);
            const float peak = std::max({std::abs(channel.wave[known & (ring - 1)]), channel.previous, next});
            channel.previous = next;
            channel.peak[known & (ring - 1)] = peak;
            loudest = std::max(loudest, peak);
        }
        ++written;
        if (known < 0)
            continue;

        const float need = loudest > ceiling ? ceiling / loudest : 1.0f;
        while (first != last && needs[(last - 1) & mask].gain >= need)
            --last;
        needs[last++ & mask] = {known, need};
        const auto frame = known - attack;
        if (frame < 0)
            continue;

        // The lowest gain from hold frames ago up to attack frames ahead.
        while (needs[first & mask].frame < frame - hold)
            ++first;
        const double target = needs[first & mask].gain;
        const auto rounded = [](double value) { return static_cast<std::int32_t>(value * unity); };
        if (frame == 0)
        {
            // Nothing came before, so the first peak does not need a ramp.
            gain = target;
            steps.fill(rounded(gain));
            sum = std::int64_t{steps[0]} * (attack + 1);
        }
        else
        {
            gain = target < gain ? target : target + (gain - target) * recovery;
            // Below float resolution. Returning exactly to 1 leaves quiet music untouched.
            if (1 - gain < 1e-8)
                gain = 1;
            auto &step = steps[frame % (attack + 1)];
            sum -= step;
            step = rounded(gain);
            sum += step;
        }
        // Averaging the last attack frames of targets turns each drop into a ramp that
        // ends exactly on the peak that caused it.
        const auto applied = static_cast<float>(static_cast<double>(sum) / (std::int64_t{unity} * (attack + 1)));
        for (int ch = 0; ch < 2; ++ch)
        {
            const auto from = frame & (ring - 1);
            out[ch][ready] = channels[ch].wave[from] * applied;
            if (peaks)
                peaks[ch][ready] = channels[ch].peak[from] * applied;
        }
        ++ready;
    }
    return ready;
}
} // namespace deejai
