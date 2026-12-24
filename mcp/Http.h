#pragma once

#include <juce_core/juce_core.h>

#include <chrono>
#include <cstddef>
#include <functional>
#include <map>
#include <optional>
#include <string>

// The little of HTTP/1.1 that the MCP server needs: one request and one answer for each connection.
namespace deejai::mcp
{
struct RequestHead
{
    std::string method, path;
    // The names are in lower case.
    std::map<std::string, std::string> headers;

    const std::string *find(const std::string &name) const;
};

class Connection
{
  public:
    // `closing` makes every wait end soon. It is asked from the thread that uses the connection.
    Connection(juce::StreamingSocket &socket, std::chrono::milliseconds transfer, std::function<bool()> closing);

    // Nothing came in time, or not in a form that makes sense: then `status()` says what to answer, and 0 is that
    // nobody is there to hear it.
    std::optional<RequestHead> readHead();
    std::optional<std::string> readBody(std::size_t size);
    int status() const;

    // The last thing to do with the connection. `wasRead` is false when some of the request may still be on its way.
    void answer(int status, const std::string &body, bool wasRead);

  private:
    bool more();

    juce::StreamingSocket &socket_;
    const std::chrono::milliseconds transfer_;
    const std::function<bool()> closing_;
    std::chrono::steady_clock::time_point deadline_;
    // What came and was not used yet.
    std::string buffer_;
    int status_ = 0;
};
} // namespace deejai::mcp
