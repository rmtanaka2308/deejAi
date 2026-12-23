#include "KeyEnergyAnalysis.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <stdexcept>
#include <utility>

#include <keyfinder/keyfinder.h>

namespace deejai::media
{
namespace
{
// Indexed by pitch class from C to B. A relative pair shares a wheel position.
constexpr std::array majorNumbers{8, 3, 10, 5, 12, 7, 2, 9, 4, 11, 6, 1};
constexpr std::array minorNumbers{5, 12, 7, 2, 9, 4, 11, 6, 1, 8, 3, 10};
constexpr double silencePower = 1e-8; // -80 dBFS, above 16-bit quantization noise.

int wheelNumber(MusicalKey key)
{
    const auto &numbers = key.mode == Mode::Major ? majorNumbers : minorNumbers;
    return numbers.at(static_cast<std::size_t>(key.tonic));
}

double squareSum(std::span<const float> samples)
{
    double sum = 0;
    for (double sample : samples)
        sum += sample * sample;
    if (!std::isfinite(sum))
        throw std::invalid_argument("Non-finite audio sample");
    return sum;
}

void analyzePitch(KeyEnergyAnalysis &result, std::span<const float> mono, std::size_t rate,
                  const AnalysisControl &control)
{
    // libkeyfinder 2.2.8 locks FFTW plan creation but not destruction.
    static std::mutex planMutex;
    const std::lock_guard lock(planMutex);
    KeyFinder::KeyFinder finder;
    std::vector<double> total(BANDS);
    std::array<std::size_t, KeyFinder::SILENCE> counts{};
    std::size_t tonalSections = 0;

    // Match libkeyfinder's decimator. Its final flush advances a deque iterator
    // past the end for incomplete groups, so zero-pad the last group ourselves.
    const auto factor = static_cast<unsigned>(rate / 2 / (KeyFinder::getLastFrequency() * 1.10));
    if (!factor)
        return;
    const auto sectionSize = 8 * rate;
    const auto totalSize = static_cast<double>(mono.size());
    while (!mono.empty())
    {
        control.report(1 - static_cast<double>(mono.size()) / totalSize);
        control.throwIfCancelled();
        const auto samples = mono.first(std::min(mono.size(), sectionSize));
        mono = mono.subspan(samples.size());
        if (squareSum(samples) <= silencePower * samples.size())
            continue;

        KeyFinder::AudioData audio;
        audio.setChannels(1);
        audio.setFrameRate(static_cast<unsigned>(rate));
        const auto size = static_cast<unsigned>(samples.size());
        audio.addToSampleCount((size + factor - 1) / factor * factor);
        for (unsigned i = 0; i < size; ++i)
            audio.setSample(i, samples[i]);

        KeyFinder::Workspace workspace;
        finder.progressiveChromagram(std::move(audio), workspace);
        finder.finalChromagram(workspace);
        const auto chroma = workspace.chromagram->collapseToOneHop();
        // Weight section means by frame count, including the partial tail.
        // Classification uses cosine similarity, independent of overall scale.
        for (std::size_t i = 0; i < total.size(); ++i)
            total[i] += chroma[i] * workspace.chromagram->getHops();
        if (samples.size() == sectionSize)
        {
            const auto key = finder.keyOfChromagram(workspace);
            if (key != KeyFinder::SILENCE)
            {
                ++counts[key];
                ++tonalSections;
            }
        }
    }

    const auto key = finder.keyOfChromaVector(total, KeyFinder::toneProfileMajor(), KeyFinder::toneProfileMinor());
    if (key == KeyFinder::SILENCE)
        return;
    // libkeyfinder enumerates major/minor pairs starting at A.
    result.key = MusicalKey{static_cast<PitchClass>((9 + key / 2) % 12), key % 2 ? Mode::Minor : Mode::Major};
    if (tonalSections >= 2)
        result.sectionAgreement = static_cast<double>(counts[key]) / tonalSections;
}
} // namespace

std::string_view camelot(MusicalKey key)
{
    constexpr std::array minor{"1A", "2A", "3A", "4A", "5A", "6A", "7A", "8A", "9A", "10A", "11A", "12A"};
    constexpr std::array major{"1B", "2B", "3B", "4B", "5B", "6B", "7B", "8B", "9B", "10B", "11B", "12B"};
    return (key.mode == Mode::Major ? major : minor)[wheelNumber(key) - 1];
}

bool keysCompatible(MusicalKey first, MusicalKey second)
{
    const int distance = std::abs(wheelNumber(first) - wheelNumber(second));
    return distance == 0 || (first.mode == second.mode && (distance == 1 || distance == 11));
}

KeyEnergyAnalysis analyzeKeyEnergy(std::span<const float> mono, int sampleRate, const AnalysisControl &control)
{
    if (sampleRate <= 0)
        throw std::invalid_argument("Invalid audio sample rate");
    const auto rate = static_cast<std::size_t>(sampleRate);
    KeyEnergyAnalysis result;
    double sum = 0;
    for (std::size_t k = 0; k * rate / 2 < mono.size(); ++k)
    {
        const auto start = k * rate / 2;
        const auto end = std::min(mono.size(), (k + 1) * rate / 2);
        if (start == end)
            continue;
        const double power = squareSum(mono.subspan(start, end - start));
        sum += power;
        const double db = 10 * std::log10(std::max(1e-12, power / (end - start)));
        result.energy.push_back({static_cast<std::int64_t>(start), db});
    }
    if (mono.size() >= 4 * rate && sum > silencePower * mono.size())
        analyzePitch(result, mono, rate, control);
    return result;
}
} // namespace deejai::media
