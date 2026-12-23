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
    for (const auto &run : runs)
        steady += run.length();

    std::erase_if(runs,
                  [&](const Run &run) { return std::abs(run.period - mainPeriod) > maxTempoDifference * mainPeriod; });
    double main = 0;
    double longestGap = 0;
    double previousEnd = audibleStart;
    for (const auto &run : runs)
    {
        main += run.length();
        longestGap = std::max(longestGap, run.start - previousEnd);
        previousEnd = run.end;
    }
    longestGap = std::max(longestGap, audibleEnd - previousEnd);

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

// Beat indices of the bar starts inside one run.
std::vector<std::size_t> barStartsIn(const Run &run, const std::vector<bool> &isBarStart)
{
    std::vector<std::size_t> starts;
    for (auto beat = run.first; beat <= run.last; ++beat)
        if (isBarStart[beat])
            starts.push_back(beat);
    return starts;
}

// The model sometimes marks half bars, or every beat, so one length must cover most of the
// beats of the runs. Beats without bar starts around them count against every length.
std::optional<int> commonBarLength(std::span<const Run> runs, std::span<const std::vector<std::size_t>> barStarts)
{
    std::array<std::size_t, barLengths.back() + 1> covered{};
    std::size_t total = 0;
    for (std::size_t i = 0; i < runs.size(); ++i)
    {
        total += runs[i].last - runs[i].first + 1;
        const auto &starts = barStarts[i];
        for (std::size_t bar = 0; bar + 1 < starts.size(); ++bar)
            if (const auto length = starts[bar + 1] - starts[bar]; length < covered.size())
                covered[length] += length;
    }
    for (const int length : barLengths)
        if (2 * covered[static_cast<std::size_t>(length)] > total)
            return length;
    return {};
}

// Follows a count of four from starts[first]. Returns the index of the last bar start on the
// count before the music leaves it, or starts.size() when it holds until the end of the run.
std::size_t countEnd(std::span<const std::size_t> starts, std::size_t first, std::size_t lastBeat)
{
    const auto marked = [&](std::size_t beat) { return std::ranges::binary_search(starts, beat); };
    auto agreed = first;
    for (auto bar = first; bar < starts.size(); ++bar)
    {
        const auto position = (starts[bar] - starts[first]) % 4;
        if (position == 0)
            agreed = bar;
        if (bar + 1 == starts.size())
            break;
        const auto length = starts[bar + 1] - starts[bar];
        // A bar of four off the count, unless the count is right again just after it. A single
        // misplaced bar start is not enough.
        if (length == 4 && position != 0 && !marked(starts[bar] - position + 8))
            return agreed;
        // Two equal bars of another length. Half bars (2) and every beat (1) still agree with a
        // count of four, and so does 3 + 3 + 2, a common syncopation.
        const bool otherLength = length == 3 || (length > 4 && length <= barLengths.back());
        if (otherLength && bar + 2 < starts.size() && starts[bar + 2] - starts[bar + 1] == length &&
            !marked(starts[bar] + 8))
            return agreed;
    }
    // Bar starts went on, but none of them on the count, although it had room for one more.
    if (agreed + 1 < starts.size() && starts[agreed] + 4 <= lastBeat)
        return agreed;
    return starts.size();
}

// Adds the blocks of one steady run in 4/4. Its last beat lasts one period, up to limit.
void addBlocks(BeatGrid &grid, const Run &run, std::span<const std::int64_t> beats, std::span<const std::size_t> starts,
               std::int64_t limit)
{
    const auto sampleOf = [&](std::size_t beat) {
        if (beat <= run.last)
            return beats[beat];
        return std::min<std::int64_t>(limit, std::llround(static_cast<double>(beats[run.last]) + run.period));
    };
    for (std::size_t bar = 0; bar + 1 < starts.size(); ++bar)
    {
        // Only a whole bar of four starts a count.
        if (starts[bar + 1] - starts[bar] != 4)
            continue;
        const auto first = starts[bar];
        bar = countEnd(starts, bar, run.last);
        const auto end = bar < starts.size() ? starts[bar] : run.last + 1;
        const auto add = [&](std::vector<BeatBlock> &blocks, std::size_t length) {
            for (auto beat = first; beat + length <= end; beat += length)
                blocks.push_back({sampleOf(beat), sampleOf(beat + length)});
        };
        add(grid.blocks8, 8);
        add(grid.blocks16, 16);
        add(grid.blocks32, 32);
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

    std::vector<bool> isBarStart(beats.size());
    for (const auto sample : analysis.downbeats)
        if (const auto beat = std::ranges::lower_bound(beats, sample); beat != beats.end() && *beat == sample)
            isBarStart[static_cast<std::size_t>(beat - beats.begin())] = true;
    std::vector<std::vector<std::size_t>> barStarts;
    for (const auto &run : runs)
        barStarts.push_back(barStartsIn(run, isBarStart));
    grid.beatsPerBar = commonBarLength(runs, barStarts);

    const auto pattern = grid.confidence.pattern;
    if (grid.beatsPerBar == 4 && (pattern == BeatPattern::Steady || pattern == BeatPattern::LongGap))
        for (std::size_t i = 0; i < runs.size(); ++i)
        {
            // The next run, not the next beat: a beat invented between two real ones is in no
            // run and must not cut the last beat short.
            const auto limit = i + 1 < runs.size() ? beats[runs[i + 1].first] : durationSamples;
            addBlocks(grid, runs[i], beats, barStarts[i], limit);
        }
    return grid;
}
} // namespace deejai::media
