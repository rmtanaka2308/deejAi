#include "QueueEdits.h"

#include <algorithm>
#include <iterator>

namespace deejai::room
{
namespace
{
CommandError notInQueue()
{
    return {ErrorCode::NotFound, kNotInQueue};
}

auto find(const std::vector<QueueEntry> &queue, const Id &id)
{
    return std::ranges::find(queue, id, &QueueEntry::id);
}

// Why this song cannot be moved or removed. Nothing for the ones that can.
std::optional<CommandError> cannotChange(const std::vector<QueueEntry> &queue, const Held &held, const Id &song)
{
    if (const auto *why = held.whyNot(song))
        return CommandError{ErrorCode::InvalidTarget, *why};
    return find(queue, song) == queue.end() ? std::optional(notInQueue()) : std::nullopt;
}

// The name of the file that the person chose is only in the queue, and the file of the project has an id for a name.
std::string fileNameOf(const ProjectSnapshot &project, const MediaItem &media)
{
    const auto entry = std::ranges::find(project.queue, media.id, &QueueEntry::mediaId);
    if (entry != project.queue.end())
        return entry->fileName;
    auto name = media.title;
    if (name.empty())
    {
        const auto track = std::ranges::find_if(project.tracks, [&](const Track &other) {
            return std::ranges::find(other.clips, media.id, &Clip::mediaId) != other.clips.end();
        });
        if (track == project.tracks.end())
            return media.path.substr(media.path.find_last_of("/\\") + 1);
        name = track->name;
    }
    // In the name of a file they would look like a folder.
    std::ranges::replace(name, '/', '_');
    std::ranges::replace(name, '\\', '_');
    return name + ".wav";
}
} // namespace

const std::string *Held::whyNot(const Id &song) const
{
    const auto found = std::ranges::find(songs, song, &Song::id);
    return found == songs.end() ? nullptr : &found->why;
}

std::size_t songsToCome(const std::vector<QueueEntry> &queue, const Held &held)
{
    const auto end = held.songs.begin() + std::ptrdiff_t(held.started);
    return std::size_t(std::ranges::count_if(queue, [&](const QueueEntry &entry) {
        return std::ranges::find(held.songs.begin(), end, entry.id, &Held::Song::id) == end;
    }));
}

QueueEdit putSong(const ProjectSnapshot &project, const Held &held, const Id &mediaId, const std::optional<Id> &after)
{
    const auto media = std::ranges::find(project.media, mediaId, &MediaItem::id);
    if (media == project.media.end())
        return CommandError{ErrorCode::NotFound, "Esta música não está no projeto."};
    if (songsToCome(project.queue, held) >= kMaxQueued)
        return CommandError{ErrorCode::InvalidTarget,
                            "Por enquanto, a fila aceita até " + std::to_string(kMaxQueued) + " músicas."};
    const QueueEntry entry{generateId(), fileNameOf(project, *media), false, mediaId};
    std::vector<Command> commands{AddToQueueCommand{entry.id, entry.fileName},
                                  LinkQueueEntryCommand{entry.id, mediaId}};
    if (!after)
        return commands;
    auto queue = project.queue;
    queue.push_back(entry);
    auto moved = moveSong(queue, held, entry.id, after);
    if (auto *moves = std::get_if<std::vector<Command>>(&moved))
        moves->insert(moves->begin(), commands.begin(), commands.end());
    return moved;
}

QueueEdit moveSong(const std::vector<QueueEntry> &queue, const Held &held, const Id &song,
                   const std::optional<Id> &after)
{
    if (auto error = cannotChange(queue, held, song))
        return *std::move(error);
    if (after && find(queue, *after) == queue.end())
        return notInQueue();
    // A draft may have lost a song that started in the meantime, so these are the last ones that it still has.
    std::optional<Id> heard;
    auto fixed = queue.begin();
    bool alreadyPlayed = false;
    for (std::size_t i = 0; i < held.songs.size(); ++i)
    {
        const auto &id = held.songs[i].id;
        const auto place = find(queue, id);
        if (place == queue.end())
            continue;
        fixed = place + 1;
        if (i >= held.started)
            continue;
        heard = id;
        alreadyPlayed = alreadyPlayed || after == id;
    }
    // Without a song that is still to come, it goes right after the one that plays.
    const auto before = after && !alreadyPlayed ? after : heard;
    const auto from = find(queue, song), to = before ? find(queue, *before) + 1 : queue.begin();
    // It is already there.
    if (to == from || to == from + 1)
        return std::vector<Command>{};
    if (to < fixed)
        return CommandError{ErrorCode::InvalidTarget, kChangeIsNear};
    return std::vector<Command>{MoveInQueueCommand{song, before}};
}

QueueEdit removeSong(const std::vector<QueueEntry> &queue, const Held &held, const Id &song)
{
    if (auto error = cannotChange(queue, held, song))
        return *std::move(error);
    return std::vector<Command>{RemoveFromQueueCommand{song}};
}
} // namespace deejai::room
