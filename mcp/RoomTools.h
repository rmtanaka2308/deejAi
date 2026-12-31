#pragma once

#include "DraftSession.h"
#include "Room.h"
#include "Server.h"
#include "SongAnalyses.h"
#include "StemModelStatus.h"

#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

// What the AI can do in the Sala (RF-10, RF-30): the same as the person, by the same rules (room/QueueEdits.h).
namespace deejai::mcp
{
// The tools read and change only the draft of the request that is open. What happens at once, like playing, waits until
// the request enters the project, because before that the songs may not be there yet.
//
// Message thread only, like Tool::run. It must outlive the server that has its tools.
class RoomTools
{
  public:
    struct Services
    {
        DraftSession &drafts;
        // Says what the playback holds, and does what happens at once.
        room::Room &room;
        const SongAnalyses &analyses;
        // Whether the model that separates the songs of a mashup is on this computer. Without this function, only the
        // Sala says why one cannot start.
        std::function<StemModelStatus()> stemModel = nullptr;
    };
    explicit RoomTools(Services services);
    ~RoomTools();
    RoomTools(const RoomTools &) = delete;
    RoomTools &operator=(const RoomTools &) = delete;

    // For Server::Options. They answer with JSON, and with words for the person when `isError`.
    std::vector<Tool> tools();

    // Guards enforced in code during an automatic DJ round (RF-10, #556).
    struct Restrictions
    {
        bool automatic = false;
        // True while shuffle is enabled: automatic mode keeps the queue order and only adjusts transitions/mashups.
        bool lockOrder = false;
        // Entries whose place cannot be moved (person-fixed, imminent 30 s transition, ready bridge mashups).
        std::set<Id> lockedSongs{};
        // Protected adjacent pairs `to -> from`: neither may move and nothing may be inserted between them.
        std::map<Id, Id> lockedPairs{};
        // Entries whose transition was chosen by the person and cannot be overwritten or replaced by a mashup.
        std::set<Id> lockedTransitions{};
        // Maximum neighbor mashups allowed in one automatic round.
        std::size_t maxMashups = 3;
        // Voice and base of the automatic mashups that already started, however they ended. Never asked for again.
        std::set<std::pair<Id, Id>> triedMashups{};
        // Entries that do not count for the sections: the ones that already played, and the mashups. Filled by
        // countForMashups(), once per round so that the sections do not move while the AI works.
        std::set<Id> outsideSections{};

        void countForMashups(const ProjectSnapshot &project, const room::Held &held);
        // The section of each song that counts. The passages to come are split evenly, in at most `maxMashups`, and
        // each one takes one mashup per round. A short queue still takes as many as fit without sharing a song.
        std::map<Id, std::size_t> mashupSections(const std::vector<QueueEntry> &queue) const;
        // Whether the mashups with these two voices would be too close. False when one of them does not count.
        bool sameMashupSection(const std::vector<QueueEntry> &queue, const Id &firstVoice, const Id &secondVoice) const;
    };

    // From now on the tools act on this request of the DraftSession. What another one left to do is forgotten.
    void begin(const Id &request, Restrictions restrictions);
    // Not a default argument: GCC and Clang reject one that needs the default values of a nested struct.
    void begin(const Id &request)
    {
        begin(request, Restrictions{});
    }
    struct Ending
    {
        // In the words of pending(): what happened, in order, and what could not, for the reason in `error`.
        std::vector<std::string> happened{};
        std::optional<std::string> couldNot{};
        std::optional<CommandError> error{};
        // Playing a song, or the move of the base of a mashup, made an undo step of its own, because the edits of the
        // request had made none.
        bool madeStep = false;
        // Neighbor mashups queued during an automatic round, ordered from earliest-playing to latest-playing.
        std::vector<std::pair<Id, Id>> mashups{};
    };
    // For the answer of DraftSession::apply. After Applied and NothingChanged, does what the AI asked to happen at
    // once, in the order in which it asked. The first one that cannot happen ends it. After Conflict and Refused the
    // request is still open, so nothing happens and nothing is forgotten.
    Ending end(DraftSession::Outcome outcome);

    // What the open request left to happen at once, in words for the person and in the order of the AI. Empty after
    // it happened, and after the request was discarded and end() was told Gone.
    std::vector<std::string> pending() const;
    // The songs of the queue that it plays, for DraftSession::apply().
    std::vector<Id> played() const;
    struct PendingMashup
    {
        Id voice, base;
        std::string text;
    };
    // Neighbor mashup pairs requested during the open automatic round, with their descriptions for the person.
    std::vector<PendingMashup> pendingMashups() const;
    const SongAnalyses &analyses() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai::mcp
