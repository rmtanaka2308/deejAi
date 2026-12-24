#include "TransitionBuild.h"

#include "ClipTime.h"
#include "Curves.h"
#include "Passage.h"
#include "TransitionChoices.h"

#include <algorithm>
#include <cmath>
#include <numeric>
#include <stdexcept>
#include <utility>

namespace deejai::mix
{
namespace
{
// The number of beats goes through JSON on its way to the screen and back.
constexpr double kSameBeats = 0.001;

// Below this is the bass. In the passage that the project owner approved by ear it was about 170 Hz, and with this
// number the filter of the EQ comes closest to it: it lets less of a bass of 100 or 120 Hz through.
constexpr double kBassHz = 180;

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

Ruler rulerOf(int sampleRate, double projectBpm)
{
    if (!(projectBpm >= kMinBpm && projectBpm <= kMaxBpm))
        throw std::invalid_argument("The tempo is not one that a project accepts");
    return {sampleRate, projectBpm};
}

// Changes the ends that meet, without any fade. The audio may stop before the last beat is over.
void placeClips(Clip &out, Clip &in, const Passage &passage, std::int64_t outgoingFile, const Ruler &ruler)
{
    out.lengthSamples = std::min<std::int64_t>(std::llround(passage.end), outgoingFile) - out.sourceOffsetSamples;
    in.lengthSamples += in.sourceOffsetSamples - passage.start;
    in.sourceOffsetSamples = passage.start;
    in.speed = quantizeDouble(passage.speed);
    // The stretched copy starts on a whole sample, and the beat may be between two.
    const double early = static_cast<double>(passage.start) / in.speed - static_cast<double>(heardRange(in).start);
    in.startBeat = ruler.beats(std::llround(ruler.heardAt(out, passage.entry) - early));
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
    // Silence is silence at any level, and so is a bass that is held.
    const double lowest = std::ranges::min(passage, {}, &AutomationPoint::value).value;
    for (auto &[beat, value] : passage)
    {
        beat = quantizeDouble(beat);
        value = value <= lowest ? lowest : quantizeDouble(std::max(lowest, value + level));
    }
    const auto before = std::ranges::lower_bound(curve, passage.front().beat, {}, &AutomationPoint::beat);
    const auto after = std::ranges::upper_bound(curve, passage.back().beat, {}, &AutomationPoint::beat);
    passage.insert(passage.begin(), curve.begin(), before);
    passage.insert(passage.end(), after, curve.end());
    return passage;
}

// Held from the start of the clip, whatever the person had there.
void enterBass(MixSong &song, double from, double to)
{
    auto rise = bassCurve(volumeRise(from, to));
    rise.insert(rise.begin(), {song.clip.startBeat, rise.front().value});
    song.bass = withPassage(song.bass, std::move(rise), levelAt(song.bass, quantizeDouble(to)));
}

// Held until the end of the clip.
void leaveBass(MixSong &song, double from, double to, double end)
{
    auto fall = bassCurve(volumeFall(from, to));
    fall.push_back({end, fall.back().value});
    song.bass = withPassage(song.bass, std::move(fall), levelAt(song.bass, quantizeDouble(from)));
}
} // namespace

Effect bassEq(Id id)
{
    Effect eq{std::move(id), "eq3", {}};
    for (const auto &param : findEffectType(eq.type)->params)
        eq.params.emplace(param.name, param.defaultValue);
    eq.params["lowFreqHz"] = kBassHz;
    return eq;
}

MixSong withoutExit(MixSong song, std::int64_t musicEnd)
{
    song = withoutExitCurves(std::move(song));
    song.clip.lengthSamples = musicEnd - song.clip.sourceOffsetSamples;
    song.clip.fadeOutBeats = 0;
    return song;
}

MixSong withoutEntry(MixSong song, std::int64_t musicStart, double startBeat, int sampleRate, double projectBpm)
{
    const auto ruler = rulerOf(sampleRate, projectBpm);
    song = withoutEntryCurves(std::move(song));
    const auto before = song.clip;
    auto &clip = song.clip;
    clip.startBeat = startBeat;
    clip.lengthSamples += clip.sourceOffsetSamples - musicStart;
    clip.sourceOffsetSamples = musicStart;
    clip.fadeInBeats = 0;
    clip.speed = 1;
    song.volume = follow(song.volume, before, clip, ruler);
    song.bass = follow(song.bass, before, clip, ruler);
    return song;
}

std::variant<BuiltTransition, std::string> buildTransition(const SongToMix &outgoing, const SongToMix &incoming,
                                                           double projectBpm, const std::optional<TransitionWish> &wish)
{
    const auto ruler = rulerOf(outgoing.analysis.sampleRate, projectBpm);
    const double speed = outgoing.song.clip.speed;
    const auto choices = transitionChoices(outgoing, incoming);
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

    BuiltTransition built{withoutExitCurves(outgoing.song), withoutEntryCurves(incoming.song), type, 0};
    auto &out = built.outgoing.clip, &in = built.incoming.clip;
    out.fadeOutBeats = in.fadeInBeats = 0;
    auto passage = passageOf(duration->plan, speed);
    if (passage && cut)
    {
        passage->fall = passage->entry = passage->end;
        passage->full = static_cast<double>(passage->start);
    }

    std::int64_t shared = 0;
    if (passage)
    {
        placeClips(out, in, *passage, outgoing.analysis.durationSamples, ruler);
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
    built.incoming.volume = follow(built.incoming.volume, incoming.song.clip, in, ruler);
    built.incoming.bass = follow(built.incoming.bass, incoming.song.clip, in, ruler);
    const bool swap = passage && type == TransitionType::BassSwap;
    if (swap || (passage && type == TransitionType::Fade))
    {
        const double from = ruler.beatAt(ruler.heardAt(in, passage->bassStart));
        const double to = ruler.beatAt(ruler.heardAt(in, passage->bassFull));
        enterBass(built.incoming, from, to);
        if (swap)
            leaveBass(built.outgoing, from, to, ruler.beats(ruler.end(out)));
    }
    if (passage && type == TransitionType::Fade)
    {
        const double fall = ruler.beatAt(ruler.heardAt(out, passage->fall));
        const double full = ruler.beatAt(ruler.heardAt(in, passage->full));
        auto &falls = built.outgoing.volume, &rises = built.incoming.volume;
        falls = withPassage(falls, volumeFall(fall, ruler.beats(ruler.end(out))), levelAt(falls, quantizeDouble(fall)));
        rises = withPassage(rises, volumeRise(in.startBeat, full), levelAt(rises, quantizeDouble(full)));
        return built;
    }
    if (swap)
    {
        // One song rises before the basses change, and the other falls after it.
        const auto middle = std::llround(ruler.heardAt(in, std::midpoint(passage->bassStart, passage->bassFull)));
        in.fadeInBeats = ruler.beats(middle - ruler.start(in));
        out.fadeOutBeats = ruler.beats(ruler.end(out) - middle);
        return built;
    }
    // A song of a single sample leaves nothing to cross.
    built.type = shared > 0 ? TransitionType::Crossfade : TransitionType::Cut;
    out.fadeOutBeats = in.fadeInBeats = ruler.beats(shared);
    return built;
}
} // namespace deejai::mix
