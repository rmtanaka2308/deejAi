#pragma once

#include "AgentLink.h"
#include "Commands.h"
#include "DraftSession.h"
#include "Room.h"
#include "RoomTools.h"

#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace deejai::chat
{
// Takes one request to the AI at a time from the text to the project (RF-10, RF-12, ADR 0012): waits until the draft
// can open, hands the text to the agent, lets its tools change the draft, and puts the result in the project as one
// undo step. However it ends, the draft is gone and the automatic order of the queue is free again.
//
// Message thread only. What it uses must outlive it. The conversation with the agent counts as open until
// conversationClosed().
// Destroying it drops the request without telling anybody, and nothing that it asked for calls it afterwards.
class AiRequest
{
  public:
    struct Services
    {
        DraftSession &drafts;
        mcp::RoomTools &tools;
        room::Room &room;
        agent::AgentLink &agent;
        // openRequest() and closeRequest() of the mcp::Server that has the tools.
        std::function<void()> openTools, closeTools;
    };
    enum class Phase
    {
        Idle,
        // For the end of a drag, for the conversation to open, or for the agent to finish the answer that was stopped
        // before.
        Waiting,
        // The agent has the text, and its tools work.
        Working,
        // The turn ended, and the draft waits for accept() or stop().
        Proposed,
        // Accepted, waits for the end of a drag.
        Entering,
    };
    struct Ending
    {
        enum class How
        {
            // The project has one more undo step, with the edits and the new place of a song that was asked to play.
            // `error` is there when what had to happen at once did not. The step stays.
            Applied,
            // The same, without a step.
            NothingChanged,
            // `answer` says why, and has the `rest`.
            Conflict,
            // Nothing entered. The reason is in `agentError` when it is of the agent, and in `error` otherwise.
            Failed,
            Stopped,
        };
        How how = How::Failed;
        // Of the draft alone: playing a song may still have made the step when this says NothingChanged.
        DraftSession::Answer answer{};
        std::optional<agent::Error> agentError{};
        std::optional<CommandError> error{};
        // What happened at once, in order, and what could not and ended it, in the words of RoomTools::pending().
        std::vector<std::string> happened{};
        std::optional<std::string> couldNot{};
        // Neighbor mashups queued during an automatic round, ordered from earliest-playing to latest-playing.
        std::vector<std::pair<Id, Id>> mashups{};
    };
    // Both may call this object again, but not destroy it.
    struct Callbacks
    {
        // The turn ended: draft() can be read, and accept() called at once when the person is not asked first.
        std::function<void()> proposed;
        // Exactly once for each start() that worked. Another one may start from here.
        std::function<void(const Ending &)> ended;
    };

    AiRequest(Services services, Callbacks callbacks);
    ~AiRequest();
    AiRequest(const AiRequest &) = delete;
    AiRequest &operator=(const AiRequest &) = delete;

    // `label` names the undo step, and `choice` is for this request only. An error means that nothing happened, as when
    // there already is a request or a stopFailure().
    std::optional<CommandError> start(std::string label, std::string text, agent::ModelChoice choice = {},
                                      mcp::RoomTools::Restrictions restrictions = {});
    // Only while Proposed.
    std::optional<CommandError> accept();
    // Drops the request, unless it already entered the project. False without one.
    bool stop();
    // Call it about ten times per second. It also updates the DraftSession.
    void update();
    // For AgentLink::onEvent. False when the event is not of the request that is working, and then nobody should show
    // it: it came late, from one that was stopped.
    bool agentSaid(const agent::Event &event);

    // Call it when AgentLink::start() worked. Nothing more comes from the conversation before, so a request that waits
    // for it goes on at the next update(), and one that the agent was working on fails.
    void conversationOpened();
    // The conversation ended, or was left. A request that the agent was working on fails, and one that waits goes on
    // only after conversationOpened().
    void conversationClosed();
    // Call it when AgentLink::start() did not work. A request that waits for the conversation fails with this error.
    void conversationNotOpened(const agent::Error &error);

    // Why the agent did not stop a request that was dropped. It may still be working on it, so a request that waited
    // for that fails with this error, and none can start until the turn ends, which may never happen, or until another
    // conversation opens.
    std::optional<agent::Error> stopFailure() const;

    Phase phase() const;
    // What the request would change. Null before it opens and from accept() on.
    const Draft *draft() const;
    // What accept() would lead to now, as DraftSession::rehearse(). Gone unless Proposed.
    DraftSession::Answer rehearse() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai::chat
