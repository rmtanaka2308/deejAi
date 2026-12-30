#include "QueueEdits.h"

#include "AutoOrder.h"
#include "ShuffleOrder.h"
#include "Timeline.h"

#include <algorithm>
#include <iterator>
#include <utility>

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

// A new entry with this media, right after another one or at the end. It is the first command.
QueueEdit putEntry(const ProjectSnapshot &project, const Held &held, const QueueEntry &entry,
                   const std::optional<Id> &after)
{
    if (auto why = whyFull(project.queue, held))
        return CommandError{ErrorCode::InvalidTarget, *std::move(why)};
    std::vector<Command> commands{AddToQueueCommand{entry.id, entry.fileName, entry.replacesEntryId},
                                  LinkQueueEntryCommand{entry.id, *entry.mediaId}};
    if (!after)
        return commands;
    auto queue = project.queue;
    queue.push_back(entry);
    auto moved = moveSong(queue, held, entry.id, after, project.media);
    if (auto *moves = std::get_if<std::vector<Command>>(&moved))
        moves->insert(moves->begin(), commands.begin(), commands.end());
    return moved;
}

// Whether the history puts a song of both queues in another place, not counting what others did around it: the ones
// that came, left or were moved (including loose songs drawn across a fixed one by shuffle), and the ones that it
// passed or that passed it because they were not read.
bool isMoved(const QueueEntry &then, const std::vector<QueueEntry> &history, const QueueEntry &now,
             const std::vector<QueueEntry> &shown, const WentAhead &wentAhead, bool ignoreLoose)
{
    // The app orders the loose ones, and never by the history.
    if (!then.fixed && !now.fixed)
        return false;
    const auto place = [&](const std::vector<QueueEntry> &queue, const std::vector<QueueEntry> &other) {
        return std::count_if(queue.begin(), find(queue, now.id), [&](const QueueEntry &before) {
            const auto same = find(other, before.id);
            const bool wasMovedItself = then.fixed == now.fixed && same != other.end() &&
                                        (same->fixed != before.fixed || (ignoreLoose && !before.fixed && !same->fixed));
            return same != other.end() && !wasMovedItself && !wentAhead(before.id, now.id) &&
                   !wentAhead(now.id, before.id);
        });
    };
    return place(history, shown) != place(shown, history);
}

// How many songs of the queue, from the first, the playback holds.
std::size_t heldFront(const std::vector<QueueEntry> &queue, const Held &held)
{
    std::size_t front = 0;
    for (const auto &song : held.songs)
        if (const auto place = find(queue, song.id); place != queue.end())
            front = std::max(front, std::size_t(place - queue.begin()) + 1);
    return front;
}
std::vector<QueueEntry> withUndrawnFixed(std::vector<QueueEntry> queue, const Held &held)
{
    for (auto &entry : queue)
        entry.fixed = entry.fixed || std::ranges::find(held.undrawn, entry.id) != held.undrawn.end();
    return queue;
}
// The places that a draw may change.
std::vector<std::size_t> drawnPlaces(const std::vector<QueueEntry> &queue, const Held &held)
{
    const auto shown = withUndrawnFixed(queue, held);
    std::vector<std::size_t> places;
    for (auto i = heldFront(queue, held); i < queue.size(); ++i)
        if (!staysInPlace(shown, i))
            places.push_back(i);
    return places;
}
// What leads to `queue`, which only differs in these places. From the start, each song goes right after the one before
// it, so the others end in their places without being moved.
void addDraw(std::vector<Command> &commands, const std::vector<QueueEntry> &queue,
             const std::vector<std::size_t> &places)
{
    for (const auto i : places)
        commands.push_back(
            MoveInQueueCommand{queue[i].id, i > 0 ? std::optional(queue[i - 1].id) : std::nullopt, false});
}

// What a request draws at once.
struct Draw
{
    // In their new order.
    std::vector<Id> songs;
    // The one right before the first of them in the draft.
    std::optional<Id> after;
};

// The songs that the request adds enter after the ones that came in meanwhile, but these have to stay at the end. So
// each added song that is drawn passes them, in the places that a draw may change: up to another drawn song, or to the
// one that it follows in the draft. Returns whether any of them did.
bool passNewcomers(std::vector<QueueEntry> &queue, const std::vector<std::size_t> &places, const Held &held,
                   const Draw &draw, const std::vector<QueueEntry> &known)
{
    const auto isDrawn = [&](std::size_t place) {
        return std::ranges::find(draw.songs, queue[place].id) != draw.songs.end();
    };
    const auto after = draw.after ? find(queue, *draw.after) : queue.end();
    // The person may have moved a fixed one, and then it says nothing about the songs that are now after it.
    const bool isThere = after != queue.end() && (!after->fixed || held.whyNot(after->id));
    const auto follows = isThere ? std::optional(std::size_t(after - queue.begin())) : std::nullopt;
    bool passed = false;
    // From the front, or one that is added earlier would still be behind a newcomer, and in the way of the next ones.
    for (auto at = places.begin(); at != places.end(); ++at)
    {
        const auto song = queue[*at].id;
        if (!isDrawn(*at) || find(known, song) != known.end())
            continue;
        // Only the first of the draw says what it follows. The others follow a drawn song.
        const auto behind = song == draw.songs.front() ? follows : std::nullopt;
        const auto stop = std::find_if(std::make_reverse_iterator(at), places.rend(), [&](std::size_t place) {
            return isDrawn(place) || (behind && place <= *behind);
        });
        // Without anything to stop at, it stays.
        if (stop == places.rend() && !(behind && *behind < *at))
            continue;
        for (auto to = at; to != stop.base(); --to)
        {
            std::swap(queue[*to], queue[*std::prev(to)]);
            passed = true;
        }
    }
    return passed;
}

// What a command of these edits does to the queue.
void follow(std::vector<QueueEntry> &queue, const Command &command)
{
    const auto place = [&](const Id &id) { return std::ranges::find(queue, id, &QueueEntry::id); };
    if (const auto *added = std::get_if<AddToQueueCommand>(&command))
        queue.push_back({added->id, added->fileName});
    else if (const auto *removed = std::get_if<RemoveFromQueueCommand>(&command))
        std::erase_if(queue, [&](const QueueEntry &entry) { return entry.id == removed->entryId; });
    else if (const auto *moved = std::get_if<MoveInQueueCommand>(&command))
    {
        const auto from = place(moved->entryId);
        // The command will be refused, and the conflicts say why.
        if (from == queue.end() || (moved->afterId && place(*moved->afterId) == queue.end()))
            return;
        auto entry = std::move(*from);
        entry.fixed = moved->fixed;
        queue.erase(from);
        queue.insert(moved->afterId ? place(*moved->afterId) + 1 : queue.begin(), std::move(entry));
    }
}
// The song right before this one, or nothing.
std::optional<Id> songBefore(const std::vector<QueueEntry> &queue, const Id &song)
{
    const auto place = find(queue, song);
    return place == queue.end() || place == queue.begin() ? std::nullopt : std::optional(std::prev(place)->id);
}

// Puts the drawn songs in the places that they may take. The ones that are not `known` are new in the queue. Returns
// the places that changed.
std::vector<std::size_t> enterDraw(std::vector<QueueEntry> &queue, const Held &held, const Draw &draw,
                                   const std::vector<QueueEntry> &known)
{
    const auto free = drawnPlaces(queue, held);
    const bool passed = passNewcomers(queue, free, held, draw, known);
    auto places = free;
    std::erase_if(places,
                  [&](std::size_t i) { return std::ranges::find(draw.songs, queue[i].id) == draw.songs.end(); });
    std::vector<QueueEntry> songs;
    for (const auto &song : draw.songs)
        if (std::ranges::any_of(places, [&](std::size_t i) { return queue[i].id == song; }))
            songs.push_back(*find(queue, song));
    for (std::size_t i = 0; i < places.size(); ++i)
        queue[places[i]] = std::move(songs[i]);
    // The ones that were passed move too.
    if (passed)
        places.assign(std::ranges::find(free, places.front()), free.end());
    return places;
}
const MediaItem *mediaOf(const QueueEntry &entry, const std::vector<MediaItem> &media)
{
    if (!entry.mediaId)
        return nullptr;
    const auto found = std::ranges::find(media, *entry.mediaId, &MediaItem::id);
    return found == media.end() ? nullptr : &*found;
}
} // namespace

bool isBridgeAt(const std::vector<QueueEntry> &queue, const std::vector<MediaItem> &media, std::size_t index)
{
    if (media.empty() || index == 0 || index + 1 >= queue.size())
        return false;
    const auto *from = mediaOf(queue[index - 1], media);
    const auto *mid = mediaOf(queue[index], media);
    const auto *to = mediaOf(queue[index + 1], media);
    return from && mid && to && goesOn(*from, *mid) && goesOn(*mid, *to);
}

BridgeBlock bridgeBlock(const std::vector<QueueEntry> &queue, const std::vector<MediaItem> &media, std::size_t index)
{
    if (media.empty() || index >= queue.size())
        return {index, index};
    std::size_t first = index, last = index;
    if (isBridgeAt(queue, media, index))
    {
        first = index - 1;
        last = index + 1;
    }
    while (first >= 2 && isBridgeAt(queue, media, first - 1))
        first -= 2;
    while (last + 2 < queue.size() && isBridgeAt(queue, media, last + 1))
        last += 2;
    return {first, last};
}

// The file of the project has an id for a name, so that one comes last.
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

const std::string *Held::whyNot(const Id &song) const
{
    const auto found = std::ranges::find(songs, song, &Song::id);
    return found == songs.end() ? nullptr : &found->why;
}

std::vector<Id> hiddenEntries(const std::vector<QueueEntry> &queue, const Held &held)
{
    const auto end = held.songs.begin() + std::ptrdiff_t(held.over);
    std::vector<Id> hidden;
    for (const auto &entry : queue)
        if (entry.replacesEntryId &&
            std::ranges::find(held.songs.begin(), end, *entry.replacesEntryId, &Held::Song::id) != end)
            hidden.push_back(*entry.replacesEntryId);
    return hidden;
}

std::size_t songsToCome(const std::vector<QueueEntry> &queue, const Held &held)
{
    const auto end = held.songs.begin() + std::ptrdiff_t(held.started);
    return std::size_t(std::ranges::count_if(queue, [&](const QueueEntry &entry) {
        return std::ranges::find(held.songs.begin(), end, entry.id, &Held::Song::id) == end;
    }));
}

std::optional<std::string> whyFull(const std::vector<QueueEntry> &queue, const Held &held)
{
    if (songsToCome(queue, held) < kMaxQueued)
        return std::nullopt;
    return "Por enquanto, a fila aceita até " + std::to_string(kMaxQueued) + " músicas.";
}

QueueEdit putSong(const ProjectSnapshot &project, const Held &held, const Id &mediaId, const std::optional<Id> &after)
{
    const auto media = std::ranges::find(project.media, mediaId, &MediaItem::id);
    if (media == project.media.end())
        return CommandError{ErrorCode::NotFound, kNotInProject};
    return putEntry(project, held, {generateId(), fileNameOf(project, *media), false, mediaId}, after);
}

QueueEdit putBack(const ProjectSnapshot &project, const Held &held, const Id &song, const std::optional<Id> &after)
{
    const auto old = find(project.queue, song);
    if (old == project.queue.end())
        return notInQueue();
    const auto end = held.songs.begin() + std::ptrdiff_t(held.over);
    if (!old->mediaId || std::ranges::find(held.songs.begin(), end, song, &Held::Song::id) == end)
        return CommandError{ErrorCode::InvalidTarget, kNotOverYet};
    if (std::ranges::find(project.queue, song, &QueueEntry::replacesEntryId) != project.queue.end())
        return CommandError{ErrorCode::InvalidTarget, kAlreadyBack};
    QueueEntry entry{generateId(), old->fileName, false, old->mediaId};
    entry.replacesEntryId = song;
    auto edit = putEntry(project, held, entry, after);
    // It already is in the place that the person chose, which still has to become theirs.
    if (auto *commands = std::get_if<std::vector<Command>>(&edit);
        commands && after && !std::holds_alternative<MoveInQueueCommand>(commands->back()))
        commands->push_back(MoveInQueueCommand{entry.id, project.queue.back().id});
    return edit;
}

QueueEdit moveSong(const std::vector<QueueEntry> &queue, const Held &held, const Id &song,
                   const std::optional<Id> &after, const std::vector<MediaItem> &media)
{
    if (auto error = cannotChange(queue, held, song))
        return *std::move(error);
    if (after && find(queue, *after) == queue.end())
        return notInQueue();
    const auto from = find(queue, song);
    const auto block = bridgeBlock(queue, media, std::size_t(from - queue.begin()));
    if (block.isBlock())
        for (std::size_t i = block.first; i <= block.last; ++i)
            if (const auto *why = held.whyNot(queue[i].id))
                return CommandError{ErrorCode::InvalidTarget, *why};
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
    const auto to = before ? find(queue, *before) + 1 : queue.begin();
    const auto blockBegin = queue.begin() + std::ptrdiff_t(block.first);
    const auto blockEnd = queue.begin() + std::ptrdiff_t(block.last) + 1;
    // It is already there.
    if (to >= blockBegin && to <= blockEnd)
        return std::vector<Command>{};
    if (before)
    {
        const auto afterIndex = std::size_t(find(queue, *before) - queue.begin());
        const auto targetBlock = bridgeBlock(queue, media, afterIndex);
        if (targetBlock.isBlock() && afterIndex < targetBlock.last)
            return CommandError{ErrorCode::InvalidTarget, kSplitsMashup};
    }
    if (to < fixed)
        return CommandError{ErrorCode::InvalidTarget, kChangeIsNear};
    std::vector<Command> commands;
    auto prev = before;
    for (std::size_t i = block.first; i <= block.last; ++i)
    {
        commands.push_back(MoveInQueueCommand{queue[i].id, prev});
        prev = queue[i].id;
    }
    return commands;
}

QueueEdit removeSong(const std::vector<QueueEntry> &queue, const Held &held, const Id &song,
                     const std::vector<MediaItem> &media)
{
    if (auto error = cannotChange(queue, held, song))
        return *std::move(error);
    const auto index = std::size_t(find(queue, song) - queue.begin());
    const auto block = bridgeBlock(queue, media, index);
    if (block.isBlock() && !isBridgeAt(queue, media, index))
        return CommandError{ErrorCode::InvalidTarget, kInMashup};
    return std::vector<Command>{RemoveFromQueueCommand{song}};
}

std::vector<Command> switchShuffle(const ProjectSnapshot &project, const Held &held, bool on, std::uint64_t seed)
{
    if (project.queueShuffle == on)
        return {};
    std::vector<Command> commands{SetQueueShuffleCommand{on}};
    if (on)
        addDraw(commands, shuffleOrder(withUndrawnFixed(project.queue, held), heldFront(project.queue, held), seed),
                drawnPlaces(project.queue, held));
    return commands;
}

QueueEdit inDrawnPlace(const ProjectSnapshot &project, const Held &held, QueueEdit edit, std::uint64_t seed)
{
    auto *commands = std::get_if<std::vector<Command>>(&edit);
    if (!commands || !project.queueShuffle)
        return edit;
    const auto &added = std::get<AddToQueueCommand>(commands->front());
    const auto &link = std::get<LinkQueueEntryCommand>(commands->at(1));
    const QueueEntry entry{added.id, added.fileName, false, link.mediaId};
    auto places = drawnPlaces(project.queue, held);
    places.push_back(project.queue.size());
    const auto queue =
        insertShuffled(withUndrawnFixed(project.queue, held), heldFront(project.queue, held), entry, seed);
    // The free songs before it stay where they are, and the ones after it make room.
    const auto place = std::size_t(find(queue, entry.id) - queue.begin());
    std::erase_if(places, [&](std::size_t other) { return other < place; });
    addDraw(*commands, queue, places);
    return edit;
}

const QueueEntry *pairedChoice(const std::vector<QueueEntry> &queue, const Id &song)
{
    const auto entry = find(queue, song);
    const bool isPaired = entry != queue.end() && entry != queue.begin() && entry->chosenTransition &&
                          entry->chosenTransition->previousEntryId == std::prev(entry)->id;
    return isPaired ? &*entry : nullptr;
}

DraftFit refit(const std::vector<Command> &commands, const ProjectSnapshot &current, const Held &held,
               std::vector<QueueEntry> *leadsTo)
{
    DraftFit fit;
    std::optional<Id> last;
    for (const auto &song : held.songs)
    {
        fit.held.push_back(song.id);
        if (find(current.queue, song.id) != current.queue.end())
            last = song.id;
    }
    // The songs that go right after the last held one, in their order, each with the place of what it was asked to
    // follow: 0 for the start of the queue, and then the held songs. Without this, the one asked last would pass the
    // others.
    struct Pulled
    {
        Id song;
        std::size_t place;
    };
    std::vector<Pulled> pulled;
    // The held songs that the request moves or takes out. Known from the start, because a choice may come before that.
    std::vector<Id> asked;
    for (const auto &command : commands)
    {
        const auto *move = std::get_if<MoveInQueueCommand>(&command);
        const auto *removal = std::get_if<RemoveFromQueueCommand>(&command);
        if (((move && move->fixed) || removal) && held.whyNot(move ? move->entryId : removal->entryId))
            asked.push_back(move ? move->entryId : removal->entryId);
    }
    // The songs that the request takes out and that already left. One that the request itself put in the queue is not
    // there yet, so it does not count.
    std::vector<Id> gone;
    for (const auto &command : commands)
        if (const auto *removal = std::get_if<RemoveFromQueueCommand>(&command);
            removal && find(current.queue, removal->entryId) == current.queue.end() &&
            std::ranges::none_of(commands, [&](const Command &other) {
                const auto *addition = std::get_if<AddToQueueCommand>(&other);
                return addition && addition->id == removal->entryId;
            }))
            gone.push_back(removal->entryId);
    auto queue = current.queue;
    // The queue if the playback held nothing. Two songs that are together only here were separated by the playback, and
    // not by the person. Only a choice needs this comparison. Otherwise it would also run every draw twice.
    const bool hasChoice = std::ranges::any_of(
        commands, [](const Command &command) { return std::holds_alternative<SetChosenTransitionCommand>(command); });
    auto wished = hasChoice ? current.queue : std::vector<QueueEntry>{};
    // The transitions that the request chose, as it asked for them and as they enter.
    struct Choice
    {
        ChosenTransition asked;
        std::optional<ChosenTransition> entered;
    };
    std::vector<std::pair<Id, Choice>> choices;
    bool isOn = current.queueShuffle, isDrawing = true;
    Draw drawn;
    const auto enter = [&](Command command) {
        follow(queue, command);
        fit.commands.push_back(std::move(command));
    };
    const auto enterDrawn = [&] {
        if (drawn.songs.empty())
            return;
        if (hasChoice)
            enterDraw(wished, {}, drawn, current.queue);
        const auto places = enterDraw(queue, held, std::exchange(drawn, {}), current.queue);
        addDraw(fit.commands, queue, places);
    };
    // The same transition, for the song that the playback left before this one.
    const auto paired = [&](const Id &song, ChosenTransition choice) {
        if (songBefore(wished, song) == choice.previousEntryId)
            choice.previousEntryId = songBefore(queue, song).value_or(choice.previousEntryId);
        return choice;
    };
    for (auto command : commands)
    {
        auto *move = std::get_if<MoveInQueueCommand>(&command);
        if (move && !move->fixed)
        {
            if (isDrawing && drawn.songs.empty())
                drawn.after = move->afterId;
            if (isDrawing)
                drawn.songs.push_back(move->entryId);
            continue;
        }
        enterDrawn();
        if (const auto *mode = std::get_if<SetQueueShuffleCommand>(&command))
        {
            // The person may have done the same, and then the order that they hear stays.
            isDrawing = std::exchange(isOn, mode->enabled) != mode->enabled;
            if (!isDrawing)
                continue;
        }
        if (auto *choice = std::get_if<SetChosenTransitionCommand>(&command))
        {
            if (std::ranges::find(asked, choice->entryId) != asked.end())
                continue;
            // Also when the request takes its choice back, which must not come again at the end.
            std::erase_if(choices, [&](const auto &other) { return other.first == choice->entryId; });
            if (const auto wanted = choice->chosenTransition)
            {
                choice->chosenTransition = paired(choice->entryId, *wanted);
                choices.push_back({choice->entryId, {*wanted, choice->chosenTransition}});
            }
        }
        if (hasChoice)
            follow(wished, command);
        const auto *removal = std::get_if<RemoveFromQueueCommand>(&command);
        if (move || removal)
        {
            const auto &song = move ? move->entryId : removal->entryId;
            if (held.whyNot(song))
                continue;
            // Where it was before it left does not matter. Another song that was put after it still conflicts.
            if (std::ranges::find(gone, song) != gone.end())
                continue;
            std::erase_if(pulled, [&](const Pulled &other) { return other.song == song; });
            // The project forgets a choice whose first song leaves.
            if (removal)
                for (auto &[other, choice] : choices)
                    if (choice.entered && choice.entered->previousEntryId == song)
                        choice.entered.reset();
        }
        if (move && last)
        {
            // The held songs come first in the queue, so only these places are before the last one.
            if (!move->afterId || held.whyNot(*move->afterId))
            {
                const auto place =
                    move->afterId ? std::size_t(std::ranges::find(fit.held, *move->afterId) - fit.held.begin()) + 1 : 0;
                // Two songs asked after the same one: the later request is the closest to it, as in the draft.
                const auto to = std::ranges::find_if(pulled, [&](const Pulled &other) { return other.place >= place; });
                move->afterId = to == pulled.begin() ? last : std::prev(to)->song;
                pulled.insert(to, Pulled{move->entryId, place});
            }
            else if (const auto before = std::ranges::find(pulled, *move->afterId, &Pulled::song);
                     before != pulled.end())
                pulled.insert(before + 1, Pulled{move->entryId, before->place});
        }
        enter(std::move(command));
    }
    enterDrawn();
    // What the request did after a choice may have put a song that the playback pulled between the two.
    for (const auto &[song, choice] : choices)
        if (songBefore(wished, song) == choice.asked.previousEntryId && find(queue, song) != queue.end())
            if (const auto now = paired(song, choice.asked); now != choice.entered)
                fit.commands.push_back(SetChosenTransitionCommand{song, now});
    std::ranges::copy_if(fit.held, std::back_inserter(fit.started),
                         [&](const Id &song) { return std::ranges::find(asked, song) != asked.end(); });
    if (leadsTo)
        *leadsTo = std::move(queue);
    return fit;
}

std::vector<QueueEntry> queueAfterHistory(const std::vector<QueueEntry> &history, const std::vector<QueueEntry> &shown,
                                          const std::vector<Id> &settled, const WentAhead &wentAhead, bool isDrawn,
                                          bool shuffleChanged)
{
    std::vector<QueueEntry> queue;
    // Loose songs only cross a fixed one without a real move of the fixed song when shuffle was toggled or a song
    // entered/left under shuffle; if the same songs are in both queues with shuffle unchanged, the fixed song moved.
    const bool ignoreLoose =
        isDrawn &&
        (shuffleChanged || !std::ranges::is_permutation(history, shown, {}, &QueueEntry::id, &QueueEntry::id));
    // A song that was drawn and already started stays here too, and only the rest goes back.
    for (const auto &id : settled)
        if (const auto then = find(history, id), now = find(shown, id);
            then != history.end() && now != shown.end() &&
            !isMoved(*then, history, *now, shown, wentAhead, ignoreLoose))
            queue.push_back(*then);
    const auto front = queue.size();
    const auto stays = queue;
    const auto isPlaced = [&](const QueueEntry &then) {
        const auto now = find(shown, then.id);
        return isDrawn || now == shown.end() || now->fixed || then.fixed;
    };
    for (const auto &now : shown)
        if (const auto then = find(history, now.id);
            then != history.end() && find(stays, now.id) == stays.end() && !isPlaced(*then))
            queue.push_back(*then);
    // In the order of the history, so each one already has before it all that it will have.
    auto free = front;
    for (std::size_t i = 0; i < history.size(); ++i)
        if (find(stays, history[i].id) == stays.end() && isPlaced(history[i]))
        {
            const auto place = std::min(std::max(i, free), queue.size());
            queue.insert(queue.begin() + std::ptrdiff_t(place), history[i]);
            free = place + 1;
        }
    return queue;
}
} // namespace deejai::room
