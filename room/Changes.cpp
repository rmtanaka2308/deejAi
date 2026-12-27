#include "Changes.h"
#include "ClipTime.h"
#include "Curves.h"
#include "Timeline.h"

#include <algorithm>
#include <ranges>
#include <string>
#include <variant>

namespace deejai::room
{
namespace
{
// Enough for undo and redo to find the answer of before. A choice that does not fit takes two.
constexpr std::size_t kAnswersPerPair = 8;

const Id &idFor(auto &ids, const auto &key)
{
    auto &id = ids[key];
    if (id.empty())
        id = generateId();
    return id;
}
} // namespace

const Changes::Change *Changes::find(const mix::MixSong &from, const mix::MixSong &to, int sampleRate, double bpm,
                                     const std::optional<std::int64_t> &leaves,
                                     const std::optional<mix::TransitionWish> &wish)
{
    const auto outgoing = rhythm_.analysis(from.clip.mediaId), incoming = rhythm_.analysis(to.clip.mediaId);
    if (!outgoing || !incoming || outgoing->sampleRate != sampleRate || incoming->sampleRate != sampleRate)
        return nullptr;
    auto &answers = answers_[{from.clip.id, to.clip.id}];
    const auto isFor = [&](const Answer &answer) {
        auto asked = answer.to;
        // Once the answer is in the project, the question comes back with the speed that it chose.
        if (leaves && answer.change && answer.change->to.clip.speed == to.clip.speed)
            asked.clip.speed = to.clip.speed;
        return asked == to;
    };
    const auto known = std::ranges::find_if(answers, [&](const Answer &answer) {
        return answer.outgoing == outgoing && answer.incoming == incoming && answer.bpm == bpm &&
               answer.leaves == leaves && answer.wish == wish && answer.from == from && isFor(answer);
    });
    const auto automatic = [&] { return find(from, to, sampleRate, bpm, leaves); };
    if (known != answers.end())
        return known->change ? &*known->change : automatic();
    if (allowed_ == 0)
    {
        unfinished_ = true;
        return nullptr;
    }
    --allowed_;
    const auto result = mix::buildTransition({*outgoing, from}, {*incoming, to}, bpm, wish, leaves);
    if (answers.size() == kAnswersPerPair)
        answers.erase(answers.begin());
    auto &answer = answers.emplace_back(Answer{from, to, leaves, wish, outgoing, incoming, bpm, {}});
    // Only a wish can be refused.
    if (wish && std::holds_alternative<std::string>(result))
        return automatic();
    const auto &built = std::get<mix::BuiltTransition>(result);
    Change change{built.outgoing, built.incoming, 0, 0, built.type, built.lengthBeats, built.onBeat, 0, built.seconds};
    const auto sampleOf = [&](double beat) { return static_cast<std::int64_t>(startSample(beat, sampleRate, bpm)); };
    change.entry = sampleOf(change.to.clip.startBeat);
    change.start = std::min(change.entry, sampleOf(mix::fallStart(change.from).value_or(change.to.clip.startBeat)));
    for (auto *curve : {&change.to.volume, &change.to.bass})
        for (auto &point : *curve)
            point.beat = quantizeDouble(point.beat - change.to.clip.startBeat);
    change.to.clip.startBeat = 0;
    const auto songBpm = outgoing->beats.bpm > 0 ? outgoing->beats.bpm : Tempo{}.bpm;
    change.beatSamples = 60.0 * sampleRate / (songBpm * from.clip.speed);
    return &answer.change.emplace(std::move(change));
}

std::optional<int> Changes::secondsOf(const Transition &record) const
{
    const auto answers = answers_.find({record.fromClipId, record.toClipId});
    if (answers == answers_.end())
        return {};
    // The latest answer is the last one.
    for (const auto &answer : answers->second | std::views::reverse)
        if (answer.change && answer.change->type == record.type &&
            quantizeDouble(answer.change->lengthBeats) == quantizeDouble(record.lengthBeats))
            return answer.change->seconds;
    return {};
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
