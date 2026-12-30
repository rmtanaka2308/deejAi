#pragma once

#include "Commands.h"
#include "DraftConflicts.h"
#include "ProjectModel.h"
#include "RoomControl.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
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

inline constexpr auto kChangeIsNear = "A troca para esta música já vai começar.";
inline constexpr auto kAlreadyPlayed = "Esta música já começou a tocar.";
inline constexpr auto kNotOverYet = "Só dá para colocar de novo na fila uma música que já terminou de tocar.";
inline constexpr auto kAlreadyBack = "Esta música já voltou para a fila.";
inline constexpr auto kNotInQueue = "Esta música não está mais na fila.";
inline constexpr auto kNotInProject = "Esta música não está no projeto.";
inline constexpr auto kSplitsMashup =
    "Não dá para colocar uma música no meio de um mashup. Tire o mashup no × primeiro.";
inline constexpr auto kInMashup = "Esta música faz parte de um mashup. Tire o mashup no × primeiro.";
inline constexpr auto kPlayInMashup =
    "Esta música faz parte de um mashup. Toque a primeira música do mashup ou tire o mashup no ×.";

// Contiguous range [first, last] of entries joined by active bridge mashups containing `index`.
struct BridgeBlock
{
    std::size_t first = 0;
    std::size_t last = 0;
    bool isBlock() const
    {
        return first < last;
    }
};
bool isBridgeAt(const std::vector<QueueEntry> &queue, const std::vector<MediaItem> &media, std::size_t index);
BridgeBlock bridgeBlock(const std::vector<QueueEntry> &queue, const std::vector<MediaItem> &media, std::size_t index);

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
    // How many of these are no longer heard. During a change, the one that leaves still is.
    std::size_t over = 0;
    // Others that a draw leaves in their place, although the person and the AI may move them: the next one, close to
    // its change, and the two of the open editor.
    std::vector<Id> undrawn{};

    // Null for a song that may change.
    const std::string *whyNot(const Id &song) const;
};
// The entries that already played and that the list of these no longer shows, because they went back to the queue as
// new ones (ADR 0014). One that is heard again, or that will be, shows like any other.
std::vector<Id> hiddenEntries(const std::vector<QueueEntry> &queue, const Held &held);
// How many songs of the queue did not start yet.
std::size_t songsToCome(const std::vector<QueueEntry> &queue, const Held &held);
// Why no other song fits in the queue, or null.
std::optional<std::string> whyFull(const std::vector<QueueEntry> &queue, const Held &held);

// The name of the file that the person chose, without any folder. It is only in the queue, so for a song that left it
// this is the closest that the project still knows.
std::string fileNameOf(const ProjectSnapshot &project, const MediaItem &media);

// The commands that do it, which are none when the song already is there, or why it cannot be done.
using QueueEdit = std::variant<std::vector<Command>, CommandError>;

// A song that the project already has, right after another one or at the end.
QueueEdit putSong(const ProjectSnapshot &project, const Held &held, const Id &mediaId,
                  const std::optional<Id> &after = std::nullopt);
// A song that is over goes back to the queue as a new entry, which replaces the old one (ADR 0014). Right after another
// one, and then the place is of the person, or at the end.
QueueEdit putBack(const ProjectSnapshot &project, const Held &held, const Id &song,
                  const std::optional<Id> &after = std::nullopt);
// Without `after`, or with one that already played, the song becomes the next one. When `media` is given, songs joined
// by an active bridge mashup move as a single block and nothing can enter in the middle of a block.
QueueEdit moveSong(const std::vector<QueueEntry> &queue, const Held &held, const Id &song,
                   const std::optional<Id> &after, const std::vector<MediaItem> &media = {});
// Only out of the queue. The Sala takes it out of the mix when this enters the project, so a clip that it moved in the
// meantime is no conflict with the request. When `media` is given, a song joined by an active bridge mashup cannot be
// removed directly; only removing the bridge itself unlinks them.
QueueEdit removeSong(const std::vector<QueueEntry> &queue, const Held &held, const Id &song,
                     const std::vector<MediaItem> &media = {});
// Turns shuffle on or off (RF-31). On, it draws a place for each song that is free, by the rules of ShuffleOrder.h: one
// move for each of them, not fixed and in the order of the queue, which is how refit() knows the order. Off, the queue
// stays, and the app orders it later. No commands when it already is so.
std::vector<Command> switchShuffle(const ProjectSnapshot &project, const Held &held, bool on, std::uint64_t seed);
// With shuffle on, `edit` of putSong() or putBack() without `after` takes a drawn place instead of the end, by the
// rules of ShuffleOrder.h. The song and the ones that make room for it move as in switchShuffle(), so none becomes
// fixed.
QueueEdit inDrawnPlace(const ProjectSnapshot &project, const Held &held, QueueEdit edit, std::uint64_t seed);
// The entry, when the transition chosen into it is for the song that is right before it now. Null when there is none,
// or when the two are apart and it only waits (ADR 0013).
const QueueEntry *pairedChoice(const std::vector<QueueEntry> &queue, const Id &song);

// How a song will enter.
struct PlannedTransition
{
    ShownTransition transition{};
    // The entry right before it.
    Id from{};
    // By the person or the AI. A choice that does not fit is not what plays.
    bool chosen = false;
};
// By the id of the entry that comes in.
using PlannedTransitions = std::map<Id, PlannedTransition>;

// For DraftSession::Fit: a request that only has commands of QueueEdits, adjusted to the queue of now (ADR 0012). A
// song that would enter before the last one of `held` goes right after it, and several of them keep the order that they
// had in the draft. Taking out a song that already left is nothing to do. What the request does to a song of `held`
// stays out, and the answer says which songs these are. A chosen transition goes to the song that this leaves before
// its own, but stays as it was when the person separated the two, which is a conflict. The songs that were drawn take
// the places that are free now, in the order of the draw. The ones that started, that left or that the person moved are
// no longer among them. `leadsTo` gets the songs of the queue that the answer leads to, in their order, without the
// choices that it makes.
DraftFit refit(const std::vector<Command> &commands, const ProjectSnapshot &current, const Held &held,
               std::vector<QueueEntry> *leadsTo = nullptr);

// Whether `ahead` went ahead of `late` because its turn came before the other one was read.
using WentAhead = std::function<bool(const Id &late, const Id &ahead)>;
// The queue after an undo or a redo that leads from `shown` to `history`. Only what the person did goes back: a song
// that comes back, one that they put in its place and one that is no longer theirs go to their place in `history`,
// which is how many songs come before it. The others stay in the order of `shown`. Nothing enters before the `settled`
// songs, unless the history moves one of these. With `isDrawn`, shuffle is on before or after the step, so the app did
// not choose the order: the others go back to the one of `history`.
std::vector<QueueEntry> queueAfterHistory(const std::vector<QueueEntry> &history, const std::vector<QueueEntry> &shown,
                                          const std::vector<Id> &settled, const WentAhead &wentAhead,
                                          bool isDrawn = false, bool shuffleChanged = false);
} // namespace deejai::room
