#include "Server.h"

#include "Http.h"
#include "Version.h"

#include <juce_core/juce_core.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <condition_variable>
#include <cstdint>
#include <list>
#include <mutex>
#include <optional>
#include <random>
#include <string_view>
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

constexpr auto kNoRequest = "Nenhum pedido está aberto. Só dá para usar as ferramentas durante um pedido.";
constexpr auto kRequestOver = "O pedido já terminou, e nada foi feito.";
constexpr auto kTooLate = "O app demorou para responder, e nada foi feito. Tente de novo.";
constexpr auto kClosing = "O app está fechando.";
constexpr auto kFailed = "Algo deu errado no app.";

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

Json content(const ToolResult &result)
{
    return Object{{"content", Array{Object{{"type", "text"}, {"text", result.text}}}}, {"isError", result.isError}};
}
} // namespace

struct Server::Impl
{
    struct Call
    {
        enum class Stage
        {
            Waiting,
            Running,
            Answered,
            // Nobody waits for it any more, so it does not start.
            GivenUp,
        };
        Stage stage = Stage::Waiting;
        std::uint64_t request = 0;
        ToolResult result{};
    };
    // Lives longer than the server, in what the message thread did not run yet.
    struct Shared
    {
        std::vector<Tool> tools;
        std::mutex mutex;
        std::condition_variable changed;
        // All of these, and every Call, under the mutex.
        bool closing = false;
        // 0 without one.
        std::uint64_t request = 0;
        std::uint64_t requests = 0;
    };
    struct Visit
    {
        std::unique_ptr<juce::StreamingSocket> socket{};
        std::atomic<bool> over{false};
        std::thread thread{};
    };

    Options options;
    std::string token = randomToken(), url{};
    std::shared_ptr<Shared> shared = std::make_shared<Shared>();
    juce::StreamingSocket listener;
    std::thread listening;

    explicit Impl(Options o) : options(std::move(o))
    {
        shared->tools = std::move(options.tools);
    }
    ~Impl()
    {
        {
            const std::lock_guard lock(shared->mutex);
            shared->closing = true;
        }
        // First the calls that wait for the message thread, because it may be the one that waits here.
        shared->changed.notify_all();
        if (listening.joinable())
            listening.join();
    }

    bool closing() const
    {
        const std::lock_guard lock(shared->mutex);
        return shared->closing;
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
        while (!closing())
        {
            visits.remove_if(isOver);
            const bool full = visits.size() >= kMaxConnections;
            if (full || listener.waitUntilReady(true, kPollMs) <= 0)
            {
                if (full)
                    std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
                continue;
            }
            try
            {
                std::unique_ptr<juce::StreamingSocket> socket(listener.waitForNextConnection());
                if (!socket)
                    continue;
                auto &visit = visits.emplace_back();
                visit.socket = std::move(socket);
                visit.thread = std::thread([this, &visit] {
                    try
                    {
                        serve(*visit.socket);
                    }
                    catch (...)
                    {
                        // Out of a thread, an error would end the whole app. Here only this connection is lost.
                    }
                    visit.socket.reset();
                    visit.over = true;
                });
            }
            catch (...)
            {
                // The computer has no memory or no thread to spare. Only this connection is lost.
                if (!visits.empty() && !visits.back().thread.joinable())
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
        Connection connection(socket, options.transfer, [this] { return closing(); });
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
        int status = 500;
        std::string text;
        try
        {
            const auto reply = handle(*body);
            text = reply.status == 202 ? "" : wire::encode(reply.body);
            status = reply.status;
        }
        catch (...)
        {
            // Our mistake, like a tool with an incomplete schema.
            text = wire::encode(failure({}, -32603, "Internal error"));
        }
        connection.answer(status, text, true);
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
            for (const auto &tool : shared->tools)
                tools.push_back(
                    Object{{"name", tool.name}, {"description", tool.description}, {"inputSchema", tool.input}});
            return success(Object{{"tools", std::move(tools)}});
        }
        if (method != "tools/call")
            return {200, failure(id, -32601, "Unknown method")};

        const auto params = message.has("params") ? message["params"] : Json{};
        const auto tool = std::ranges::find_if(shared->tools, [&](const Tool &known) {
            return params.has("name") && params["name"].is<std::string>() && params["name"].str() == known.name;
        });
        if (tool == shared->tools.end())
            return {200, failure(id, -32602, "Unknown tool")};
        auto arguments = params.has("arguments") ? params["arguments"] : Json(Object{});
        try
        {
            wire::validate(arguments, tool->input);
        }
        catch (const wire::Error &error)
        {
            const auto where = error.path.empty() ? "" : error.path + ": ";
            return success(content({where + error.message + " (" + error.code + ")", true}));
        }
        return success(content(call(*tool, std::move(arguments))));
    }

    // Hands the call to the message thread, and waits.
    ToolResult call(const Tool &tool, Json arguments)
    {
        using Stage = Call::Stage;
        const auto call = std::make_shared<Call>();
        {
            const std::lock_guard lock(shared->mutex);
            if (shared->request == 0)
                return {kNoRequest, true};
            call->request = shared->request;
        }
        options.post([shared = shared, call, &tool, arguments = std::move(arguments)] {
            const auto finish = [&](ToolResult result) {
                {
                    const std::lock_guard lock(shared->mutex);
                    call->result = std::move(result);
                    call->stage = Stage::Answered;
                }
                shared->changed.notify_all();
            };
            bool current = false;
            {
                const std::lock_guard lock(shared->mutex);
                if (shared->closing || call->stage != Stage::Waiting)
                    return;
                call->stage = Stage::Running;
                current = call->request == shared->request;
            }
            if (!current)
                return finish({kRequestOver, true});
            try
            {
                finish(tool.run(arguments));
            }
            catch (...)
            {
                finish({kFailed, true});
            }
        });
        std::unique_lock lock(shared->mutex);
        // Once it runs, only its end says what happened.
        const bool started = shared->changed.wait_for(lock, options.toolWait,
                                                      [&] { return shared->closing || call->stage != Stage::Waiting; });
        if (started)
            shared->changed.wait(lock, [&] { return shared->closing || call->stage == Stage::Answered; });
        if (call->stage == Stage::Answered)
            return call->result;
        call->stage = Stage::GivenUp;
        return {started ? kClosing : kTooLate, true};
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
    const std::lock_guard lock(impl_->shared->mutex);
    impl_->shared->request = ++impl_->shared->requests;
}
void Server::closeRequest()
{
    const std::lock_guard lock(impl_->shared->mutex);
    impl_->shared->request = 0;
}
} // namespace deejai::mcp
