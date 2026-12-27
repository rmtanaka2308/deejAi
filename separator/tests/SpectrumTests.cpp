// The spectrum around the model (#435): the same numbers as torch.stft and torch.istft in the original.
#include "SegmentSpectrum.h"
#include "TestSupport.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <complex>
#include <numbers>

using namespace deejai::separator;

namespace
{
constexpr double kTau = 2 * std::numbers::pi;

double window(int i)
{
    return 0.5 - 0.5 * std::cos(kTau * i / SegmentSpectrum::kWindow);
}

// Straight from the definition, one value at a time.
std::complex<double> expected(const std::vector<float> &samples, int bin, int column)
{
    std::complex<double> sum;
    for (int i = 0; i < SegmentSpectrum::kWindow; ++i)
    {
        auto at = std::abs(std::int64_t{column} * SegmentSpectrum::kStep - 1536 + i);
        if (at >= kSegmentFrames)
            at = 2 * (kSegmentFrames - 1) - at;
        sum += window(i) * samples[static_cast<std::size_t>(at)] *
               std::polar(1.0, -kTau * bin * i / SegmentSpectrum::kWindow);
    }
    return sum / 64.0;
}

struct Parts
{
    std::vector<float> real = std::vector<float>(SegmentSpectrum::kValues);
    std::vector<float> imaginary = std::vector<float>(SegmentSpectrum::kValues);
};
} // namespace

TEST_CASE("The spectrum has the values of the definition, also in the columns mirrored at the ends", "[spectrum]")
{
    const auto song = test::noise(kSegmentFrames, 1);
    Parts parts;
    SegmentSpectrum spectrum;
    spectrum.forward(song.samples, parts.real, parts.imaginary);

    for (const int column : {0, 1, 2, 167, 333, 334, 335})
        for (const int bin : {0, 1, 100, 1023, 2047})
        {
            CAPTURE(column, bin);
            const auto value = expected(song.samples, bin, column);
            const auto at = static_cast<std::size_t>(bin) * SegmentSpectrum::kColumns + column;
            // Values go up to about 1 here, and 32-bit float has seven digits.
            CHECK(std::abs(parts.real[at] - value.real()) < 1e-5);
            CHECK(std::abs(parts.imaginary[at] - value.imag()) < 1e-5);
        }
}

TEST_CASE("The sound comes back from the spectrum, on top of what was there", "[spectrum]")
{
    // Below the highest bin, which the model does not have.
    std::vector<float> samples(kSegmentFrames);
    for (std::size_t i = 0; i < samples.size(); ++i)
        for (const double frequency : {55.0, 440.3, 3000.7, 15000.1})
            samples[i] += static_cast<float>(0.2 * std::sin(kTau * frequency * static_cast<double>(i) / kSampleRate));
    Parts parts;
    SegmentSpectrum spectrum;
    spectrum.forward(samples, parts.real, parts.imaginary);
    std::vector<float> back(samples.size(), 0.25f);
    spectrum.addInverse(parts.real, parts.imaginary, back);

    // Near the ends the original has fewer columns than it needs, and the mirrored sound has a corner that reaches the
    // highest bin. Both stay within one window, where the segments overlap.
    double worst = 0;
    for (std::size_t i = SegmentSpectrum::kWindow; i < samples.size() - SegmentSpectrum::kWindow; ++i)
        worst = std::max(worst, std::abs(back[i] - 0.25 - samples[i]));
    // -100 dB. No 16-bit file can hold a smaller difference.
    CHECK(worst < 1e-5);

    // The first frame of all: only column 0 has something there, but all that the original would add count.
    double sum = 0, weight = 0;
    constexpr int at = 700;
    for (int column = -2; column <= 2; ++column)
    {
        const int i = at + 1536 - column * SegmentSpectrum::kStep;
        if (i < 0 || i >= SegmentSpectrum::kWindow)
            continue;
        weight += window(i) * window(i);
        if (column >= 0)
            sum += window(i) * window(i) * samples[at];
    }
    CHECK(std::abs(back[at] - 0.25 - sum / weight) < 1e-3);
}
