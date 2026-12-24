#pragma once

#include "Commands.h"
#include "ProjectModel.h"

#include <cstddef>
#include <optional>
#include <string>
#include <variant>
#include <vector>

// What may be done to the queue of the Sala (RF-30), by the person and by the AI (RF-10). The rules are only here. Pure
// functions: they look at the queue of the project or of a draft, and what they refuse is said in words for the person.
namespace deejai::room
{
// Songs still to come that fit in the queue. Each one takes about 92 MB of disk for 4 minutes, so a big folder could
// fill it. Provisional: the long queue comes later (PR 5 of ADR 0010).
inline constexpr std::size_t kMaxQueued = 100;

// What the playback keeps in its place. It always comes from the project, also for the queue of a draft.
struct Held
{
    struct Song
    {
        Id id;
        // Why it cannot be moved or removed.
        std::string why;
    };
    // From the first one that played to the last one that is about to start.
    std::vector<Song> songs;
    // How many of them already started. The last of these is the one that is heard.
    std::size_t started = 0;
};

// The commands that do it, which are none when the song already is there, or why it cannot be done.
using QueueEdit = std::variant<std::vector<Command>, CommandError>;

// A song that the project already has, right after another one or at the end.
QueueEdit putSong(const ProjectSnapshot &project, const Held &held, const Id &mediaId,
                  const std::optional<Id> &after = std::nullopt);
// Without `after`, or with one that already played, the song becomes the next one.
QueueEdit moveSong(const std::vector<QueueEntry> &queue, const Held &held, const Id &song,
                   const std::optional<Id> &after);
// Only out of the queue. The Sala takes it out of the mix when this enters the project, so a clip that it moved in the
// meantime is no conflict with the request.
QueueEdit removeSong(const std::vector<QueueEntry> &queue, const Held &held, const Id &song);
} // namespace deejai::room
