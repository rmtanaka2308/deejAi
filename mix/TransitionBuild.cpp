#include "TransitionBuild.h"

#include "ClipTime.h"
#include "TransitionChoices.h"

#include <algorithm>
#include <cmath>
#include <stdexcept>
#include <utility>

namespace deejai::mix
{
namespace
{
using Curve = std::vector<AutomationPoint>;

// The number of beats goes through JSON on its way to the screen and back.
constexpr double kSameBeats = 0.001;

// The project counts in beats, and everything here in its samples.
struct Ruler
{
    int sampleRate;
    double bpm;

    double beatAt(double sample) const
    {
        return sample * bpm / (60.0 * sampleRate);
    }
    // On the grid of the project.
    double beats(std::int64_t samples) const
    {
        return quantizeDouble(samplesToBeats(samples, sampleRate, bpm).value());
    }
    double sampleAt(double beat) const
    {
        return beat * (60.0 * sampleRate) / bpm;
    }
    std::int64_t start(const Clip &clip) const
    {
        return static_cast<std::int64_t>(startSample(clip.startBeat, sampleRate, bpm));
    }
    std::int64_t end(const Clip &clip) const
    {
        return start(clip) + heardRange(clip).length();
    }
    // Where a sample of the original sounds.
    double heardAt(const Clip &clip, double source) const
    {
        return static_cast<double>(start(clip) - heardRange(clip).start) + source / clip.speed;
    }
};

// Where each song changes, in samples of its own original.
struct Passage
{
    // The outgoing song starts to fall and ends.
    double fall = 0, end = 0;
    // The incoming song plays from `start` on, which sounds together with `entry` of the outgoing one, and is alone or
    // at its full volume at `full`.
    double entry = 0;
    std::int64_t start = 0;
    double full = 0;
    double speed = 1;
};

// Absent when the beats cannot be lined up.
std::optional<Passage> passageOf(const TransitionPlan &plan, double outgoingSpeed)
{
    if (const auto *fade = std::get_if<FadeTransition>(&plan))
        return Passage{fade->outgoingFadeStart, fade->outgoingEnd, fade->entrySample, fade->incomingStart,
                       fade->incomingFull};
    const auto *together = std::get_if<AlignedTransition>(&plan);
    if (!together)
        return {};
    const double length = together->beats * together->beatSamples;
    return Passage{together->entrySample,
                   together->entrySample + length,
                   together->entrySample,
                   together->incomingStart,
                   static_cast<double>(together->incomingStart) + length / outgoingSpeed * together->incomingSpeed,
                   together->incomingSpeed};
}

// Changes the ends that meet, without any fade. Says which song is too short, when the passage takes more than half of
// what it plays. The audio may stop before the last beat is over.
std::optional<Song> placeClips(Clip &out, Clip &in, const Passage &passage, std::int64_t outgoingFile,
                               const Ruler &ruler)
{
    const auto end = std::min<std::int64_t>(std::llround(passage.end), outgoingFile);
    out.lengthSamples = end - out.sourceOffsetSamples;
    if (out.lengthSamples <= 0 ||
        2 * (static_cast<double>(end) - passage.fall) > static_cast<double>(out.lengthSamples))
        return Song::Outgoing;

    in.lengthSamples += in.sourceOffsetSamples - passage.start;
    in.sourceOffsetSamples = passage.start;
    in.speed = quantizeDouble(passage.speed);
    const auto start = static_cast<double>(passage.start);
    if (in.lengthSamples <= 0 || 2 * (passage.full - start) > static_cast<double>(in.lengthSamples))
        return Song::Incoming;
    // The stretched copy starts on a whole sample, and the beat may be between two.
    const double early = start / in.speed - static_cast<double>(heardRange(in).start);
    in.startBeat = ruler.beats(std::llround(ruler.heardAt(out, passage.entry) - early));
    return {};
}

double levelAt(const Curve &curve, double beat)
{
    if (curve.empty())
        return 0;
    const auto next = std::ranges::upper_bound(curve, beat, {}, &AutomationPoint::beat);
    if (next == curve.begin())
        return next->value;
    const auto &last = *std::prev(next);
    if (next == curve.end())
        return last.value;
    return std::lerp(last.value, next->value, (beat - last.beat) / (next->beat - last.beat));
}

// The same curve over the same music, which now plays somewhere else. Nobody hears the part before the clip.
Curve follow(const Curve &curve, const Clip &before, const Clip &after, const Ruler &ruler)
{
    Curve moved;
    for (const auto &[beat, value] : curve)
    {
        const double source = (ruler.sampleAt(beat) - ruler.heardAt(before, 0)) * before.speed;
        const double place = quantizeDouble(ruler.beatAt(ruler.heardAt(after, source)));
        // Two points almost together are a jump, and a faster song must not make them one.
        const double least = moved.empty() ? place : quantizeDouble(moved.back().beat + kDoubleQuantizationStep);
        moved.push_back({std::max(place, least), value});
    }
    const auto heard = std::ranges::lower_bound(moved, after.startBeat, {}, &AutomationPoint::beat);
    if (heard != moved.begin() && (heard == moved.end() || heard->beat > after.startBeat))
        *std::prev(heard) = {after.startBeat, quantizeDouble(levelAt(moved, after.startBeat))};
    std::erase_if(moved, [&](const auto &point) { return point.beat < after.startBeat; });
    return moved;
}

// Replaces what the curve has inside of the passage. The points of the passage are relative to `level`.
Curve withPassage(const Curve &curve, Curve passage, double level)
{
    for (auto &[beat, value] : passage)
    {
        beat = quantizeDouble(beat);
        // Silence is silence at any level.
        value = value <= kMinVolumeDb ? kMinVolumeDb : quantizeDouble(std::max(kMinVolumeDb, value + level));
    }
    const auto before = std::ranges::lower_bound(curve, passage.front().beat, {}, &AutomationPoint::beat);
    const auto after = std::ranges::upper_bound(curve, passage.back().beat, {}, &AutomationPoint::beat);
    passage.insert(passage.begin(), curve.begin(), before);
    passage.insert(passage.end(), after, curve.end());
    return passage;
}
} // namespace

// Only what the tests need to compile: they come first.
Effect bassEq(Id id)
{
    return {std::move(id), "eq3", {}};
}

std::variant<BuiltTransition, std::string> buildTransition(const SongToMix &outgoing, const SongToMix &incoming,
                                                           double projectBpm, const std::optional<TransitionWish> &wish)
{
    if (!(projectBpm >= kMinBpm && projectBpm <= kMaxBpm))
        throw std::invalid_argument("The tempo is not one that a project accepts");
    const double speed = outgoing.song.clip.speed;
    const auto choices = transitionChoices(outgoing.analysis, incoming.analysis, speed);
    const auto type = wish ? wish->type : choices.best;
    const bool cut = type == TransitionType::Cut;
    const auto &choice = choices.types.at(type);
    if (choice.blocked)
        return *choice.blocked;
    // A cut has no durations. It happens where the best transition would end.
    const auto &offered = cut ? choices.types.at(choices.best) : choice;
    const double beats = wish && !cut ? wish->beats : *offered.usual;
    const auto duration = std::ranges::find_if(
        offered.durations, [&](const Duration &each) { return std::abs(each.beats - beats) < kSameBeats; });
    if (duration == offered.durations.end() || (cut && wish->beats != 0))
        return choice.reason.value_or("Esta troca não tem essa duração.");

    const Ruler ruler{outgoing.analysis.sampleRate, projectBpm};
    BuiltTransition built{outgoing.song, incoming.song, type, 0};
    auto &out = built.outgoing.clip, &in = built.incoming.clip;
    out.fadeOutBeats = in.fadeInBeats = 0;
    auto passage = passageOf(duration->plan, speed);
    if (passage && cut)
    {
        passage->fall = passage->entry = passage->end;
        passage->full = static_cast<double>(passage->start);
    }
    if (passage)
    {
        auto placedOut = out, placedIn = in;
        const auto tooShort = placeClips(placedOut, placedIn, *passage, outgoing.analysis.durationSamples, ruler);
        if (tooShort && wish)
            return std::string(*tooShort == Song::Outgoing ? "A música atual" : "A próxima música") +
                   " é curta demais para esta troca.";
        if (tooShort)
            passage.reset();
        else
        {
            out = placedOut;
            in = placedIn;
        }
    }

    std::int64_t shared = 0;
    if (passage)
    {
        shared = cut ? 0 : ruler.end(out) - ruler.start(in);
        built.lengthBeats = cut ? 0 : duration->beats;
    }
    else
    {
        in.speed = 1;
        if (!cut)
            shared = std::min({static_cast<std::int64_t>(std::llround(kShortCrossfadeSeconds * ruler.sampleRate)),
                               heardRange(out).length() / 2, heardRange(in).length() / 2});
        in.startBeat = ruler.beats(ruler.end(out) - shared);
        const auto bpm = outgoing.analysis.beats.bpm;
        built.lengthBeats = Ruler{ruler.sampleRate, (bpm > 0 ? bpm : Tempo{}.bpm) * speed}.beats(shared);
    }
    built.incoming.volume = follow(incoming.song.volume, incoming.song.clip, in, ruler);
    if (passage && type == TransitionType::Fade)
    {
        const double fall = ruler.beatAt(ruler.heardAt(out, passage->fall));
        const double full = ruler.beatAt(ruler.heardAt(in, passage->full));
        auto &falls = built.outgoing.volume, &rises = built.incoming.volume;
        falls = withPassage(falls, volumeFall(fall, ruler.beats(ruler.end(out))), levelAt(falls, quantizeDouble(fall)));
        rises = withPassage(rises, volumeRise(in.startBeat, full), levelAt(rises, quantizeDouble(full)));
        return built;
    }
    // A song of a single sample leaves nothing to cross.
    built.type = shared > 0 ? TransitionType::Crossfade : TransitionType::Cut;
    out.fadeOutBeats = in.fadeInBeats = ruler.beats(shared);
    return built;
}
} // namespace deejai::mix
