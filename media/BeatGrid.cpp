#include "BeatGrid.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>

namespace deejai::media
{
namespace
{
// Tuned on generated audio only, where the output of the model for a steady beat varies by
// up to 0.75% over 16 beats and a step from 120 to 126 BPM varies by 5.3%.
constexpr std::size_t spanBeats = 16;         // Also the shortest steady run.
constexpr double maxSpanSpread = 0.02;        // Longest over shortest 16 beats of a run, minus 1.
constexpr double maxIntervalDeviation = 0.12; // One 20 ms model frame is 7% of a beat at 200 BPM.
constexpr double maxTempoDifference = 0.02;   // Between runs that count as the same tempo.
constexpr double minSteadyMusic = 0.5;        // Below this the beat is not clear at any tempo.
constexpr double minMainTempoShare = 0.9;     // Of the steady music, or the tempo changes.
constexpr double minSteadyShare = 0.9;        // Of the audible music, to call it steady.
constexpr double longGapSeconds = 8;          // 16 beats at 120 BPM.
constexpr double audibleDbfs = -60;           // Quieter windows at both ends are not music.
constexpr std::array barLengths{2, 3, 4, 5, 6, 7};

// Inclusive beat indices. Times are in samples, clipped to the audible music.
struct Run
{
    std::size_t first, last;
    double period, start, end;

    double length() const
    {
        return end - start;
    }
};

std::size_t steadyRunEnd(std::span<const std::int64_t> beats, std::size_t first)
{
    double shortest = std::numeric_limits<double>::infinity();
    double longest = 0;
    for (auto last = first; last + 1 < beats.size(); ++last)
    {
        const auto next = last + 1;
        const auto interval = static_cast<double>(beats[next] - beats[last]);
        const auto from = last - std::min(last - first, spanBeats);
        if (from < last)
        {
            const double mean = static_cast<double>(beats[last] - beats[from]) / static_cast<double>(last - from);
            if (std::abs(interval - mean) > maxIntervalDeviation * mean)
                return last;
        }
        if (next - first >= spanBeats)
        {
            const auto span = static_cast<double>(beats[next] - beats[next - spanBeats]);
            shortest = std::min(shortest, span);
            longest = std::max(longest, span);
            if (longest > (1 + maxSpanSpread) * shortest)
                return last;
        }
    }
    return beats.size() - 1;
}

std::vector<Run> steadyRuns(std::span<const std::int64_t> beats, double audibleStart, double audibleEnd)
{
    std::vector<Run> runs;
    for (std::size_t first = 0; first + spanBeats <= beats.size();)
    {
        const auto last = steadyRunEnd(beats, first);
        if (last - first + 1 < spanBeats)
        {
            ++first;
            continue;
        }
        const double period = static_cast<double>(beats[last] - beats[first]) / static_cast<double>(last - first);
        // The last beat lasts one period, unless the next beat comes earlier.
        double end = static_cast<double>(beats[last]) + period;
        if (last + 1 < beats.size())
            end = std::min(end, static_cast<double>(beats[last + 1]));
        const double start = std::clamp(static_cast<double>(beats[first]), audibleStart, audibleEnd);
        runs.push_back({first, last, period, start, std::clamp(end, start, audibleEnd)});
        first = last + 1;
    }
    return runs;
}

// Measures the runs and leaves only those in the main tempo, that of the longest run.
BeatConfidence measure(std::vector<Run> &runs, double audibleStart, double audibleEnd, int sampleRate)
{
    if (runs.empty())
        return {};
    const double mainPeriod = std::ranges::max_element(runs, {}, &Run::length)->period;
    double steady = 0;
    double longestGap = 0;
    double previousEnd = audibleStart;
    for (const auto &run : runs)
    {
        steady += run.length();
        longestGap = std::max(longestGap, run.start - previousEnd);
        previousEnd = run.end;
    }
    longestGap = std::max(longestGap, audibleEnd - previousEnd);

    std::erase_if(runs,
                  [&](const Run &run) { return std::abs(run.period - mainPeriod) > maxTempoDifference * mainPeriod; });
    double main = 0;
    for (const auto &run : runs)
        main += run.length();

    const double audible = audibleEnd - audibleStart;
    BeatConfidence confidence;
    confidence.steadyShare = std::min(1.0, main / audible);
    if (steady < minSteadyMusic * audible)
        confidence.pattern = BeatPattern::NoClearBeat;
    else if (main < minMainTempoShare * steady)
        confidence.pattern = BeatPattern::TempoChanges;
    else if (longestGap >= longGapSeconds * sampleRate)
        confidence.pattern = BeatPattern::LongGap;
    else if (confidence.steadyShare >= minSteadyShare)
        confidence.pattern = BeatPattern::Steady;
    return confidence;
}

// barStarts has one flag per beat. The model sometimes marks half bars, or every beat, so
// one length must cover most of the beats.
std::optional<int> commonBarLength(const std::vector<bool> &barStarts)
{
    std::array<std::size_t, barLengths.back() + 1> covered{};
    std::optional<std::size_t> first, previous;
    for (std::size_t i = 0; i < barStarts.size(); ++i)
    {
        if (!barStarts[i])
            continue;
        if (!first)
            first = i;
        else if (const auto length = i - *previous; length < covered.size())
            covered[length] += length;
        previous = i;
    }
    if (first)
        for (const int length : barLengths)
            if (2 * covered[static_cast<std::size_t>(length)] > *previous - *first)
                return length;
    return {};
}

// Adds the blocks of one steady run in 4/4.
void addBlocks(BeatGrid &grid, const Run &run, std::span<const std::int64_t> beats, const std::vector<bool> &barStarts,
               std::int64_t durationSamples)
{
    const auto starts = [&](std::size_t beat) { return beat <= run.last && barStarts[beat]; };
    // A whole bar between two bar starts, with none in between.
    const auto wholeBar = [&](std::size_t beat) {
        return starts(beat) && !starts(beat + 1) && !starts(beat + 2) && !starts(beat + 3) && starts(beat + 4);
    };
    const auto sampleOf = [&](std::size_t beat) {
        if (beat <= run.last)
            return beats[beat];
        const auto end = std::llround(static_cast<double>(beats[run.last]) + run.period);
        return std::min<std::int64_t>(durationSamples, end);
    };

    auto first = run.first;
    while (first <= run.last && !wholeBar(first))
        ++first;
    while (first <= run.last)
    {
        // Follow the count until a whole bar contradicts it and the next two expected bar
        // starts are missing. A single misplaced bar start is not enough.
        auto end = first + 1;
        for (; end <= run.last; ++end)
        {
            const auto position = (end - first) % 4;
            if (position != 0 && wholeBar(end) && !starts(end - position + 4) && !starts(end - position + 8))
                break;
        }
        const auto add = [&](std::vector<BeatBlock> &blocks, std::size_t length) {
            for (auto beat = first; beat + length <= end; beat += length)
                blocks.push_back({sampleOf(beat), sampleOf(beat + length)});
        };
        add(grid.blocks8, 8);
        add(grid.blocks16, 16);
        add(grid.blocks32, 32);
        first = end;
    }
}
} // namespace

BeatGrid buildBeatGrid(const BeatAnalysis &analysis, std::span<const EnergyPoint> energy, std::int64_t durationSamples,
                       int sampleRate)
{
    // The model can place a beat at the very end of the audio, where nothing is left to play.
    std::span<const std::int64_t> beats(analysis.beats);
    beats = beats.first(static_cast<std::size_t>(std::ranges::lower_bound(beats, durationSamples) - beats.begin()));

    const auto audible = [](const EnergyPoint &point) { return point.rmsDbfs > audibleDbfs; };
    const auto firstAudible = std::ranges::find_if(energy, audible);
    if (sampleRate <= 0 || firstAudible == energy.end() || beats.empty() || beats.front() < 0 ||
        std::ranges::adjacent_find(analysis.beats, std::greater_equal{}) != analysis.beats.end())
        return {};
    const auto lastAudible = std::find_if(energy.rbegin(), energy.rend(), audible);
    const auto audibleStart = static_cast<double>(firstAudible->startSample);
    const double audibleEnd = std::min(static_cast<double>(durationSamples),
                                       static_cast<double>(lastAudible->startSample) + sampleRate / 2.0);
    if (audibleStart >= audibleEnd)
        return {};

    BeatGrid grid;
    auto runs = steadyRuns(beats, audibleStart, audibleEnd);
    grid.confidence = measure(runs, audibleStart, audibleEnd, sampleRate);

    std::vector<bool> barStarts(beats.size());
    for (const auto sample : analysis.downbeats)
        if (const auto beat = std::ranges::lower_bound(beats, sample); beat != beats.end() && *beat == sample)
            barStarts[static_cast<std::size_t>(beat - beats.begin())] = true;
    grid.beatsPerBar = commonBarLength(barStarts);

    const auto pattern = grid.confidence.pattern;
    if (grid.beatsPerBar == 4 && (pattern == BeatPattern::Steady || pattern == BeatPattern::LongGap))
        for (const auto &run : runs)
            addBlocks(grid, run, beats, barStarts, durationSamples);
    return grid;
}
} // namespace deejai::media
