#include "TransitionPreview.h"

#include "Ruler.h"
#include "TransitionChoices.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace deejai::room
{
namespace
{
Track makePreviewTrack(const std::string &name, const mix::MixSong &song, double volumeDb)
{
    Track track;
    track.id = generateId();
    track.name = name;
    track.mixer.volumeDb = volumeDb;
    track.clips.push_back(song.clip);
    if (!song.volume.empty())
        track.automation.push_back({"volumeDb", song.volume});
    if (!song.bass.empty())
    {
        auto eq = mix::bassEq(generateId());
        track.automation.push_back({eq.id + ".lowGainDb", song.bass});
        track.effects.push_back(std::move(eq));
    }
    return track;
}

void shiftSong(mix::MixSong &song, double byBeats)
{
    song.clip.startBeat = quantizeDouble(song.clip.startBeat + byBeats);
    for (auto &point : song.volume)
        point.beat = quantizeDouble(point.beat + byBeats);
    for (auto &point : song.bass)
        point.beat = quantizeDouble(point.beat + byBeats);
}
} // namespace

std::variant<PreviewSpec, std::string> buildPreviewSpec(const mix::SongToMix &outgoing, const mix::SongToMix &incoming,
                                                        const MediaItem &outMedia, const MediaItem &inMedia,
                                                        int sampleRate, double projectBpm, double outVolumeDb,
                                                        double inVolumeDb, const mix::TransitionWish &wish,
                                                        const std::string &outName, const std::string &inName)
{
    if (sampleRate <= 0 || projectBpm <= 0)
        return std::string("Não foi possível preparar a prévia agora.");

    const auto builtResult = mix::buildTransition(outgoing, incoming, projectBpm, wish);
    if (const auto *error = std::get_if<std::string>(&builtResult))
        return *error;

    auto built = std::get<mix::BuiltTransition>(builtResult);
    auto &out = built.outgoing;
    auto &in = built.incoming;

    // Inspect the chosen duration's plan to compute exact passage bounds and context length.
    const auto choices = mix::transitionChoices(outgoing, incoming, projectBpm);
    const bool isCut = built.type == TransitionType::Cut;
    const auto &offered = choices.types.at(isCut ? choices.best : built.type);
    const double lookupBeats = isCut ? (offered.usual ? *offered.usual : 0.0) : built.lengthBeats;
    const mix::Duration *duration = mix::findDuration(offered, lookupBeats);

    // Ensure both clips start at or after beat 0 in the isolated preview project.
    const double minBeat = std::min(out.clip.startBeat, in.clip.startBeat);
    if (minBeat < 0)
    {
        const double shift = -minBeat;
        shiftSong(out, shift);
        shiftSong(in, shift);
    }

    const auto ruler = mix::rulerOf(sampleRate, projectBpm);
    const std::int64_t outStart = ruler.start(out.clip);
    const std::int64_t outEnd = ruler.end(out.clip);
    const std::int64_t inStart = ruler.start(in.clip);
    const std::int64_t inEnd = ruler.end(in.clip);
    const std::int64_t minSample = std::max<std::int64_t>(0, std::min(outStart, inStart));
    const std::int64_t maxSample = std::max(outEnd, inEnd);

    std::int64_t passageStart = isCut ? outEnd : inStart;
    std::int64_t passageEnd = outEnd;
    std::int64_t contextBefore = std::llround(kPreviewNonGridContextSeconds * sampleRate);
    std::int64_t contextAfter = std::llround(kPreviewNonGridContextSeconds * sampleRate);

    if (isCut)
    {
        passageStart = outEnd;
        passageEnd = outEnd;
        contextBefore = std::llround(kPreviewCutContextSeconds * sampleRate);
        contextAfter = std::llround(kPreviewCutContextSeconds * sampleRate);
    }
    else if (duration != nullptr)
    {
        if (const auto *aligned = std::get_if<mix::AlignedTransition>(&duration->plan))
        {
            const double outSpeed = out.clip.speed > 0 ? out.clip.speed : 1.0;
            const std::int64_t oneBar = std::llround(4.0 * aligned->beatSamples / outSpeed);
            contextBefore = oneBar;
            contextAfter = oneBar;
            passageStart = inStart;
            passageEnd = outEnd;
        }
        else if (const auto *fade = std::get_if<mix::FadeTransition>(&duration->plan))
        {
            const std::int64_t fadeStart = std::llround(ruler.heardAt(out.clip, fade->outgoingFadeStart));
            const std::int64_t fadeEnd =
                std::llround(ruler.heardAt(in.clip, std::max(fade->incomingFull, fade->bassFull)));
            passageStart = std::clamp(fadeStart, minSample, maxSample);
            passageEnd = std::clamp(std::max(outEnd, fadeEnd), passageStart, maxSample);
        }
    }

    passageStart = std::clamp(passageStart, minSample, maxSample);
    passageEnd = std::clamp(passageEnd, passageStart, maxSample);

    // Shrink context at song boundaries instead of inventing silence.
    const std::int64_t previewStart = std::clamp(passageStart - contextBefore, minSample, maxSample);
    const std::int64_t previewEnd = std::clamp(passageEnd + contextAfter, previewStart, maxSample);
    const std::int64_t frames = previewEnd - previewStart;
    if (frames <= 0)
        return std::string("O trecho escolhido está curto demais para ouvir.");

    PreviewSpec spec;
    spec.snapshot.id = generateId();
    spec.snapshot.name = "Preview";
    spec.snapshot.sampleRate = sampleRate;
    spec.snapshot.tempo = Tempo{projectBpm};
    spec.snapshot.media.push_back(outMedia);
    if (inMedia.id != outMedia.id)
        spec.snapshot.media.push_back(inMedia);
    spec.snapshot.tracks.push_back(makePreviewTrack(outName, out, outVolumeDb));
    spec.snapshot.tracks.push_back(makePreviewTrack(inName, in, inVolumeDb));

    spec.startSample = previewStart;
    spec.frames = frames;
    spec.durationSeconds = double(frames) / sampleRate;
    spec.contextBeforeSeconds = double(std::max<std::int64_t>(0, passageStart - previewStart)) / sampleRate;
    spec.contextAfterSeconds = double(std::max<std::int64_t>(0, previewEnd - passageEnd)) / sampleRate;

    const auto addStretch = [&](const Clip &clip) {
        if (clip.speed != 1.0)
        {
            const PreviewStretch item{clip.mediaId, clip.speed};
            if (std::ranges::find(spec.neededStretches, item) == spec.neededStretches.end())
                spec.neededStretches.push_back(item);
        }
    };
    addStretch(out.clip);
    addStretch(in.clip);

    return spec;
}
} // namespace deejai::room
