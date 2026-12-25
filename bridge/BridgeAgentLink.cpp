#include "BridgeAgentLink.h"

#include <utility>

namespace deejai::agent
{
// Not written yet: nothing reaches the bridge and nothing calls back.
struct BridgeAgentLink::Impl
{
    BridgeAgentLinkConfig config;
};

BridgeAgentLink::BridgeAgentLink(BridgeAgentLinkConfig config) : impl_(std::make_unique<Impl>(std::move(config)))
{
}

BridgeAgentLink::~BridgeAgentLink() = default;

void BridgeAgentLink::onEvent(EventCallback)
{
}

void BridgeAgentLink::status(AgentKind, StatusDone)
{
}

void BridgeAgentLink::start(AgentKind, const McpTarget &, Done)
{
}

void BridgeAgentLink::prompt(const std::string &, Done)
{
}

void BridgeAgentLink::interrupt(Done)
{
}

void BridgeAgentLink::stop(Done)
{
}
} // namespace deejai::agent
