#include "Changes.h"
#include "ClipTime.h"
#include "Curves.h"
#include "Timeline.h"

#include <algorithm>
#include <variant>

namespace deejai::room
{
namespace
{
// Enough for undo and redo to find the answer of before.
constexpr std::size_t kAnswersPerPair = 4;

const Id &idFor(auto &ids, const auto &key)
{
    auto &id = ids[key];
    if (id.empty())
        id = generateId();
    return id;
}
} // namespace

const Changes::Change *Changes::find(const mix::MixSong &from, const mix::MixSong &to, int sampleRate, double bpm,
                                     const std::optional<std::int64_t> &leaves)
{
    const auto outgoing = rhythm_.analysis(from.clip.mediaId), incoming = rhythm_.analysis(to.clip.mediaId);
    if (!outgoing || !incoming || outgoing->sampleRate != sampleRate || incoming->sampleRate != sampleRate)
        return nullptr;
    auto &answers = answers_[{from.clip.id, to.clip.id}];
    const auto isFor = [&](const Answer &answer) {
        auto asked = answer.to;
        // Once the answer is in the project, the question comes back with the speed that it chose.
        if (leaves && answer.change.to.clip.speed == to.clip.speed)
            asked.clip.speed = to.clip.speed;
        return asked == to;
    };
    const auto known = std::ranges::find_if(answers, [&](const Answer &answer) {
        return answer.outgoing == outgoing && answer.incoming == incoming && answer.bpm == bpm &&
               answer.leaves == leaves && answer.from == from && isFor(answer);
    });
    if (known != answers.end())
        return &known->change;
    if (allowed_ == 0)
    {
        unfinished_ = true;
        return nullptr;
    }
    --allowed_;
    const auto result = mix::buildTransition({*outgoing, from}, {*incoming, to}, bpm, {}, leaves);
    // Only a wish can be refused.
    const auto &built = std::get<mix::BuiltTransition>(result);
    Change change{built.outgoing, built.incoming, 0, 0, built.type, built.lengthBeats, 0};
    const auto sampleOf = [&](double beat) { return static_cast<std::int64_t>(startSample(beat, sampleRate, bpm)); };
    change.entry = sampleOf(change.to.clip.startBeat);
    change.start = std::min(change.entry, sampleOf(mix::fallStart(change.from).value_or(change.to.clip.startBeat)));
    for (auto *curve : {&change.to.volume, &change.to.bass})
        for (auto &point : *curve)
            point.beat = quantizeDouble(point.beat - change.to.clip.startBeat);
    change.to.clip.startBeat = 0;
    const auto songBpm = outgoing->beats.bpm > 0 ? outgoing->beats.bpm : Tempo{}.bpm;
    change.beatSamples = 60.0 * sampleRate / (songBpm * from.clip.speed);
    if (answers.size() == kAnswersPerPair)
        answers.erase(answers.begin());
    answers.push_back({from, to, leaves, outgoing, incoming, bpm, std::move(change)});
    return &answers.back().change;
}

void Changes::forgetAllBut(const Timeline &timeline)
{
    const auto isThere = [&](const Id &clip) {
        return std::ranges::any_of(timeline.songs, [&](const PlacedSong &song) { return song.clip.id == clip; });
    };
    std::erase_if(answers_,
                  [&](const auto &pair) { return !isThere(pair.first.first) || !isThere(pair.first.second); });
}

const Id &Changes::eqOf(const Id &clip)
{
    return idFor(eqs_, clip);
}
const Id &Changes::recordOf(const Id &from, const Id &to)
{
    return idFor(records_, std::pair(from, to));
}
} // namespace deejai::room
