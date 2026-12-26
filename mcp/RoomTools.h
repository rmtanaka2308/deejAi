#pragma once

#include "DraftSession.h"
#include "Room.h"
#include "Server.h"
#include "SongAnalyses.h"

#include <memory>
#include <optional>
#include <string>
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
    };
    explicit RoomTools(Services services);
    ~RoomTools();
    RoomTools(const RoomTools &) = delete;
    RoomTools &operator=(const RoomTools &) = delete;

    // For Server::Options. They answer with JSON, and with words for the person when `isError`.
    std::vector<Tool> tools();

    // From now on the tools act on this request of the DraftSession. What another one left to do is forgotten.
    void begin(const Id &request);
    // For the answer of DraftSession::apply. After Applied and NothingChanged, does what the AI asked to happen at
    // once, in the order in which it asked. The first one that cannot happen ends it, and is what comes back. After
    // Conflict and Refused the request is still open, so nothing happens and nothing is forgotten.
    std::optional<CommandError> end(DraftSession::Outcome outcome);

    // What the open request left to happen at once, in words for the person and in the order of the AI. Empty after
    // it happened, and after the request was discarded and end() was told Gone.
    std::vector<std::string> pending() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai::mcp
