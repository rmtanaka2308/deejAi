#include "Transition.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <iterator>
#include <stdexcept>
#include <vector>

namespace deejai::mix
{
namespace
{
using media::AudioAnalysis;
using media::BeatPattern;

// A bar this far below the average power of its song is an ending that rings out, or a silence. The model goes on
// marking beats there for some seconds.
constexpr double kQuietBarDb = 20;
constexpr std::size_t kBeatsPerBar = 4;

// 40 * log10(sin(x * 90 degrees)), from 0 to 1, in straight lines. A numeric search found no way to stay within 0.5 dB
// with fewer points. These are at most 0.496 dB away.
constexpr AutomationPoint kRise[] = {
    {0, kMinVolumeDb}, {0.0643, -39.86}, {0.0953, -32.59}, {0.1842, -21.34}, {0.3519, -10.7}, {0.6487, -2.295}, {1, 0}};

// Some beats in a row that start on a block.
using Beats = std::span<const std::int64_t>;

std::optional<RefusalReason> beatProblem(const media::BeatGrid &grid)
{
    if (grid.confidence.pattern == BeatPattern::NoClearBeat)
        return RefusalReason::NoClearBeat;
    if (grid.confidence.pattern == BeatPattern::TempoChanges)
        return RefusalReason::TempoChanges;
    if (grid.beatsPerBar != static_cast<int>(kBeatsPerBar))
        return RefusalReason::NotFourBeatBars;
    return {};
}

// Of the energy windows that start in [from, to).
double meanPower(std::span<const media::EnergyPoint> energy, std::int64_t from, std::int64_t to)
{
    double sum = 0;
    int windows = 0;
    for (auto point = std::ranges::lower_bound(energy, from, {}, &media::EnergyPoint::startSample);
         point != energy.end() && point->startSample < to; ++point, ++windows)
        sum += std::pow(10, point->rmsDbfs / 10);
    return windows > 0 ? sum / windows : 0;
}

// Checks each bar, because the average of a whole block hides an ending that stops halfway.
bool isPlaying(const AudioAnalysis &song, Beats beats, std::int64_t end)
{
    const auto &energy = song.keyEnergy.energy;
    const double quiet = meanPower(energy, 0, song.durationSamples) * std::pow(10, -kQuietBarDb / 10);
    for (std::size_t bar = 0; bar < beats.size(); bar += kBeatsPerBar)
    {
        const auto next = bar + kBeatsPerBar;
        if (meanPower(energy, beats[bar], next < beats.size() ? beats[next] : end) < quiet)
            return false;
    }
    return true;
}

// The first or the last stretch of count beats that starts on a block, is made of whole blocks when it is longer than
// one, and is still playing. Empty when there is none.
Beats findBeats(const AudioAnalysis &song, int count, bool last)
{
    const int size = std::clamp(count, 8, 32);
    const auto &blocks = size == 8 ? song.grid.blocks8 : size == 16 ? song.grid.blocks16 : song.grid.blocks32;
    const auto needed = static_cast<std::size_t>(std::max(1, count / size));
    Beats found;
    for (std::size_t first = 0; first + needed <= blocks.size(); ++first)
    {
        bool together = true;
        for (auto block = first; block + 1 < first + needed; ++block)
            together = together && blocks[block].endSample == blocks[block + 1].startSample;
        const auto start = std::ranges::lower_bound(song.beats.beats, blocks[first].startSample);
        const Beats beats(start, static_cast<std::size_t>(count));
        if (!together || !isPlaying(song, beats, blocks[first + needed - 1].endSample))
            continue;
        found = beats;
        if (!last)
            break;
    }
    return found;
}

// Every stretch of count beats that starts between two samples on the grid of kEarlyGrid, is made of whole blocks and
// is still playing.
std::vector<Beats> stretchesBetween(const AudioAnalysis &song, int count, double from, double until)
{
    std::vector<Beats> found;
    const auto &blocks = song.grid.blocks8;
    const auto &marks = song.beats.beats;
    for (std::size_t first = 0; first < blocks.size(); ++first)
        for (int skipped = 0; skipped < 8; skipped += kEarlyGrid)
        {
            const auto start = std::ranges::lower_bound(marks, blocks[first].startSample) + skipped;
            const auto last = first + static_cast<std::size_t>((skipped + count - 1) / 8);
            bool whole =
                last < blocks.size() && static_cast<double>(*start) >= from && static_cast<double>(*start) <= until;
            for (auto block = first; whole && block < last; ++block)
                whole = blocks[block].endSample == blocks[block + 1].startSample;
            if (!whole)
                continue;
            const Beats beats(start, static_cast<std::size_t>(count));
            if (isPlaying(song, beats, marks.end() - start > count ? start[count] : song.durationSamples))
                found.push_back(beats);
        }
    return found;
}

bool playsTogether(double speed)
{
    return speed >= kMinSpeed && speed <= kMaxSpeed;
}

// Beats of the incoming song for each one of the outgoing song as it is heard: 1/2, 1 or 2.
double beatRatio(double heardPeriod, double incomingPeriod)
{
    return std::exp2(std::clamp(std::round(std::log2(heardPeriod / incomingPeriod)), -1.0, 1.0));
}

// The songs together at this speed. One may have twice the beats of the other.
TransitionPlan lineUp(Beats leaving, Beats entering, double speed, double outgoingSpeed, double rate)
{
    const auto out = fitBeats(leaving), in = fitBeats(entering);
    const std::size_t outgoingStep = leaving.size() > entering.size() ? 2 : 1,
                      incomingStep = leaving.size() < entering.size() ? 2 : 1, pairs = leaving.size() / outgoingStep;
    // The lines meet in the middle, where a speed that is not quite theirs does the least harm.
    const double middle = static_cast<double>(pairs - 1) / 2;
    const double outgoingMiddle = out.start + middle * static_cast<double>(outgoingStep) * out.period;
    const double incomingMiddle = in.start + middle * static_cast<double>(incomingStep) * in.period;
    const auto heardAt = [&](std::int64_t sample) {
        return outgoingMiddle + (static_cast<double>(sample) - incomingMiddle) / speed * outgoingSpeed;
    };
    double worst = 0;
    for (std::size_t i = 0; i < pairs; ++i)
        worst = std::max(
            worst, std::abs(static_cast<double>(leaving[i * outgoingStep]) - heardAt(entering[i * incomingStep])));
    const double worstMs = worst * 1000 / rate / outgoingSpeed;
    if (worstMs > kMaxBeatErrorMs)
        return Refusal{RefusalReason::BeatsApart, {}, worstMs};
    return AlignedTransition{.beats = static_cast<int>(leaving.size()),
                             .outgoingStart = leaving.front(),
                             .incomingStart = entering.front(),
                             .incomingSpeed = speed,
                             .entrySample = heardAt(entering.front()),
                             .beatSamples = out.period,
                             .outgoingBpm = 60 * rate / out.period,
                             .incomingBpm = 60 * rate / in.period,
                             .worstBeatErrorMs = worstMs};
}

// How many beats the outgoing song falls for before the other one enters.
int beatsBefore(int shared)
{
    return std::max(1, shared / 4);
}

// The outgoing song is over at `end`, in samples of it.
FadeTransition riseUntil(double end, double outgoingPeriod, int shared, std::int64_t incomingStart,
                         double incomingPeriod, double outgoingSpeed, double rate)
{
    const double heardPeriod = outgoingPeriod / outgoingSpeed, entry = end - shared * outgoingPeriod;
    const auto start = static_cast<double>(incomingStart);
    const double over = start + shared * heardPeriod;
    return {.outgoingFadeStart = entry - beatsBefore(shared) * outgoingPeriod,
            .outgoingEnd = end,
            .entrySample = entry,
            .incomingStart = incomingStart,
            .incomingFull = start + 1.5 * shared * std::min(heardPeriod, incomingPeriod),
            .bassStart = over - heardPeriod / 2,
            .bassFull = over + heardPeriod / 2,
            .outgoingBpm = 60 * rate / outgoingPeriod,
            .incomingBpm = 60 * rate / incomingPeriod,
            .neededSpeed = beatRatio(heardPeriod, incomingPeriod) * incomingPeriod / heardPeriod};
}
} // namespace

BeatLine fitBeats(std::span<const std::int64_t> beats)
{
    if (beats.size() < 2)
        throw std::invalid_argument("A line needs two beats");
    const double middle = static_cast<double>(beats.size() - 1) / 2;
    double mean = 0, rise = 0, run = 0;
    for (const auto beat : beats)
        mean += static_cast<double>(beat) / static_cast<double>(beats.size());
    for (std::size_t i = 0; i < beats.size(); ++i)
    {
        const double x = static_cast<double>(i) - middle;
        rise += x * (static_cast<double>(beats[i]) - mean);
        run += x * x;
    }
    return {mean - middle * rise / run, rise / run};
}

TransitionPlan planTransition(const AudioAnalysis &outgoing, const AudioAnalysis &incoming,
                              const TransitionOptions &options, double outgoingSpeed)
{
    const int beats = options.beats;
    if (beats != 8 && beats != 16 && beats != 32)
        throw std::invalid_argument("A transition has 8, 16 or 32 beats");
    const int shared = options.sharedBeats;
    if ((shared != 2 && shared != 4 && shared != 8) || beatsBefore(shared) + shared > beats)
        throw std::invalid_argument("Two songs share 2, 4 or 8 beats, and the fall must fit in the block");
    if (!std::isfinite(outgoingSpeed) || outgoingSpeed <= 0)
        throw std::invalid_argument("The speed of the outgoing song must be positive");
    if (outgoing.sampleRate <= 0 || outgoing.sampleRate != incoming.sampleRate)
        throw std::invalid_argument("Both songs must be analyzed at the same sample rate");

    if (const auto problem = beatProblem(outgoing.grid))
        return Refusal{*problem, Song::Outgoing, {}};
    if (const auto problem = beatProblem(incoming.grid))
        return Refusal{*problem, Song::Incoming, {}};
    const auto leaving = findBeats(outgoing, beats, true);
    if (leaving.empty())
        return Refusal{RefusalReason::NoWholeBlock, Song::Outgoing, {}};
    auto entering = findBeats(incoming, beats, false);
    if (entering.empty())
        return Refusal{RefusalReason::NoWholeBlock, Song::Incoming, {}};

    const auto out = fitBeats(leaving);
    auto in = fitBeats(entering);
    // A beat of the outgoing song as it is heard.
    const double heardPeriod = out.period / outgoingSpeed;
    const double ratio = beatRatio(heardPeriod, in.period);
    double speed = ratio * in.period / heardPeriod;
    if (playsTogether(speed) && ratio != 1)
    {
        entering = findBeats(incoming, static_cast<int>(beats * ratio), false);
        if (entering.empty())
            return Refusal{RefusalReason::NoWholeBlock, Song::Incoming, {}};
        in = fitBeats(entering);
        speed = ratio * in.period / heardPeriod;
    }

    const double rate = outgoing.sampleRate;
    if (!playsTogether(speed))
        return riseUntil(out.start + beats * out.period, out.period, shared, entering.front(), in.period, outgoingSpeed,
                         rate);
    return lineUp(leaving, entering, speed, outgoingSpeed, rate);
}

TransitionPlan planEarlier(const TransitionPlan &usual, const AudioAnalysis &outgoing, const AudioAnalysis &incoming,
                           double from, std::span<const double> speeds, double outgoingSpeed)
{
    const double rate = outgoing.sampleRate;
    const auto *together = std::get_if<AlignedTransition>(&usual);
    const auto *fade = std::get_if<FadeTransition>(&usual);
    if (!together && !fade)
        return usual;
    const double period = 60 * rate / (together ? together->outgoingBpm : fade->outgoingBpm);
    const double incomingPeriod = 60 * rate / (together ? together->incomingBpm : fade->incomingBpm);
    const int shared = fade ? static_cast<int>(std::lround((fade->outgoingEnd - fade->entrySample) / period)) : 0;
    // A song rises on the last beats of whole blocks.
    const int beats = together ? together->beats : shared + beatsBefore(shared) <= 8 ? 8 : 16;
    const double late = fade ? (beats - shared - beatsBefore(shared)) * period : 0;
    // The mark of a beat may be a little before or after the line. The half beat is for a bar that is longer than
    // usual.
    const double first = from - period, last = from + (kEarlyGrid + 1) * period;
    const auto serves = [&](double start) { return start >= from && start < from + (kEarlyGrid + 0.5) * period; };
    for (const auto leaving : stretchesBetween(outgoing, beats, first - late, last - late))
    {
        if (fade)
        {
            const auto line = fitBeats(leaving);
            const auto plan = riseUntil(line.start + beats * line.period, line.period, shared, fade->incomingStart,
                                        incomingPeriod, outgoingSpeed, rate);
            if (serves(plan.outgoingFadeStart))
                return plan;
            continue;
        }
        const auto count = static_cast<std::size_t>(beats * beatRatio(period / outgoingSpeed, incomingPeriod));
        const Beats entering(std::ranges::lower_bound(incoming.beats.beats, together->incomingStart), count);
        for (const double speed : speeds)
        {
            if (!playsTogether(speed))
                continue;
            const auto plan = lineUp(leaving, entering, speed, outgoingSpeed, rate);
            if (const auto *aligned = std::get_if<AlignedTransition>(&plan); aligned && serves(aligned->entrySample))
                return plan;
        }
    }
    return Refusal{RefusalReason::NoWholeBlock, Song::Outgoing, {}};
}

std::vector<AutomationPoint> volumeRise(double startBeat, double endBeat)
{
    if (!(startBeat < endBeat))
        throw std::invalid_argument("A curve must start before it ends");
    std::vector<AutomationPoint> points(std::begin(kRise), std::end(kRise));
    for (auto &point : points)
        point.beat = std::lerp(startBeat, endBeat, point.beat);
    return points;
}

std::vector<AutomationPoint> volumeFall(double startBeat, double endBeat)
{
    auto points = volumeRise(startBeat, endBeat);
    std::ranges::reverse(points);
    for (auto &point : points)
        point.beat = startBeat + (endBeat - point.beat);
    return points;
}
} // namespace deejai::mix
