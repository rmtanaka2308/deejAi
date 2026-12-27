#include "DraftConflicts.h"

#include "CommandExecutor.h"
#include "ValueTreeSchema.h"

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
#include <iterator>
#include <map>
#include <optional>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <utility>
#include <variant>

namespace deejai
{
namespace
{
const Id kMaster{kMasterOutputId};

// Calls `visit(id, name, effects, curves)` for every track, every bus and the master.
template <class Visit> void forEachChannel(const ProjectSnapshot &project, Visit visit)
{
    static const std::string kNoName;
    static const std::vector<AutomationCurve> kNoCurves;
    for (const auto &track : project.tracks)
        visit(track.id, track.name, track.effects, track.automation);
    for (const auto &bus : project.buses)
        visit(bus.id, bus.name, bus.effects, kNoCurves);
    visit(kMaster, kNoName, project.master.effects, project.master.automation);
}

template <class Item> const Item *find(const std::vector<Item> &items, const Id &id)
{
    const auto found = std::ranges::find(items, id, &Item::id);
    return found == items.end() ? nullptr : &*found;
}

std::optional<std::string> clipName(const ProjectSnapshot &project, const Id &id)
{
    for (const auto &track : project.tracks)
        if (const auto *clip = find(track.clips, id))
        {
            const auto *media = find(project.media, clip->mediaId);
            return media == nullptr || media->title.empty() ? track.name : media->title;
        }
    return std::nullopt;
}

// What the person knows the object by, or nothing when the project does not have it.
std::optional<std::string> nameIn(const ProjectSnapshot &project, ConflictKind kind, const Id &id)
{
    std::optional<std::string> name;
    switch (kind)
    {
    case ConflictKind::QueueShuffle:
    case ConflictKind::Tempo:
    case ConflictKind::Master:
    case ConflictKind::TrackOrder:
    case ConflictKind::QueueOrder:
        return "";
    case ConflictKind::Media:
        // The folder means nothing to the person.
        if (const auto *media = find(project.media, id))
            name = media->title.empty() ? media->path.substr(media->path.find_last_of("/\\") + 1) : media->title;
        return name;
    case ConflictKind::Track:
    case ConflictKind::Bus:
    case ConflictKind::Curve:
    case ConflictKind::EffectOrder:
    case ConflictKind::Effect:
        forEachChannel(project, [&](const Id &channel, const std::string &itsName, const auto &effects, const auto &) {
            if (kind == ConflictKind::Effect ? find(effects, id) != nullptr : channel == id)
                name = itsName;
        });
        return name;
    case ConflictKind::Clip:
        return clipName(project, id);
    case ConflictKind::Transition:
        if (const auto *transition = find(project.transitions, id))
            name = clipName(project, transition->fromClipId).value_or("") + " → " +
                   clipName(project, transition->toClipId).value_or("");
        return name;
    case ConflictKind::QueueEntry:
        if (const auto *entry = find(project.queue, id))
            name = entry->fileName;
        return name;
    }
    return name;
}

// The ids that a command names, for when it is refused. Without the master, which is always there.
std::vector<Id> idsIn(const Command &command)
{
    // The new entry of a song that goes back to the queue is only in the draft. What the person knows is the old one.
    if (const auto *addition = std::get_if<AddToQueueCommand>(&command); addition && addition->replacesEntryId)
        return {*addition->replacesEntryId};
    std::vector<Id> ids;
    const auto add = [&](const std::optional<Id> &id) {
        if (id && *id != kMaster)
            ids.push_back(*id);
    };
    std::visit(
        [&](const auto &cmd) {
            if constexpr (requires { cmd.id; })
                add(cmd.id);
            if constexpr (requires { cmd.trackId; })
                add(cmd.trackId);
            if constexpr (requires { cmd.targetTrackId; })
                add(cmd.targetTrackId);
            if constexpr (requires { cmd.mediaId; })
                add(cmd.mediaId);
            if constexpr (requires { cmd.clipId; })
                add(cmd.clipId);
            if constexpr (requires { cmd.rightClipId; })
                add(cmd.rightClipId);
            if constexpr (requires { cmd.newClipId; })
                add(cmd.newClipId);
            if constexpr (requires { cmd.fromClipId; })
                add(cmd.fromClipId);
            if constexpr (requires { cmd.toClipId; })
                add(cmd.toClipId);
            if constexpr (requires { cmd.targetId; })
                add(cmd.targetId);
            if constexpr (requires { cmd.busId; })
                add(cmd.busId);
            if constexpr (requires { cmd.outputId; })
                add(cmd.outputId);
            if constexpr (requires { cmd.effectId; })
                add(cmd.effectId);
            if constexpr (requires { cmd.transitionId; })
                add(cmd.transitionId);
            if constexpr (requires { cmd.entryId; })
                add(cmd.entryId);
            if constexpr (requires { cmd.afterId; })
                add(cmd.afterId);
            if constexpr (requires { cmd.chosenTransition; })
                if (cmd.chosenTransition)
                    add(cmd.chosenTransition->previousEntryId);
            // "<effect id>.<parameter>" when the curve is of an effect.
            if constexpr (requires { cmd.param; })
                if (const auto dot = cmd.param.find('.'); dot != std::string::npos)
                    add(cmd.param.substr(0, dot));
        },
        command);
    return ids;
}

bool contains(const std::vector<Id> &ids, const Id &id)
{
    return std::ranges::find(ids, id) != ids.end();
}

using Places = std::unordered_map<std::string_view, std::size_t>;
template <class Item> Places placesIn(const std::vector<Item> &items)
{
    Places places;
    for (const auto &item : items)
        places.emplace(item.id, places.size());
    return places;
}

// Whether the pairs that `side` put in another order are still in that order in `result`. A new item counts as added at
// the end, which is where the commands put it before moving it. The `held` ones are in no pair.
template <class Item>
bool keepsOrder(const std::vector<Item> &origin, const std::vector<Item> &side, const std::vector<Item> &result,
                const std::vector<Id> &held = {})
{
    const auto before = placesIn(origin), after = placesIn(result);
    std::vector<std::pair<std::size_t, std::size_t>> moves;
    for (const auto &item : side)
        if (const auto kept = after.find(item.id); kept != after.end() && !contains(held, item.id))
        {
            const auto old = before.find(item.id);
            moves.emplace_back(old == before.end() ? origin.size() : old->second, kept->second);
        }
    for (std::size_t i = 0; i < moves.size(); ++i)
        for (std::size_t j = i + 1; j < moves.size(); ++j)
            if (moves[i].first >= moves[j].first && moves[i].second > moves[j].second)
                return false;
    return true;
}

class Comparison
{
  public:
    Comparison(const ProjectSnapshot &origin, const ProjectSnapshot &current, const ProjectSnapshot &draft,
               const std::vector<Command> &commands, const std::vector<Id> &held, const std::vector<Id> &drawn)
        : origin_(origin), current_(current), draft_(draft), commands_(commands), held_(held), drawn_(drawn)
    {
        // As the bus rehearses a group, but keeping which command was refused.
        auto root = schema::createProjectTreeFromSnapshot(current);
        for (const auto &command : commands)
            if (!internal::applyCommand(root, nullptr, command).ok)
            {
                refused_ = true;
                named_ = idsIn(command);
                return;
            }
        result_ = schema::readSnapshot(root);
    }

    std::vector<DraftConflict> conflicts()
    {
        compareObjects();
        const auto bpm = current_.tempo.bpm;
        if (timed_ && bpm != origin_.tempo.bpm && bpm != draft_.tempo.bpm)
            report(ConflictKind::Tempo, current_.id);
        if (refused_)
            explainRefusal();
        else
            compareOrders();
        return std::move(conflicts_);
    }

  private:
    struct Key
    {
        std::string_view id;
        // The parameter of a curve, which has no id of its own.
        std::string_view part{};

        auto operator<=>(const Key &) const = default;
    };
    struct Suspect
    {
        ConflictKind kind;
        Id id;
        bool byPerson;
        bool named;
    };

    void report(ConflictKind kind, const Id &id)
    {
        if (std::ranges::any_of(conflicts_, [&](const auto &known) { return known.kind == kind && known.id == id; }))
            return;
        std::optional<std::string> name;
        for (const auto *project : {&current_, &origin_, &draft_})
            if (!name)
                name = nameIn(*project, kind, id);
        // Even without a name, a conflict must never be left out.
        conflicts_.push_back({kind, id, name.value_or("")});
    }

    // `visit(project, found)` calls `found(key, fields...)` for each object of the kind. Two objects are the same when
    // all their fields are equal.
    template <class... Fields, class Visit> void compare(ConflictKind kind, Visit visit)
    {
        // In the origin, in the current project, in the draft and in the result.
        std::map<Key, std::array<std::optional<std::tuple<const Fields &...>>, 4>> objects;
        const std::array<const ProjectSnapshot *, 4> projects{&origin_, &current_, &draft_,
                                                              result_ ? &*result_ : nullptr};
        for (std::size_t side = 0; side < projects.size(); ++side)
            if (projects[side] != nullptr)
                visit(*projects[side],
                      [&](Key key, const Fields &...fields) { objects[key][side].emplace(fields...); });

        const bool hasTime =
            kind == ConflictKind::Clip || kind == ConflictKind::Curve || kind == ConflictKind::Transition;
        for (const auto &[key, values] : objects)
        {
            const auto &[before, person, ai, after] = values;
            const bool byPerson = person != before, byAi = ai != before;
            timed_ |= hasTime && byAi;
            const Id id{key.id};
            if ((byPerson && byAi && person != ai) || (result_ && after != (byPerson ? person : ai)))
                report(kind, id);
            // A curve goes by the id of its channel, but it is never what a command needs.
            const bool named = kind != ConflictKind::Curve && std::ranges::find(named_, id) != named_.end();
            if (refused_ && (byPerson || named))
                suspects_.push_back({kind, id, byPerson, named});
        }
    }

    void compareObjects()
    {
        compare<bool>(ConflictKind::QueueShuffle,
                      [](const auto &project, auto found) { found({project.id}, project.queueShuffle); });
        compare<Tempo>(ConflictKind::Tempo,
                       [](const auto &project, auto found) { found({project.id}, project.tempo); });
        compare<double>(ConflictKind::Master,
                        [](const auto &project, auto found) { found({kMaster}, project.master.volumeDb); });
        compare<MediaItem>(ConflictKind::Media, [](const auto &project, auto found) {
            for (const auto &media : project.media)
                found({media.id}, media);
        });
        compare<std::string, Mixer>(ConflictKind::Track, [](const auto &project, auto found) {
            for (const auto &track : project.tracks)
                found({track.id}, track.name, track.mixer);
        });
        compare<std::string, Mixer>(ConflictKind::Bus, [](const auto &project, auto found) {
            for (const auto &bus : project.buses)
                found({bus.id}, bus.name, bus.mixer);
        });
        compare<Id, Effect>(ConflictKind::Effect, [](const auto &project, auto found) {
            forEachChannel(project, [&](const Id &channel, const auto &, const auto &effects, const auto &) {
                for (const auto &effect : effects)
                    found({effect.id}, channel, effect);
            });
        });
        // With its track, because moving a clip to another one changes the clip and neither track.
        compare<Id, Clip>(ConflictKind::Clip, [](const auto &project, auto found) {
            for (const auto &track : project.tracks)
                for (const auto &clip : track.clips)
                    found({clip.id}, track.id, clip);
        });
        compare<AutomationCurve>(ConflictKind::Curve, [](const auto &project, auto found) {
            forEachChannel(project, [&](const Id &channel, const auto &, const auto &, const auto &curves) {
                for (const auto &curve : curves)
                    found({channel, curve.param}, curve);
            });
        });
        compare<Transition>(ConflictKind::Transition, [](const auto &project, auto found) {
            for (const auto &transition : project.transitions)
                found({transition.id}, transition);
        });
        using Link = std::optional<Id>;
        // compare() keeps references to the fields.
        static const std::optional<ChosenTransition> kNoChoice;
        static const Link kNoEntry;
        compare<std::string, bool, Link, Link, std::optional<ChosenTransition>, Link>(
            ConflictKind::QueueEntry, [&](const auto &project, auto found) {
                for (const auto &entry : project.queue)
                {
                    const auto &linked = isLinkedByApp(entry) ? *find(origin_.queue, entry.id) : entry;
                    // Whoever points to a song loses that when it leaves (ADRs 0013 and 0014), so when both sides took
                    // the song out, the loss is an edit of neither. When the AI kept it, the loss still counts.
                    const bool isOrigin = &project == &origin_;
                    const auto &choice = entry.chosenTransition;
                    const bool hasLostChoice = isOrigin && choice && isGoneOnBothSides(choice->previousEntryId);
                    const bool hasLostReplaced =
                        isOrigin && entry.replacesEntryId && isGoneOnBothSides(*entry.replacesEntryId);
                    found({entry.id}, entry.fileName, entry.fixed, linked.mediaId, linked.clipId,
                          hasLostChoice ? kNoChoice : choice, hasLostReplaced ? kNoEntry : entry.replacesEntryId);
                }
            });
    }

    static bool sameLink(const QueueEntry &a, const QueueEntry &b)
    {
        return a.mediaId == b.mediaId && a.clipId == b.clipId;
    }
    // Whether the entry has the link of the current project, and all that is new in it is what the Sala does by itself:
    // the media of a song that had none, or another clip of the same media. A link that the AI changed too is no longer
    // only of the app.
    bool isLinkedByApp(const QueueEntry &entry) const
    {
        const auto *before = find(origin_.queue, entry.id), *now = find(current_.queue, entry.id),
                   *ai = find(draft_.queue, entry.id);
        return before != nullptr && now != nullptr && sameLink(entry, *now) &&
               (ai == nullptr || sameLink(*ai, *before)) && (!before->mediaId || before->mediaId == now->mediaId);
    }

    bool isGoneOnBothSides(const Id &entryId) const
    {
        return find(current_.queue, entryId) == nullptr && find(draft_.queue, entryId) == nullptr;
    }

    // Every command was valid in the draft, so something that the person did is in the way of this one. The best answer
    // is what it names and the person changed. A place in a list may be gone without that, and then it is what the
    // command names. The AI may even have deleted that later, and all that is left is what the person changed.
    void explainRefusal()
    {
        const auto reportIf = [&](auto applies) {
            bool any = false;
            for (const auto &suspect : suspects_)
                if (applies(suspect))
                {
                    report(suspect.kind, suspect.id);
                    any = true;
                }
            return any;
        };
        if (!reportIf([](const Suspect &suspect) { return suspect.named && suspect.byPerson; }) &&
            !reportIf([](const Suspect &suspect) { return suspect.named; }) && conflicts_.empty())
            reportIf([](const Suspect &suspect) { return suspect.byPerson; });
    }

    template <class Item> bool fits(const std::vector<Item> ProjectSnapshot::*list) const
    {
        return keepsOrder(origin_.*list, current_.*list, *result_.*list) &&
               keepsOrder(origin_.*list, draft_.*list, *result_.*list);
    }

    void compareOrders()
    {
        if (!fits(&ProjectSnapshot::tracks))
            report(ConflictKind::TrackOrder, current_.id);

        using Effects = std::unordered_map<std::string_view, const std::vector<Effect> *>;
        const auto effectsIn = [](const ProjectSnapshot &project) {
            Effects lists;
            forEachChannel(project, [&](const Id &channel, const auto &, const auto &effects, const auto &) {
                lists.emplace(channel, &effects);
            });
            return lists;
        };
        const auto before = effectsIn(origin_), person = effectsIn(current_), ai = effectsIn(draft_);
        const auto listOf = [](const Effects &lists, const Id &channel) -> const std::vector<Effect> & {
            static const std::vector<Effect> kNone;
            const auto found = lists.find(channel);
            return found == lists.end() ? kNone : *found->second;
        };
        forEachChannel(*result_, [&](const Id &channel, const auto &, const auto &effects, const auto &) {
            const auto &old = listOf(before, channel);
            if (!keepsOrder(old, listOf(person, channel), effects) || !keepsOrder(old, listOf(ai, channel), effects))
                report(ConflictKind::EffectOrder, channel);
        });

        auto freeOfPerson = held_, freeOfAi = held_;
        freeOfAi.insert(freeOfAi.end(), drawn_.begin(), drawn_.end());
        std::ranges::copy_if(drawn_, std::back_inserter(freeOfPerson), [&](const Id &id) {
            const auto *entry = find(current_.queue, id);
            return entry != nullptr && !entry->fixed;
        });
        if (!keepsOrder(origin_.queue, current_.queue, result_->queue, freeOfPerson) ||
            !keepsOrder(origin_.queue, draft_.queue, result_->queue, freeOfAi) || takesOverPlace())
            report(ConflictKind::QueueOrder, current_.id);
    }

    // Whether the AI moved a song away from the place that the person chose for it. The two orders may still fit, when
    // both moved it to the same side, but the choice of the person would be lost.
    bool takesOverPlace() const
    {
        std::vector<Id> moved;
        for (const auto &command : commands_)
            if (const auto *move = std::get_if<MoveInQueueCommand>(&command); move && move->fixed)
                moved.push_back(move->entryId);
        if (moved.empty())
            return false;
        const auto before = placesIn(origin_.queue), now = placesIn(current_.queue), after = placesIn(result_->queue);
        const auto isNewlyFixed = [&](const QueueEntry &entry) {
            return entry.fixed && !origin_.queue[before.at(entry.id)].fixed;
        };
        // The songs that both projects of the person have, and that stay.
        std::vector<const QueueEntry *> songs;
        for (const auto &entry : current_.queue)
            if (before.contains(entry.id) && after.contains(entry.id) && !contains(held_, entry.id))
                songs.push_back(&entry);
        return std::ranges::any_of(songs, [&](const QueueEntry *song) {
            // Whoever orders the queue by itself never moves a fixed one, and the person always fixes what they move.
            if (!song->fixed || !contains(moved, song->id))
                return false;
            const auto isAhead = [&](const Places &places, const QueueEntry *other) {
                return places.at(other->id) < places.at(song->id);
            };
            bool byPerson = false, isElsewhere = false;
            // Which drawn songs are ahead says nothing, only how many: they take the places that the others leave.
            int drawnAhead = 0;
            for (const auto *other : songs)
            {
                // When only the other one became fixed, it is the one that the person moved.
                byPerson |=
                    isAhead(before, other) != isAhead(now, other) && (isNewlyFixed(*song) || !isNewlyFixed(*other));
                if (contains(drawn_, other->id))
                    drawnAhead += int(isAhead(after, other)) - int(isAhead(now, other));
                else
                    isElsewhere |= isAhead(now, other) != isAhead(after, other) && !contains(moved, other->id);
            }
            return byPerson && (isElsewhere || drawnAhead != 0);
        });
    }

    const ProjectSnapshot &origin_, &current_, &draft_;
    const std::vector<Command> &commands_;
    const std::vector<Id> &held_, &drawn_;
    std::optional<ProjectSnapshot> result_;
    // Without a result, because a command is no longer valid. These are the ids in it.
    bool refused_ = false;
    std::vector<Id> named_;
    std::vector<Suspect> suspects_;
    // The AI edited something that is placed in beats.
    bool timed_ = false;
    std::vector<DraftConflict> conflicts_;
};
} // namespace

std::vector<DraftConflict> findDraftConflicts(const ProjectSnapshot &origin, const ProjectSnapshot &current,
                                              const ProjectSnapshot &draft, const std::vector<Command> &commands,
                                              const std::vector<Id> &held, const std::vector<Id> &drawn)
{
    return Comparison(origin, current, draft, commands, held, drawn).conflicts();
}
} // namespace deejai
