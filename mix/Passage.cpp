#include "Passage.h"

#include "Curves.h"

#include <algorithm>
#include <cmath>

namespace deejai::mix
{
std::optional<Passage> passageOf(const TransitionPlan &plan, double outgoingSpeed)
{
    if (const auto *fade = std::get_if<FadeTransition>(&plan))
        return Passage{.fall = fade->outgoingFadeStart,
                       .end = fade->outgoingEnd,
                       .entry = fade->entrySample,
                       .start = fade->incomingStart,
                       .full = fade->incomingFull,
                       .bassStart = fade->bassStart,
                       .bassFull = fade->bassFull};
    const auto *together = std::get_if<AlignedTransition>(&plan);
    if (!together)
        return {};
    // Where a beat of the outgoing song, counted from the entry, sounds in the incoming one.
    const auto incomingAt = [&](double beat) {
        return static_cast<double>(together->incomingStart) +
               beat * together->beatSamples / outgoingSpeed * together->incomingSpeed;
    };
    return Passage{.fall = together->entrySample,
                   .end = together->entrySample + together->beats * together->beatSamples,
                   .entry = together->entrySample,
                   .start = together->incomingStart,
                   .full = incomingAt(together->beats),
                   .speed = together->incomingSpeed,
                   .bassStart = incomingAt(together->beats / 2.0 - 0.5),
                   .bassFull = incomingAt(together->beats / 2.0 + 0.5)};
}

std::optional<Song> tooShort(const Passage &passage, const SongToMix &outgoing, const SongToMix &incoming, bool asked)
{
    const auto &out = outgoing.song.clip, &in = incoming.song.clip;
    // The audio may stop before the last beat is over.
    const auto end =
        static_cast<double>(std::min<std::int64_t>(std::llround(passage.end), outgoing.analysis.durationSamples));
    if (!asked && 2 * (end - passage.fall) > end - static_cast<double>(out.sourceOffsetSamples))
        return Song::Outgoing;
    const auto start = static_cast<double>(passage.start);
    if (2 * (passage.full - start) > static_cast<double>(in.sourceOffsetSamples + in.lengthSamples) - start)
        return Song::Incoming;
    return {};
}

std::int64_t earliestExit(const MixSong &song, const Ruler &ruler, std::int64_t from)
{
    return std::max<std::int64_t>(from, std::llround(ruler.sampleAt(entryEnd(song))));
}
} // namespace deejai::mix
