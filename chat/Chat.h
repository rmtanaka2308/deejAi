#pragma once

#include "AiRequest.h"
#include "ChatControl.h"

#include <chrono>

namespace deejai::chat
{
// Acceptance boundary for RF-12. No request is implemented yet.
class Chat final : public Control
{
  public:
    using Clock = std::function<std::chrono::steady_clock::time_point()>;

    explicit Chat(Clock)
    {
    }
    void attach(AiRequest::Services, CommandBus &, const Transport &)
    {
    }
    void detach()
    {
    }
    void agentSaid(const agent::Event &)
    {
    }
    void tick()
    {
    }

    State state() const override
    {
        return {};
    }
    std::optional<CommandError> chooseAgent(Agent) override
    {
        return unavailable();
    }
    void checkAgents() override
    {
    }
    void setAskFirst(bool) override
    {
    }
    std::optional<CommandError> send(const std::vector<Piece> &) override
    {
        return unavailable();
    }
    std::optional<CommandError> sendAgain(const Id &) override
    {
        return unavailable();
    }
    std::optional<CommandError> applyRest(const Id &) override
    {
        return unavailable();
    }
    std::optional<CommandError> stop(const Id &) override
    {
        return unavailable();
    }
    std::optional<CommandError> accept(const Id &) override
    {
        return unavailable();
    }
    std::optional<CommandError> decline(const Id &) override
    {
        return unavailable();
    }
    std::optional<CommandError> undo(const Id &) override
    {
        return unavailable();
    }
    void newConversation() override
    {
    }

  private:
    static CommandError unavailable()
    {
        return {ErrorCode::InternalError, "O chat ainda não foi implementado."};
    }
};
} // namespace deejai::chat
