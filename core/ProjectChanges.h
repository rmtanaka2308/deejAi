#pragma once

#include "ProjectModel.h"

#include <cstddef>
#include <optional>
#include <string>
#include <vector>

namespace deejai
{
// An object that an edit created, changed or moved, as it is after the edit.
template <class T> struct Placed
{
    // The track, bus or "master" that holds it. Empty for the lists of the project itself.
    Id ownerId;
    std::size_t index = 0;
    T item;
};

// A track or a bus without what it contains.
struct ChannelHead
{
    Id id;
    std::string name;
    Mixer mixer;
};

struct ChangedCurve
{
    Id ownerId;
    // Without points, the curve no longer exists.
    AutomationCurve curve;
};

// What turns one revision of the project into the next. An object may be here without having changed, when
// the edit put it back as it was. How to apply it is in contract/README.md.
struct ProjectChanges
{
    // What left with its track or bus is not listed. A track or bus that left and came back is also below,
    // with everything it contains.
    std::vector<Id> removed;
    std::optional<Tempo> tempo;
    std::optional<bool> queueShuffle;
    std::optional<double> masterVolumeDb;
    // Each list is in increasing index order.
    std::vector<Placed<MediaItem>> media;
    std::vector<Placed<ChannelHead>> tracks;
    std::vector<Placed<ChannelHead>> buses;
    std::vector<Placed<Effect>> effects;
    std::vector<Placed<Clip>> clips;
    std::vector<ChangedCurve> curves;
    std::vector<Placed<Transition>> transitions;
    std::vector<Placed<QueueEntry>> queue;
};
} // namespace deejai
