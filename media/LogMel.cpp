#include "LogMel.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstdint>
#include <numbers>
#include <utility>

namespace deejai::media::detail
{
namespace
{
constexpr int fftSize = 1024;
constexpr double tau = 2 * std::numbers::pi;

// Slaney scale, linear below 1 kHz. The checkpoint uses unnormalised triangles.
auto melFilters()
{
    const double step = std::log(6.4) / 27;
    constexpr double low = 30 * 0.015;
    const double high = 15 + std::log(11.0) / step;
    std::array<double, bands + 2> edges{};
    for (int i = 0; i < bands + 2; ++i)
    {
        const double mel = low + (high - low) * i / (bands + 1);
        edges[i] = mel < 15 ? mel / 0.015 : 1000 * std::exp((mel - 15) * step);
    }

    std::array<std::vector<std::pair<int, float>>, bands> filters;
    for (int b = 0; b < bands; ++b)
        for (int k = 0; k <= fftSize / 2; ++k)
        {
            const double hz = static_cast<double>(modelRate * k) / fftSize;
            const double weight = std::min((hz - edges[b]) / (edges[b + 1] - edges[b]),
                                           (edges[b + 2] - hz) / (edges[b + 2] - edges[b + 1]));
            if (weight > 0)
                filters[b].emplace_back(k, static_cast<float>(weight));
        }
    return filters;
}

struct Spectrum
{
    std::array<float, fftSize> window;
    std::array<int, fftSize> reversed{};
    std::array<std::complex<float>, fftSize / 2> roots;
    std::array<std::complex<float>, fftSize> bins;

    Spectrum()
    {
        for (int i = 0; i < fftSize; ++i)
        {
            window[i] = static_cast<float>(0.5 * (1 - std::cos(tau * i / fftSize)));
            reversed[i] = reversed[i / 2] / 2 + (i % 2) * (fftSize / 2);
        }
        for (int i = 0; i < fftSize / 2; ++i)
            roots[i] = static_cast<std::complex<float>>(std::polar(1.0, -tau * i / fftSize));
    }

    auto magnitudes(std::span<const float> audio, std::int64_t center)
    {
        // Reflect both boundaries to center the first frame at sample zero.
        const auto period = 2 * static_cast<std::int64_t>(audio.size() - 1);
        for (int i = 0; i < fftSize; ++i)
        {
            const auto offset = period ? std::abs(center + i - fftSize / 2) % period : 0;
            bins[reversed[i]] = window[i] * audio[std::min(offset, period - offset)];
        }
        for (int width = 2; width <= fftSize; width *= 2)
            for (int i = 0; i < fftSize; i += width)
                for (int j = 0; j < width / 2; ++j)
                {
                    auto &a = bins[i + j];
                    auto &b = bins[i + j + width / 2];
                    const auto product = roots[j * fftSize / width] * b;
                    b = a - product;
                    a += product;
                }

        std::array<float, fftSize / 2 + 1> result;
        for (int i = 0; i <= fftSize / 2; ++i)
            result[i] = std::sqrt(std::norm(bins[i])) / std::sqrt(static_cast<float>(fftSize));
        return result;
    }
};
} // namespace

std::vector<float> logMel(std::span<const float> mono)
{
    constexpr int hop = modelRate / framesPerSecond;
    const auto filters = melFilters();
    Spectrum spectrum;
    std::vector<float> data;
    data.reserve((1 + mono.size() / hop) * bands);
    for (std::size_t center = 0; center <= mono.size(); center += hop)
    {
        const auto magnitudes = spectrum.magnitudes(mono, static_cast<std::int64_t>(center));
        for (const auto &filter : filters)
        {
            float energy = 0;
            for (const auto &[bin, weight] : filter)
                energy += magnitudes[bin] * weight;
            data.push_back(std::log1p(1000.0f * energy));
        }
    }
    return data;
}
} // namespace deejai::media::detail
