#include "DraftConflicts.h"

#include "CommandExecutor.h"
#include "ValueTreeSchema.h"

#include <algorithm>
#include <array>
#include <compare>
#include <cstddef>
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
            // "<effect id>.<parameter>" when the curve is of an effect.
            if constexpr (requires { cmd.param; })
                if (const auto dot = cmd.param.find('.'); dot != std::string::npos)
                    add(cmd.param.substr(0, dot));
        },
        command);
    return ids;
}

// Whether the pairs that `side` put in another order are still in that order in `result`. A new item counts as added at
// the end, which is where the commands put it before moving it.
template <class Item>
bool keepsOrder(const std::vector<Item> &origin, const std::vector<Item> &side, const std::vector<Item> &result)
{
    const auto placesIn = [](const std::vector<Item> &items) {
        std::unordered_map<std::string_view, std::size_t> places;
        for (const auto &item : items)
            places.emplace(item.id, places.size());
        return places;
    };
    const auto before = placesIn(origin), after = placesIn(result);
    std::vector<std::pair<std::size_t, std::size_t>> moves;
    for (const auto &item : side)
        if (const auto kept = after.find(item.id); kept != after.end())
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
               const std::vector<Command> &commands)
        : origin_(origin), current_(current), draft_(draft)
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
        compare<QueueEntry>(ConflictKind::QueueEntry, [](const auto &project, auto found) {
            for (const auto &entry : project.queue)
                found({entry.id}, entry);
        });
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

        if (!fits(&ProjectSnapshot::queue))
            report(ConflictKind::QueueOrder, current_.id);
    }

    const ProjectSnapshot &origin_, &current_, &draft_;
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
                                              const std::vector<Id> & /*held*/)
{
    return Comparison(origin, current, draft, commands).conflicts();
}
} // namespace deejai
