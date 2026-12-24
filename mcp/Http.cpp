#include "Http.h"

#include <algorithm>
#include <string_view>

namespace deejai::mcp
{
namespace
{
using Clock = std::chrono::steady_clock;

// How soon a wait notices that the server is closing.
constexpr int kPollMs = 25;
constexpr std::size_t kMaxHead = 16 * 1024;
constexpr auto kGoodbye = std::chrono::milliseconds(500);

const char *reason(int status)
{
    switch (status)
    {
    case 200:
        return "OK";
    case 202:
        return "Accepted";
    case 400:
        return "Bad Request";
    case 401:
        return "Unauthorized";
    case 403:
        return "Forbidden";
    case 404:
        return "Not Found";
    case 405:
        return "Method Not Allowed";
    case 408:
        return "Request Timeout";
    case 411:
        return "Length Required";
    case 413:
        return "Content Too Large";
    case 431:
        return "Request Header Fields Too Large";
    default:
        return "Internal Server Error";
    }
}

std::string_view trimmed(std::string_view text)
{
    const auto first = text.find_first_not_of(" \t");
    return first == std::string_view::npos ? std::string_view{}
                                           : text.substr(first, text.find_last_not_of(" \t") - first + 1);
}

std::optional<RequestHead> parseHead(std::string_view text)
{
    const auto line = [&text] {
        const auto end = text.find("\r\n");
        const auto taken = text.substr(0, end);
        text.remove_prefix(end == std::string_view::npos ? text.size() : end + 2);
        return taken;
    };
    const auto first = line();
    const auto afterMethod = first.find(' '), afterPath = first.rfind(' ');
    if (afterMethod == std::string_view::npos || afterMethod == afterPath ||
        !first.substr(afterPath + 1).starts_with("HTTP/1."))
        return {};
    RequestHead head{std::string(first.substr(0, afterMethod)),
                     std::string(first.substr(afterMethod + 1, afterPath - afterMethod - 1)),
                     {}};
    while (!text.empty())
    {
        const auto header = line();
        const auto colon = header.find(':');
        if (colon == std::string_view::npos || colon == 0)
            return {};
        std::string name(header.substr(0, colon));
        std::ranges::transform(name, name.begin(), [](char c) { return c >= 'A' && c <= 'Z' ? char(c + 32) : c; });
        // Two tokens or two lengths would leave a doubt about which one counts.
        if (!head.headers.emplace(std::move(name), trimmed(header.substr(colon + 1))).second)
            return {};
    }
    return head;
}
} // namespace

const std::string *RequestHead::find(const std::string &name) const
{
    const auto header = headers.find(name);
    return header == headers.end() ? nullptr : &header->second;
}

Connection::Connection(juce::StreamingSocket &socket, std::chrono::milliseconds transfer, std::function<bool()> closing)
    : socket_(socket), transfer_(transfer), closing_(std::move(closing)), deadline_(Clock::now() + transfer)
{
}

int Connection::status() const
{
    return status_;
}

// Waits for the next bytes.
bool Connection::more()
{
    status_ = 0;
    while (!closing_())
    {
        if (Clock::now() >= deadline_)
        {
            status_ = 408;
            return false;
        }
        const int ready = socket_.waitUntilReady(true, kPollMs);
        if (ready == 0)
            continue;
        char bytes[16 * 1024];
        const int count = ready < 0 ? 0 : socket_.read(bytes, sizeof(bytes), false);
        if (count <= 0)
            return false;
        buffer_.append(bytes, static_cast<std::size_t>(count));
        return true;
    }
    return false;
}

std::optional<RequestHead> Connection::readHead()
{
    std::size_t end;
    while ((end = buffer_.find("\r\n\r\n")) == std::string::npos)
    {
        if (buffer_.size() > kMaxHead)
        {
            status_ = 431;
            return {};
        }
        if (!more())
            return {};
    }
    auto head = parseHead(std::string_view(buffer_).substr(0, end));
    status_ = head ? 0 : 400;
    buffer_.erase(0, end + 4);
    return head;
}

std::optional<std::string> Connection::readBody(std::size_t size)
{
    while (buffer_.size() < size)
        if (!more())
            return {};
    return buffer_.substr(0, size);
}

void Connection::answer(int status, const std::string &body, bool wasRead)
{
    const auto text =
        "HTTP/1.1 " + std::to_string(status) + " " + reason(status) + "\r\n" +
        (status == 405 ? "Allow: POST\r\n" : "") +
        "Content-Type: application/json\r\nConnection: close\r\nContent-Length: " + std::to_string(body.size()) +
        "\r\n\r\n" + body;
    deadline_ = Clock::now() + transfer_;
    for (std::size_t sent = 0; sent < text.size();)
    {
        if (closing_() || Clock::now() >= deadline_)
            return;
        const int ready = socket_.waitUntilReady(false, kPollMs);
        if (ready == 0)
            continue;
        // Takes only what fits, because reading like above left the socket in the mode that does not wait.
        const auto rest = static_cast<int>(std::min<std::size_t>(text.size() - sent, 64 * 1024));
        const int count = ready < 0 ? 0 : socket_.write(text.data() + sent, rest);
        if (count <= 0)
            return;
        sent += static_cast<std::size_t>(count);
    }
    // Closing with something unread would throw the answer away on its way there.
    if (!wasRead)
        for (deadline_ = std::min(deadline_, Clock::now() + kGoodbye); more();)
            buffer_.clear();
}
} // namespace deejai::mcp
