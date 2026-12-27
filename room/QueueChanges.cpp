#include "QueueChanges.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <optional>
#include <utility>
#include <variant>

namespace deejai::room
{
namespace
{
// The songs that did not start yet, which are the ones that the screen numbers.
std::vector<QueueEntry> toCome(const ProjectSnapshot &project, const Held &held)
{
    const auto end = held.songs.begin() + std::ptrdiff_t(held.started);
    auto queue = project.queue;
    std::erase_if(queue, [&](const QueueEntry &entry) {
        return std::ranges::find(held.songs.begin(), end, entry.id, &Held::Song::id) != end;
    });
    return queue;
}

// The song that a command of QueueEdits moves, takes out or adds. Null for the ones that only link its file
// or take a drawn place.
const Id *songOf(const Command &command)
{
    if (const auto *added = std::get_if<AddToQueueCommand>(&command))
        return &added->id;
    if (const auto *moved = std::get_if<MoveInQueueCommand>(&command); moved && moved->fixed)
        return &moved->entryId;
    if (const auto *removed = std::get_if<RemoveFromQueueCommand>(&command))
        return &removed->entryId;
    return nullptr;
}

// With the names of the editor (ui/room/texts.ts).
std::string textOf(const ChosenTransition &choice)
{
    static const std::map<TransitionType, std::string> names{{TransitionType::Cut, "corte seco"},
                                                             {TransitionType::Fade, "subida"},
                                                             {TransitionType::Crossfade, "troca suave"},
                                                             {TransitionType::BassSwap, "troca de graves"}};
    const auto &name = names.at(choice.type);
    return choice.type == TransitionType::Cut ? name
                                              : name + ", " + std::to_string(std::lround(choice.beats)) + " batidas";
}

// Whether the choice into this song is what already played between the same two songs.
bool isOnlyKept(const std::vector<QueueEntry> &before, const std::vector<QueueEntry> &after, const Id &song,
                const PlannedTransitions &playing)
{
    const auto *entry = pairedChoice(after, song);
    const auto was = std::ranges::find(before, song, &QueueEntry::id);
    const auto there = playing.find(song);
    if (!entry || was == before.begin() || was == before.end() || there == playing.end())
        return false;
    const auto &choice = *entry->chosenTransition;
    const auto &[transition, from, chosen] = there->second;
    return std::prev(was)->id == choice.previousEntryId && from == choice.previousEntryId &&
           transition.type == choice.type && quantizeDouble(transition.beats) == quantizeDouble(choice.beats);
}

std::string nameOf(const ProjectSnapshot &project, const QueueEntry &entry)
{
    const auto media =
        std::ranges::find_if(project.media, [&](const MediaItem &item) { return item.id == entry.mediaId; });
    return shownName(media == project.media.end() ? nullptr : &*media, entry.fileName);
}
} // namespace

std::string shownName(const MediaItem *media, const std::string &fileName)
{
    if (media && !media->title.empty())
        return media->title;
    const auto dot = fileName.rfind('.');
    return dot == 0 ? fileName : fileName.substr(0, dot);
}

std::vector<chat::Change> queueChanges(const ProjectSnapshot &before, const ProjectSnapshot &after,
                                       const std::vector<Command> &commands, const Held &held,
                                       const PlannedTransitions &playing)
{
    const auto was = toCome(before, held), is = toCome(after, held);
    const auto placeIn = [](const std::vector<QueueEntry> &queue, const QueueEntry *entry) {
        return std::to_string(entry - queue.data() + 1) + "º lugar";
    };
    const auto find = [](const std::vector<QueueEntry> &queue, const Id &song) {
        const auto found = std::ranges::find(queue, song, &QueueEntry::id);
        return found == queue.end() ? nullptr : &*found;
    };
    std::vector<chat::Change> changes;
    std::vector<Id> told, toldChoices;
    bool isModeTold = false;
    for (const auto &command : commands)
    {
        // One line for the mode, and none for each song that it draws.
        if (std::holds_alternative<SetQueueShuffleCommand>(command) && !std::exchange(isModeTold, true))
        {
            const auto name = [](bool on) { return std::string(on ? "ligado" : "desligado"); };
            if (before.queueShuffle != after.queueShuffle)
                changes.push_back({"Aleatório", name(before.queueShuffle), name(after.queueShuffle)});
            // Turned off and on again.
            else if (after.queueShuffle)
                changes.push_back({.what = "A ordem da fila mudou"});
        }
        if (const auto *choice = std::get_if<SetChosenTransitionCommand>(&command);
            choice && std::ranges::find(toldChoices, choice->entryId) == toldChoices.end())
        {
            toldChoices.push_back(choice->entryId);
            const auto *from = find(was, choice->entryId), *to = pairedChoice(after.queue, choice->entryId);
            if (to && (!from || from->chosenTransition != to->chosenTransition))
            {
                const bool isKept = isOnlyKept(before.queue, after.queue, choice->entryId, playing);
                changes.push_back({"Transição para “" + nameOf(after, *to) + (isKept ? "” continua igual: " : "”: ") +
                                   textOf(*to->chosenTransition) + (isKept ? ". A escolha fica guardada." : "")});
            }
        }
        const auto *song = songOf(command);
        if (!song || std::ranges::find(told, *song) != told.end())
            continue;
        told.push_back(*song);
        const auto *from = find(was, *song), *to = find(is, *song);
        if (!from && !to)
            continue;
        chat::Change change{to ? nameOf(after, *to) : nameOf(before, *from), from ? placeIn(was, from) : "nova na fila",
                            to ? placeIn(is, to) : "fora da fila"};
        if (change.before != change.after)
            changes.push_back(std::move(change));
    }
    return changes;
}

std::string whenHeard(const ProjectSnapshot &before, const ProjectSnapshot &after, const Held &held,
                      const PlannedTransitions &playing)
{
    const auto was = toCome(before, held), is = toCome(after, held);
    const auto first = std::ranges::mismatch(was, is, [&](const QueueEntry &a, const QueueEntry &b) {
        return a.id == b.id &&
               (a.chosenTransition == b.chosenTransition || isOnlyKept(before.queue, after.queue, b.id, playing));
    });
    if (first.in1 == was.end() && first.in2 == is.end())
        return {};
    const auto changes = first.in1 - was.begin() + 1;
    return changes == 1 ? "Você vai ouvir na próxima troca."
                        : "Você vai ouvir daqui a " + std::to_string(changes) + " trocas.";
}
} // namespace deejai::room
