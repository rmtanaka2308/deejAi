#include "Transition.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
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

bool playsTogether(double speed)
{
    return speed >= kMinSpeed && speed <= kMaxSpeed;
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
                              const TransitionOptions &options)
{
    const int beats = options.beats;
    if (beats != 8 && beats != 16 && beats != 32)
        throw std::invalid_argument("A transition has 8, 16 or 32 beats");
    if (options.fadeOutBeats < 1 || options.fadeOutBeats > beats || options.fadeInBeats < 1 ||
        options.fadeInBeats > beats)
        throw std::invalid_argument("A fade has from 1 beat to the length of the transition");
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
    // Beats of the incoming song for each beat of the outgoing one: 1/2, 1 or 2.
    const double ratio = std::exp2(std::clamp(std::round(std::log2(out.period / in.period)), -1.0, 1.0));
    double speed = ratio * in.period / out.period;
    if (playsTogether(speed) && ratio != 1)
    {
        entering = findBeats(incoming, static_cast<int>(beats * ratio), false);
        if (entering.empty())
            return Refusal{RefusalReason::NoWholeBlock, Song::Incoming, {}};
        in = fitBeats(entering);
        speed = ratio * in.period / out.period;
    }

    const double rate = outgoing.sampleRate;
    const double outgoingBpm = 60 * rate / out.period, incomingBpm = 60 * rate / in.period;
    if (!playsTogether(speed))
    {
        const double end = std::min(out.start + beats * out.period, static_cast<double>(outgoing.durationSamples));
        return FadeTransition{.outgoingFadeStart = end - options.fadeOutBeats * out.period,
                              .outgoingEnd = end,
                              .incomingStart = entering.front(),
                              .incomingFade = options.fadeInBeats * in.period,
                              .outgoingBpm = outgoingBpm,
                              .incomingBpm = incomingBpm,
                              .neededSpeed = speed};
    }

    const auto heardAt = [&](std::int64_t sample) {
        return out.start + (static_cast<double>(sample) - in.start) / speed;
    };
    const std::size_t outgoingStep = ratio < 1 ? 2 : 1, incomingStep = ratio > 1 ? 2 : 1;
    double worst = 0;
    for (std::size_t i = 0; i * outgoingStep < leaving.size(); ++i)
        worst = std::max(
            worst, std::abs(static_cast<double>(leaving[i * outgoingStep]) - heardAt(entering[i * incomingStep])));
    const double worstMs = worst * 1000 / rate;
    if (worstMs > kMaxBeatErrorMs)
        return Refusal{RefusalReason::BeatsApart, {}, worstMs};
    return AlignedTransition{.beats = beats,
                             .outgoingStart = leaving.front(),
                             .incomingStart = entering.front(),
                             .incomingSpeed = speed,
                             .entrySample = heardAt(entering.front()),
                             .beatSamples = out.period,
                             .outgoingBpm = outgoingBpm,
                             .incomingBpm = incomingBpm,
                             .worstBeatErrorMs = worstMs};
}
} // namespace deejai::mix
