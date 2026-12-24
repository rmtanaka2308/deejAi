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
    // The place of the items of a list, which is not a value of any of them.
    TrackOrder,
    EffectOrder,
    QueueOrder,
};

struct DraftConflict
{
    ConflictKind kind = ConflictKind::Tempo;
    // The id of the project for the tempo and for the order of its tracks or queue, and the id of the channel for a
    // curve and for the order of its effects.
    Id id;
    // What the person knows it by, also after it was deleted: the song of a clip, both songs of a transition, the
    // channel of an effect or curve. Empty for what belongs to the project or to the master.
    std::string name;

    bool operator==(const DraftConflict &) const = default;
};

// Whether a request to the AI still fits a project that the person went on editing (ADR 0005). `commands` turned
// `origin` into `draft`, and would now be applied to `current`. They are repeated here on a copy, because only the
// result shows what they would take with them. When the answer is empty, they are valid and every change of both sides
// is in the result. Otherwise it says what is in the way, each object once.
//
// Undoing and doing again, or two sides that do the same, is no conflict: only the values count.
std::vector<DraftConflict> findDraftConflicts(const ProjectSnapshot &origin, const ProjectSnapshot &current,
                                              const ProjectSnapshot &draft, const std::vector<Command> &commands);
} // namespace deejai
