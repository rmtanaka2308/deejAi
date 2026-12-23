#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

namespace deejai
{
// Turns everything below a corner frequency up or down, or everything above it, with a steep eighth-order
// Butterworth slope. Two channels, no delay, no allocation.
//
// The gain only decides how the outputs of the filter are mixed. What the filter remembers depends on the sound
// alone, so a moving gain acts on the exact sample, never disturbs the filter, and a gain of 1 returns every
// sample untouched. With w as the frequency relative to the corner, the response of the low side is
// |H|^2 = (gain^2 + w^16) / (1 + w^16), and the high side mirrors it.
class ShelfFilter
{
  public:
    static constexpr int order = 8;
    using Frame = std::array<double, 2>;

    // Tangent of half the corner's angle, clear of half the sample rate. Costs a tan(), so compute it once.
    static double warp(double hz, double sampleRate) noexcept
    {
        return std::tan(std::numbers::pi * std::min(hz / sampleRate, 0.45));
    }

    // Forgets the sound and moves the corner at once.
    void reset(double newWarp) noexcept
    {
        state = {};
        moving = 0;
        setWarp(newWarp);
    }

    // Moves the corner over the next frames, because a jump would be heard.
    void moveTo(double newWarp, int frames) noexcept
    {
        target = newWarp;
        step = (newWarp - current) / frames;
        moving = frames;
    }

    bool isMoving() const noexcept
    {
        return moving > 0;
    }

    double corner() const noexcept
    {
        return target;
    }

    // Whether what is left of the sound is far below what a float can add to anything audible.
    bool isQuiet() const noexcept
    {
        double most = 0;
        for (const auto &frame : state)
            most = std::max({most, std::abs(frame[0]), std::abs(frame[1])});
        return most < 1e-12;
    }

    // `root` is the eighth root of the gain on the chosen side.
    template <bool lowSide> void process(Frame &sound, double root) noexcept
    {
        if (moving > 0)
            setWarp(--moving == 0 ? target : current + step);
        for (int channel = 0; channel < 2; ++channel)
        {
            // Eight integrators in a row. Solve the loop for its first input, then let it run down the row.
            double carried = 0, sum = 0;
            for (int k = order - 1; k >= 0; --k)
            {
                carried = current * carried + state[k][channel];
                sum += weights[k] * carried;
            }
            const double top = (sound[channel] - sum) * scale;
            double outputs[order], input = top;
            for (int k = order - 1; k >= 0; --k)
            {
                const double output = current * input + state[k][channel];
                state[k][channel] = 2 * output - state[k][channel];
                outputs[k] = input = output;
            }
            if (root == 1)
                continue;
            // Weighted by powers of the root, from 8 at the far end of the chosen side to 0 at the other.
            double mix = lowSide ? weights[0] * outputs[0] : weights[order] * top;
            if constexpr (lowSide)
            {
                for (int k = 1; k < order; ++k)
                    mix = mix * root + weights[k] * outputs[k];
                mix = mix * root + weights[order] * top;
            }
            else
                for (int k = order - 1; k >= 0; --k)
                    mix = mix * root + weights[k] * outputs[k];
            sound[channel] = mix;
        }
    }

  private:
    // Coefficients of the Butterworth polynomial.
    static inline const std::array<double, order + 1> weights = [] {
        constexpr double angle = std::numbers::pi / (2 * order);
        std::array<double, order + 1> table{1};
        for (int k = 1; k <= order; ++k)
            table[k] = table[k - 1] * std::cos((k - 1) * angle) / std::sin(k * angle);
        return table;
    }();

    void setWarp(double value) noexcept
    {
        current = value;
        double sum = 0;
        for (int k = 0; k < order; ++k)
            sum = (sum + weights[k]) * current;
        scale = 1 / (1 + sum);
    }

    std::array<Frame, order> state{};
    double current = 0, target = 0, step = 0, scale = 1;
    int moving = 0;
};
} // namespace deejai
