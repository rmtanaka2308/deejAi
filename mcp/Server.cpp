#include "Server.h"

#include "Http.h"
#include "Version.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <list>
#include <optional>
#include <random>
#include <string_view>
#include <system_error>
#include <thread>
#include <utility>

#if !JUCE_WINDOWS
#include <csignal>
#endif

// Nothing that comes in goes to a log or to an error, because the token and the requests of the person are private.
namespace deejai::mcp
{
namespace
{
using wire::Array;
using wire::Json;
using wire::Object;

// The bridge asks for the same one: https://modelcontextprotocol.io/specification/2025-03-26/basic/transports
// It also wants several messages in one request. We refuse them on purpose, because the bridge never sends them.
constexpr auto kProtocol = "2025-03-26";
constexpr auto kPath = "/mcp";
// Each one is a thread, for a moment. The agent uses one or two at a time.
constexpr std::size_t kMaxConnections = 16;
constexpr int kPollMs = 25;

// From the system, because juce::Uuid and juce::Random can be guessed.
std::string randomToken()
{
    std::random_device system;
    std::string token;
    for (int word = 0; word < 8; ++word)
        token += juce::String::toHexString(static_cast<int>(system())).paddedLeft('0', 8).toStdString();
    return token;
}

// Takes the same time wherever the difference is, so the time says nothing about the token.
bool isSame(std::string_view given, std::string_view expected)
{
    unsigned different = given.size() == expected.size() ? 0 : 1;
    for (std::size_t i = 0; i < expected.size(); ++i)
        different |=
            static_cast<unsigned char>(expected[i]) ^ static_cast<unsigned char>(i < given.size() ? given[i] : '\0');
    return different == 0;
}

struct Reply
{
    int status = 200;
    Json body{};
};

Json failure(const Json &id, int code, const std::string &message)
{
    return Object{{"jsonrpc", "2.0"}, {"id", id}, {"error", Object{{"code", code}, {"message", message}}}};
}
} // namespace

struct Server::Impl
{
    struct Visit
    {
        std::unique_ptr<juce::StreamingSocket> socket{};
        std::atomic<bool> over{false};
        std::thread thread{};
    };

    Options options;
    std::string token = randomToken(), url{};
    std::atomic<bool> closing{false};
    juce::StreamingSocket listener;
    std::thread listening;

    explicit Impl(Options o) : options(std::move(o))
    {
    }
    ~Impl()
    {
        closing = true;
        if (listening.joinable())
            listening.join();
    }

    bool listen()
    {
        if (!listener.createListener(0, "127.0.0.1"))
            return false;
        url = "http://127.0.0.1:" + std::to_string(listener.getBoundPort()) + kPath;
        listening = std::thread([this] { receive(); });
        return true;
    }

    // Each connection has a thread, so one that says nothing holds only itself. Nobody closes a socket that another
    // thread is using: every wait is short, and looks at `closing`.
    void receive()
    {
        std::list<Visit> visits;
        const auto isOver = [](Visit &visit) {
            if (!visit.over)
                return false;
            visit.thread.join();
            return true;
        };
        while (!closing)
        {
            visits.remove_if(isOver);
            const bool full = visits.size() >= kMaxConnections;
            if (full || listener.waitUntilReady(true, kPollMs) <= 0)
            {
                if (full)
                    std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
                continue;
            }
            std::unique_ptr<juce::StreamingSocket> socket(listener.waitForNextConnection());
            if (!socket)
                continue;
            auto &visit = visits.emplace_back();
            visit.socket = std::move(socket);
            try
            {
                visit.thread = std::thread([this, &visit] {
                    serve(*visit.socket);
                    visit.socket.reset();
                    visit.over = true;
                });
            }
            catch (const std::system_error &)
            {
                // The computer has no thread to spare. Only this connection is lost.
                visits.pop_back();
            }
        }
        for (auto &visit : visits)
            visit.thread.join();
    }

    void serve(juce::StreamingSocket &socket)
    {
#if !JUCE_WINDOWS
        // Writing to somebody who is gone would end the whole app. In this thread it is only an error.
        sigset_t signals;
        sigemptyset(&signals);
        sigaddset(&signals, SIGPIPE);
        pthread_sigmask(SIG_BLOCK, &signals, nullptr);
#endif
        Connection connection(socket, options.transfer, [this] { return closing.load(); });
        const auto head = connection.readHead();
        std::size_t size = 0;
        if (const int refusal = head ? refuse(*head, size) : connection.status(); refusal != 0)
            return connection.answer(refusal, "{}", false);
        if (!head)
            return;
        const auto body = connection.readBody(size);
        if (!body)
        {
            if (connection.status() != 0)
                connection.answer(connection.status(), "{}", false);
            return;
        }
        const auto reply = handle(*body);
        connection.answer(reply.status, reply.status == 202 ? "" : wire::encode(reply.body), true);
    }

    // The status to send away with, before reading anything else. First of all, who asks.
    int refuse(const RequestHead &head, std::size_t &size) const
    {
        const auto *authorization = head.find("authorization");
        if (!authorization || !isSame(*authorization, "Bearer " + token))
            return 401;
        // Only a page in a browser says where it is from.
        if (head.find("origin"))
            return 403;
        if (head.path != kPath)
            return 404;
        if (head.method != "POST")
            return 405;
        const auto *length = head.find("content-length");
        if (!length || head.find("transfer-encoding"))
            return 411;
        const auto *end = length->data() + length->size();
        const auto [last, error] = std::from_chars(length->data(), end, size);
        if (last != end || error == std::errc::invalid_argument)
            return 400;
        return error != std::errc{} || size > options.maxBody ? 413 : 0;
    }

    Reply handle(const std::string &text)
    {
        Json message;
        try
        {
            message = wire::parse(text);
        }
        catch (const wire::Error &error)
        {
            return {400, failure({}, -32700, error.message)};
        }
        const auto has = [&](const char *key, const char *value) {
            return message.has(key) && message[key].is<std::string>() && message[key].str() == value;
        };
        if (!has("jsonrpc", "2.0") || !message.has("method") || !message["method"].is<std::string>())
            return {400, failure({}, -32600, "Expected a JSON-RPC 2.0 request")};
        if (!message.has("id"))
            return {202};
        const auto &id = message["id"];
        const auto &method = message["method"].str();
        const auto success = [&](Json result) {
            return Reply{200, Object{{"jsonrpc", "2.0"}, {"id", id}, {"result", std::move(result)}}};
        };
        if (method == "initialize")
            return success(Object{{"protocolVersion", kProtocol},
                                  {"capabilities", Object{{"tools", Object{}}}},
                                  {"serverInfo", Object{{"name", "deejai"}, {"version", appVersion().toString()}}}});
        if (method == "ping")
            return success(Object{});
        if (method == "tools/list")
        {
            Array tools;
            for (const auto &tool : options.tools)
                tools.push_back(
                    Object{{"name", tool.name}, {"description", tool.description}, {"inputSchema", tool.input}});
            return success(Object{{"tools", std::move(tools)}});
        }
        return {200, failure(id, -32601, "Unknown method")};
    }
};

Server::Server(std::unique_ptr<Impl> impl) : impl_(std::move(impl))
{
}
Server::~Server() = default;

std::unique_ptr<Server> Server::start(Options options)
{
    auto impl = std::make_unique<Impl>(std::move(options));
    return impl->listen() ? std::unique_ptr<Server>(new Server(std::move(impl))) : nullptr;
}

const std::string &Server::url() const
{
    return impl_->url;
}
const std::string &Server::token() const
{
    return impl_->token;
}

void Server::openRequest()
{
}
void Server::closeRequest()
{
}
} // namespace deejai::mcp
