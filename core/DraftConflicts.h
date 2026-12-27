#pragma once

#include "Commands.h"
#include "ProjectModel.h"

#include <string>
#include <vector>

namespace deejai
{
// The parts of a project that two sides may change without disturbing each other. As in ProjectChanges, a channel does
// not include what it contains.
enum class ConflictKind
{
    Tempo,
    Master,
    Media,
    Track,
    Bus,
    Effect,
    Clip,
    Curve,
    Transition,
    QueueEntry,
    QueueShuffle,
    // The place of the items of a list, which is not a value of any of them.
    TrackOrder,
    EffectOrder,
    QueueOrder,
};

struct DraftConflict
{
    ConflictKind kind = ConflictKind::Tempo;
    // The id of the project for shuffle, tempo and the order of its tracks or queue, and the id of the channel for a
    // curve and for the order of its effects.
    Id id;
    // What the person knows it by, also after it was deleted: the song of a clip, both songs of a transition, the
    // channel of an effect or curve. Empty for what belongs to the project or to the master.
    std::string name;

    bool operator==(const DraftConflict &) const = default;
};

// What is left of a request to the AI after what played and what the app did by itself since it was opened (ADR 0012).
struct DraftFit
{
    // What can still enter, without what the request wanted to do to the `started` songs. A chosen transition may be
    // for another previous song than in the draft, because what played separated the two.
    std::vector<Command> commands{};
    // The entries of the queue that the request moves or takes out, but that can no longer change. Each one once, in
    // the order of the queue.
    std::vector<Id> started{};
    // All the entries of the queue that can no longer change. The app may have put them ahead of others by itself, so
    // their place is no conflict.
    std::vector<Id> held{};
};

// Whether a request to the AI still fits a project that the person went on editing (ADR 0005). `commands` turned
// `origin` into `draft`, and would now be applied to `current`. They are repeated here on a copy, because only the
// result shows what they would take with them. When the answer is empty, they are valid and every change of both sides
// is in the result. Otherwise it says what is in the way, each object once.
//
// Undoing and doing again, or two sides that do the same, is no conflict: only the values count.
//
// Nor is what the app does by itself in `current`: linking a queue entry that had no media, or changing only its clip,
// and the place of the `held` entries of the queue. Nor is losing the transition chosen for a pair whose first song
// left the queue on both sides. Nor is the place of the `drawn` entries, which shuffle chose in the draft and nobody
// asked for. One that the person fixed meanwhile keeps the place that they gave it.
std::vector<DraftConflict> findDraftConflicts(const ProjectSnapshot &origin, const ProjectSnapshot &current,
                                              const ProjectSnapshot &draft, const std::vector<Command> &commands,
                                              const std::vector<Id> &held = {}, const std::vector<Id> &drawn = {});
} // namespace deejai
