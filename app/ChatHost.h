#pragma once

#include "AgentLink.h"
#include "Chat.h"
#include "CommandBridge.h"
#include "Room.h"
#include "Server.h"

#include <functional>
#include <memory>

namespace deejai
{
// Joins the chat with the AI to the open project and to the page (RF-09, RF-12, ADR 0012). The chat, the agent and
// what the person chose stay from one project to the next. The draft and the server with the tools are of one project
// only, so that a late call never reaches the next one.
//
// Message thread only. No window, so its tests do not open one.
class ChatHost
{
  public:
    struct Options
    {
        std::unique_ptr<agent::AgentLink> agent;
        chat::Chat::Clock clock;
        chat::Preferences preferences{};
        chat::Chat::SavePreferences save{};
        // As mcp::Server::Options::post.
        std::function<void(std::function<void()>)> post;
        // A page that is hidden hears nothing, and gets all that it missed at the first tick() after it shows again.
        std::function<bool()> pageListens;
        std::function<void(const PageEvent &)> publish;
        // Starts the server with the tools. Only the tests change it.
        std::function<std::unique_ptr<mcp::Server>(mcp::Server::Options)> serve = mcp::Server::start;
    };
    // All of it must stay alive until close().
    struct Project
    {
        CommandBus &bus;
        room::Room &room;
        const Transport &transport;
        const SongAnalyses &analyses;
    };

    // `services` must outlive this. Its `chat` is there only while a project is open.
    ChatHost(BridgeServices &services, Options options);
    // Closes the project first.
    ~ChatHost();
    ChatHost(const ChatHost &) = delete;
    ChatHost &operator=(const ChatHost &) = delete;

    // Closes the one before. Without a server for the tools, the chat only tells that it did not open, and the rest of
    // the app works.
    void open(const Project &project);
    // Call it before anything of the project goes away. What the AI was doing is dropped, and its conversation ends.
    void close();
    // Call it ten times per second. The only one that publishes, so the page never hears more often than that, nor from
    // inside a request.
    void tick();

  private:
    struct Tools;

    BridgeServices &services_;
    Options options_;
    chat::Chat chat_;
    // Only calls the chat while it exists, so it goes first.
    std::unique_ptr<agent::AgentLink> agent_;
    std::unique_ptr<Tools> tools_;
};
} // namespace deejai
