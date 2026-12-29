#pragma once

#include "AgentLink.h"
#include "BridgeProcess.h"

#include <memory>
#include <string>
#include <vector>

namespace deejai::agent
{
// How long each request may take, from when it goes to the bridge. Opening the bridge has its own limits.
// None was measured yet.
struct AgentLinkTimeouts
{
    int statusMs = 20000;
    // Longer than the limit of the bridge itself, which then says that there is no list.
    int modelsMs = 30000;
    int startMs = 30000;
    // Only for the agent to accept the text. Longer than MODEL_SWITCH_TIMEOUT_MS of bridge/models.ts, because the model
    // may change first.
    int promptMs = 40000;
    int interruptMs = 10000;
    // After this the bridge itself is ended, and the agent with it.
    int stopMs = 5000;
};

struct BridgeAgentLinkConfig
{
    BridgeProcessConfig bridge;
    AgentLinkTimeouts timeouts{};
    // Only for tests: the program to run in place of the agent of the person, and what goes before its arguments.
    std::string agentCommand{};
    std::vector<std::string> agentArguments{};
};

// Talks to the agents through the bridge. Opens it at the first status() or start(), and again at the next one after
// it is lost, never by itself. It must not be destroyed inside one of its callbacks.
class BridgeAgentLink final : public AgentLink
{
  public:
    explicit BridgeAgentLink(BridgeAgentLinkConfig config);
    ~BridgeAgentLink() override;

    void onEvent(EventCallback callback) override;
    void status(AgentKind kind, StatusDone done) override;
    void status(AgentKind kind, const std::string &configDir, StatusDone done) override;
    void models(AgentKind kind, ModelsDone done) override;
    void models(AgentKind kind, const std::string &configDir, ModelsDone done) override;
    void start(AgentKind kind, const McpTarget &target, Done done) override;
    void start(AgentKind kind, const std::string &configDir, const McpTarget &target, Done done) override;
    void prompt(const std::string &text, const ModelChoice &choice, Done done) override;
    void interrupt(Done done) override;
    void stop(Done done) override;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai::agent
