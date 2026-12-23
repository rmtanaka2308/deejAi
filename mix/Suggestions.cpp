#include "Suggestions.h"

#include "QueueOrder.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <utility>
#include <vector>

namespace deejai::mix
{
namespace
{
// Songs that the plan may refuse before giving up. When the end of the song that plays is the problem, it refuses all
// of them, and each one takes about 2 ms.
constexpr int kMostTries = 8;

// A suggestion before it has an id.
struct Found
{
    Suggestion suggestion;
    // The place that it is for, and what is remembered when the person dismisses it there.
    std::string place, dismissal;
};

std::string line(const std::string &a, const std::string &b)
{
    return a + '\n' + b;
}

std::string lineOf(const Suggestion &suggestion)
{
    return line(suggestion.songId,
                std::to_string(static_cast<int>(suggestion.type)) + ' ' + std::to_string(suggestion.beats));
}

Suggestion bestOf(const TransitionChoices &choices, const std::string &songId, std::string reason)
{
    const auto &choice = choices.types.at(choices.best);
    const auto duration = std::ranges::find(choice.durations, *choice.usual, &Duration::beats);
    return {{}, songId, choices.best, duration->beats, duration->seconds, std::move(reason)};
}

// Why a song fits after the one that plays.
std::string reasonFor(const TransitionChoices &choices, KeyMatch key, double outgoingSpeed)
{
    if (choices.best == TransitionType::Fade)
        return "A velocidade é outra: a atual some enquanto esta vem subindo.";
    if (choices.best == TransitionType::Crossfade)
        return std::string(key == KeyMatch::Compatible ? "Os tons combinam. " : "") +
               "A troca é curta, porque não dá para alinhar as batidas.";
    const auto &plan = std::get<AlignedTransition>(choices.types.at(choices.best).durations.front().plan);
    const bool same = std::abs(plan.incomingBpm / (plan.outgoingBpm * outgoingSpeed) - 1) <= 0.01;
    const std::string rhythm = same ? "Mesma velocidade" : "Ritmos que se encaixam";
    return rhythm + (key == KeyMatch::Compatible ? " e tons que combinam."
                     : key == KeyMatch::Clashing ? ", mas os tons não combinam."
                                                 : ".");
}

// Whether the automatic order would rather have the second song right after the one that plays. Nobody analyzed the
// song between them, so nothing that comes later weighs in. A song on the screen only leaves its place for a good
// reason.
bool goesFirst(const PlayingSong &playing, const SongTraits &first, const SongTraits &second, bool onScreen)
{
    const Queue queue{playing, {{"first", first}, {"between", {}, true}, {"second", second}}, onScreen ? 3U : 0U};
    return orderQueue(queue).front().id == "second";
}

std::optional<Found> findNextSong(const Room &room)
{
    if (!room.playing || !room.playing->analysis || room.queue.empty())
        return {};
    const auto &now = *room.playing;
    const auto &first = room.queue.front();
    // One that is not pinned is already the choice of the automatic order.
    if (!first.pinned || !first.analysis)
        return {};
    PlayingSong playing{describeSong(*now.analysis), {}};
    if (playing.traits->bpm)
        playing.groupBpm = *playing.traits->bpm * now.speed;

    struct Candidate
    {
        const RoomSong *song;
        SongTraits traits;
    };
    std::vector<Candidate> candidates;
    for (const auto &song : room.queue)
        if (!song.pinned && song.analysis && song.analysis->audioSha256 != now.analysis->audioSha256)
            candidates.push_back({&song, describeSong(*song.analysis)});

    const auto expected = [&](const SongTraits &traits) {
        return orderQueue({playing, {{"", traits, false}}}).front().reason;
    };
    const auto choicesFor = [&](const RoomSong &song) {
        return transitionChoices(*now.analysis, *song.analysis, now.speed);
    };
    // The order only knows the average speed of a song, and the plan has the last word.
    const auto confirms = [](const TransitionChoices &choices, Meeting meeting) {
        return meeting == Meeting::Together ? choices.best == TransitionType::BassSwap
                                            : meeting != Meeting::Fade || choices.best != TransitionType::Crossfade;
    };
    auto current = describeSong(*first.analysis);
    if (!confirms(choicesFor(first), expected(current).meeting))
        current.bpm.reset();
    for (int tries = 0; tries < kMostTries && !candidates.empty(); ++tries)
    {
        auto best = candidates.begin();
        for (auto other = best + 1; other != candidates.end(); ++other)
            if (goesFirst(playing, best->traits, other->traits, false))
                best = other;
        if (!goesFirst(playing, current, best->traits, true))
            break;
        const auto choices = choicesFor(*best->song);
        const auto reason = expected(best->traits);
        if (!confirms(choices, reason.meeting))
        {
            candidates.erase(best);
            continue;
        }
        const auto place = line("next", now.id);
        return Found{bestOf(choices, best->song->id, reasonFor(choices, reason.key, now.speed)), place,
                     line(place, best->traits.audioSha256)};
    }
    return {};
}

std::optional<Found> findTransition(const Room &room, const OpenTransition &open)
{
    const auto to = std::ranges::find(room.queue, open.songId, &RoomSong::id);
    if (to == room.queue.end() || (to == room.queue.begin() && !room.playing))
        return {};
    const auto &from = to == room.queue.begin() ? *room.playing : *std::prev(to);
    if (!from.analysis || !to->analysis)
        return {};
    const auto choices = transitionChoices(*from.analysis, *to->analysis, from.speed);
    auto suggestion = bestOf(choices, to->id, choices.reason);
    if (suggestion.type == open.type && std::abs(suggestion.beats - open.beats) < 0.001)
        return {};
    const auto place = line("transition", from.id);
    const auto dismissal = line(place, lineOf(suggestion));
    return Found{std::move(suggestion), place, dismissal};
}

std::optional<Found> find(const Room &room)
{
    return room.editing ? findTransition(room, *room.editing) : findNextSong(room);
}
} // namespace

void Suggestions::turn(bool shouldBeOn)
{
    on = shouldBeOn;
}

std::optional<Suggestion> Suggestions::suggest(const Room &room)
{
    auto found = on ? find(room) : std::nullopt;
    if (!found || dismissed.contains(found->dismissal))
        return {};
    auto &id = ids[line(found->place, lineOf(found->suggestion))];
    if (id.empty())
        id = generateId();
    found->suggestion.id = id;
    return std::move(found->suggestion);
}

std::optional<Suggestion> Suggestions::accept(std::string_view id, const Room &room)
{
    auto now = suggest(room);
    return now && now->id == id ? now : std::nullopt;
}

bool Suggestions::dismiss(std::string_view id, const Room &room)
{
    if (!accept(id, room))
        return false;
    dismissed.insert(find(room)->dismissal);
    return true;
}
} // namespace deejai::mix
