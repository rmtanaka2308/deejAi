#pragma once

#include "Json.h"

#include <chrono>
#include <cstddef>
#include <functional>
#include <memory>
#include <string>
#include <vector>

// The local MCP server: how the agent of the person reaches the app, and only through the tools that it is given
// (RF-10, RNF-06). The bridge hands its address and token to the agent.
namespace deejai::mcp
{
struct ToolResult
{
    // For the agent to read.
    std::string text;
    bool isError = false;
};

struct Tool
{
    std::string name, description;
    // The JSON Schema of an object, in the words that contract/Validation.cpp knows. The agent reads it, and a call
    // that does not follow it never reaches `run`.
    wire::Json input;
    // On the message thread. What it throws becomes an error without details.
    std::function<ToolResult(const wire::Json &arguments)> run;
};

// Speaks MCP over HTTP, with one plain JSON answer for each POST. Listens as long as it exists, only on 127.0.0.1, and
// answers only to whoever has the token. It never logs anything.
//
// Create, use and destroy it on the message thread. The network has threads of its own, never the audio one.
class Server
{
  public:
    struct Options
    {
        std::vector<Tool> tools;
        // Must run the function later on the message thread, and return without waiting for it. Called from any thread.
        // What it still holds when the server goes does nothing.
        std::function<void(std::function<void()>)> post;
        // How long a call waits for the message thread. After that it is refused and never runs.
        std::chrono::milliseconds toolWait{5000};
        // How long a connection has to send all of its request, and then to take the answer.
        std::chrono::milliseconds transfer{5000};
        std::size_t maxBody = 1024 * 1024;
    };

    // Nothing if the system does not let it listen.
    static std::unique_ptr<Server> start(Options options);
    // Ends soon, whatever is going on. A call that is still waiting never runs.
    ~Server();
    Server(const Server &) = delete;
    Server &operator=(const Server &) = delete;

    const std::string &url() const;
    // Another one for each server. Hand it to the bridge, never to a log or a command line.
    const std::string &token() const;

    // The tools only run for a request of the person. Opening one ends the one before it, and a call that came during a
    // request never runs in another.
    void openRequest();
    void closeRequest();

  private:
    struct Impl;
    explicit Server(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai::mcp
