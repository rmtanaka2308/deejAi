#include "ChatHost.h"

#include "DraftSession.h"
#include "QueueEdits.h"
#include "RoomTools.h"
#include "Server.h"

#include <iostream>
#include <utility>

namespace deejai
{
// What the agent reaches of one project. The order matters: the server goes first, so that no call finds the rest gone.
struct ChatHost::Tools
{
    DraftSession drafts;
    mcp::RoomTools room;
    std::unique_ptr<mcp::Server> server;

    Tools(const Project &project, std::function<void(std::function<void()>)> post)
        : drafts(
              project.bus,
              [&sala = project.room](const auto &commands, const auto &after) {
                  return sala.assemble(commands, after);
              },
              [&sala = project.room](const auto &commands, const auto &now) {
                  return room::refit(commands, now, sala.held());
              }),
          room({drafts, project.room, project.analyses}),
          server(mcp::Server::start({.tools = room.tools(), .post = std::move(post)}))
    {
    }
};

ChatHost::ChatHost(BridgeServices &services, Options options)
    : services_(services), options_(std::move(options)), chat_(options_.clock, options_.preferences, options_.save),
      agent_(std::move(options_.agent))
{
    agent_->onEvent([this](const agent::Event &event) { chat_.agentSaid(event); });
}
ChatHost::~ChatHost()
{
    close();
}

void ChatHost::open(const Project &project)
{
    close();
    auto tools = std::make_unique<Tools>(project, options_.post);
    if (!tools->server)
    {
        std::cerr << "The chat is unavailable: the server of its tools did not start" << std::endl;
        return;
    }
    tools_ = std::move(tools);
    auto &server = *tools_->server;
    chat_.attach({tools_->drafts, tools_->room, project.room, *agent_, [&server] { server.openRequest(); },
                  [&server] { server.closeRequest(); }},
                 project.bus, project.transport, {server.url(), server.token()});
    services_.chat = &chat_;
}

void ChatHost::close()
{
    services_.chat = nullptr;
    chat_.detach();
    tools_.reset();
}

void ChatHost::tick()
{
    if (!tools_)
        return;
    chat_.tick();
    if (!options_.pageListens())
        return;
    if (const auto event = encodeChat(services_))
        options_.publish(*event);
}
} // namespace deejai
