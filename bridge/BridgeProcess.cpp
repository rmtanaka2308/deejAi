#include "BridgeProcess.h"

#include "ProcessTree.h"

#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <utility>

#if !JUCE_WINDOWS
#include <sys/socket.h>
#endif

namespace deejai
{
namespace
{
BridgeCrashInfo makeCrashInfo()
{
    return BridgeCrashInfo{
        "bridge_crashed",
        "A ponte de agentes parou de funcionar inesperadamente. O som continua tocando normalmente.",
        "Você pode reiniciar a ponte para voltar a usar o chat com a IA.",
    };
}

BridgeCrashInfo makeNotContainedInfo()
{
    return BridgeCrashInfo{
        "bridge_not_contained",
        "O chat com a IA não abriu, porque o sistema não deixou o deejAi garantir que ele feche junto com o app.",
        "Feche o deejAi, abra de novo e tente outra vez. O resto do app funciona normalmente.",
    };
}

BridgeCrashInfo makeMissingInfo(const juce::File &file)
{
    return BridgeCrashInfo{
        "bridge_missing",
        "O chat com a IA não abriu, porque falta uma parte do deejAi: " + file.getFileName().toStdString() + ".",
        "Instale o deejAi de novo. O resto do app funciona normalmente.",
    };
}

std::string encodeErrorEvent(const BridgeCrashInfo &info)
{
    auto *err = new juce::DynamicObject();
    err->setProperty("code", juce::String::fromUTF8(info.code.c_str()));
    err->setProperty("message", juce::String::fromUTF8(info.message.c_str()));
    err->setProperty("hint", juce::String::fromUTF8(info.hint.c_str()));

    auto *root = new juce::DynamicObject();
    root->setProperty("type", "error");
    root->setProperty("error", juce::var(err));
    return juce::JSON::toString(juce::var(root), true).toStdString();
}

bool readSocketLine(juce::StreamingSocket &socket, std::string &outLine, int timeoutMs)
{
    outLine.clear();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    char ch = 0;
    while (std::chrono::steady_clock::now() < deadline)
    {
        const int ready = socket.waitUntilReady(true, 25);
        if (ready < 0)
            return false;
        if (ready == 0)
            continue;
        const int n = socket.read(&ch, 1, false);
        if (n <= 0)
            return false;
        if (ch == '\n')
            return true;
        if (ch != '\r')
            outLine.push_back(ch);
    }
    return false;
}

// Writes what fits right now, without ever waiting. Returns 0 or less if nothing fits or the bridge is
// gone; only reading tells the two apart.
int writeWithoutWaiting(juce::StreamingSocket &socket, const char *data, int size)
{
#if JUCE_WINDOWS
    // Reading the reply to the token has already left the socket in the mode that does not wait.
    return socket.write(data, size);
#else
    // Without MSG_NOSIGNAL, writing to a bridge that is gone would end the app.
    const auto length = static_cast<std::size_t>(size);
    return static_cast<int>(::send(socket.getRawSocketHandle(), data, length, MSG_DONTWAIT | MSG_NOSIGNAL));
#endif
}

// What the system holds has left the outbox, so a bridge that stopped reading would go unnoticed until it
// fills. JUCE makes that space grow to 8 MB on recent Linux, enough to hide the largest request. Its
// SocketOptions cannot be used here: that constructor does not start the sockets on Windows.
void limitSystemBuffer([[maybe_unused]] juce::StreamingSocket &socket)
{
#if !JUCE_WINDOWS
    // The size that Windows already uses. Linux doubles it.
    const int bytes = 64 * 1024;
    ::setsockopt(socket.getRawSocketHandle(), SOL_SOCKET, SO_SNDBUF, &bytes, sizeof(bytes));
#endif
}

class ReadyLineReader final : public juce::Thread
{
  public:
    explicit ReadyLineReader(juce::ChildProcess &process) : juce::Thread("deejAiBridgeReady"), process_(process)
    {
    }

    bool waitForLine(std::string &outLine, int timeoutMs)
    {
        startThread();
        const bool gotLine = done_.wait(timeoutMs);
        if (!gotLine)
        {
            // Killing the unresponsive child closes its stdout pipe and unblocks readProcessOutput.
            process_.kill();
        }
        stopThread(2000);
        if (!gotLine || !ok_.load())
            return false;
        outLine = line_;
        return true;
    }

  private:
    void run() override
    {
        char ch = 0;
        while (!threadShouldExit())
        {
            const int n = process_.readProcessOutput(&ch, 1);
            if (n <= 0)
                break;
            if (ch == '\n')
            {
                ok_.store(true);
                break;
            }
            if (ch != '\r')
                line_.push_back(ch);
        }
        done_.signal();
    }

    juce::ChildProcess &process_;
    std::string line_;
    std::atomic<bool> ok_{false};
    juce::WaitableEvent done_;
};
} // namespace

struct BridgeProcess::Impl final : private juce::Thread
{
    explicit Impl(BridgeProcessConfig cfg) : juce::Thread("deejAiBridgeMonitor"), config(std::move(cfg))
    {
    }

    ~Impl() override
    {
        alive->store(false);
        stop();
    }

    bool isMonitorThread() const
    {
        const auto id = getThreadId();
        return id != ThreadID() && id == getCurrentThreadId();
    }

    bool start()
    {
        if (isMonitorThread())
            return false;

        if (stopDeferred.load())
            finishStop();

        if (running.load())
            return true;

        // Clean up any finished monitor thread from a previous crash before starting again.
        if (isThreadRunning())
            stopThread(2000);

        stopRequested.store(false);
        stopDeferred.store(false);
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            crashInfo.reset();
        }

        if (config.nodeExecutable.empty() || config.scriptPath.empty())
            return false;
        for (const auto &path : {config.nodeExecutable, config.scriptPath})
        {
            const juce::File file(juce::String::fromUTF8(path.c_str()));
            if (!file.existsAsFile())
            {
                reportNotOpened(makeMissingInfo(file));
                return false;
            }
        }

        juce::StringArray args;
#if JUCE_LINUX
        // Makes the bridge the leader of its own process group, as ProcessTree needs.
        args.add("setsid");
#endif
        args.add(juce::String::fromUTF8(config.nodeExecutable.c_str()));
        args.add(juce::String::fromUTF8(config.scriptPath.c_str()));
        args.add("--tcp");

        child = std::make_unique<juce::ChildProcess>();
        if (!child->start(args, juce::ChildProcess::wantStdOut))
        {
            child.reset();
            return false;
        }

        auto sock = openChannel();
        if (sock == nullptr)
        {
            tree.end();
            child->kill();
            child.reset();
            return false;
        }

        {
            std::lock_guard<std::mutex> lock(ioMutex);
            socket = std::move(sock);
            running.store(true);
        }
        startThread();
        return true;
    }

    void reportNotOpened(const BridgeCrashInfo &info)
    {
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            crashInfo = info;
        }
        dispatchEvent(encodeErrorEvent(info));
    }

    // Waits for the bridge, ties it to the app and proves to it who is connecting. The bridge only takes
    // requests after that, so it cannot start an agent before it is tied.
    std::unique_ptr<juce::StreamingSocket> openChannel()
    {
        std::string readyLine;
        ReadyLineReader reader(*child);
        if (!reader.waitForLine(readyLine, config.startupTimeoutMs))
            return nullptr;

        const auto parsed = juce::JSON::parse(juce::String::fromUTF8(readyLine.c_str()));
        const bool isReady = static_cast<bool>(parsed["ready"]);
        const int port = static_cast<int>(parsed["port"]);
        const juce::String token = parsed["token"].toString();
        if (!isReady || port <= 0 || port > 65535 || token.isEmpty())
            return nullptr;

        if (!tree.adopt(static_cast<int>(parsed["pid"])))
        {
            reportNotOpened(makeNotContainedInfo());
            return nullptr;
        }

        auto sock = std::make_unique<juce::StreamingSocket>();
        if (!sock->connect("127.0.0.1", port, 2000))
            return nullptr;
        limitSystemBuffer(*sock);

        auto *authObj = new juce::DynamicObject();
        authObj->setProperty("op", "auth");
        authObj->setProperty("token", token);
        const std::string authLine = juce::JSON::toString(juce::var(authObj), true).toStdString() + "\n";
        if (sock->write(authLine.data(), static_cast<int>(authLine.size())) != static_cast<int>(authLine.size()))
            return nullptr;

        std::string authReply;
        if (!readSocketLine(*sock, authReply, 2000))
            return nullptr;
        const auto authParsed = juce::JSON::parse(juce::String::fromUTF8(authReply.c_str()));
        if (!static_cast<bool>(authParsed["ok"]) || !static_cast<bool>(authParsed["authenticated"]))
            return nullptr;
        return sock;
    }

    void stop()
    {
        stopRequested.store(true);
        {
            std::lock_guard<std::mutex> lock(ioMutex);
            if (socket != nullptr)
            {
                const std::string shutdownLine = "{\"op\":\"shutdown\"}\n";
                // Not in the middle of another line. Closing is enough for the bridge to leave.
                if (outbox.empty())
                    writeWithoutWaiting(*socket, shutdownLine.data(), static_cast<int>(shutdownLine.size()));
                // The bridge only leaves once this side has closed too.
                socket->close();
            }
            outbox.clear();
        }
        signalThreadShouldExit();

        if (isMonitorThread())
        {
            stopDeferred.store(true);
            return;
        }

        finishStop();
    }

    // Only the monitor thread writes to the bridge, so that no caller depends on it reading.
    bool sendLine(const std::string &jsonLine)
    {
        const bool needsNewline = jsonLine.empty() || jsonLine.back() != '\n';

        std::lock_guard<std::mutex> lock(ioMutex);
        if (!running.load() || socket == nullptr || !socket->isConnected())
            return false;
        if (jsonLine.size() + (needsNewline ? 1 : 0) > maxWaitingBytes - outbox.size())
            return false;
        outbox += jsonLine;
        if (needsNewline)
            outbox.push_back('\n');
        return true;
    }

    enum class Sending
    {
        nothingWaits,
        sent,
        noRoom
    };

    // Hands over one piece of what waits. The lock is never held while waiting for the bridge.
    Sending sendWaiting()
    {
        // Small enough that the system does not take a whole large line at once, beyond the limit.
        constexpr std::size_t maxPiece = 64 * 1024;

        std::lock_guard<std::mutex> lock(ioMutex);
        if (outbox.empty())
            return Sending::nothingWaits;
        const int written =
            writeWithoutWaiting(*socket, outbox.data(), static_cast<int>(std::min(outbox.size(), maxPiece)));
        if (written <= 0)
            return Sending::noRoom;
        outbox.erase(0, static_cast<std::size_t>(written));
        // Gives back the memory of a large request.
        if (outbox.empty())
            outbox.shrink_to_fit();
        return Sending::sent;
    }

    void finishStop()
    {
        // The monitor waits for the bridge and ends it, so that nothing goes on after this. The extra time
        // is for a callback that is still running on it.
        if (isThreadRunning())
            stopThread(config.stopTimeoutMs + 2000);

        {
            std::lock_guard<std::mutex> lock(ioMutex);
            socket.reset();
        }
        {
            std::lock_guard<std::mutex> lock(childMutex);
            if (child != nullptr)
            {
                if (child->isRunning())
                    child->kill();
                child.reset();
            }
        }
        running.store(false);
        stopDeferred.store(false);
    }

    void killForTest()
    {
        std::lock_guard<std::mutex> lock(childMutex);
        if (child != nullptr)
            child->kill();
    }

    bool isChildRunning()
    {
        std::lock_guard<std::mutex> lock(childMutex);
        return child != nullptr && child->isRunning();
    }

    void run() override
    {
        exchangeLines();
        if (stopRequested.load())
            waitForBridgeToLeave();
        tree.end();

        {
            // Together, so that a line accepted before this always has the crash below as its answer.
            std::lock_guard<std::mutex> lock(ioMutex);
            running.store(false);
            if (socket != nullptr)
                socket->close();
            outbox.clear();
        }

        if (!stopRequested.load() && alive->load())
        {
            const BridgeCrashInfo info = makeCrashInfo();
            {
                std::lock_guard<std::mutex> lock(stateMutex);
                crashInfo = info;
            }
            dispatchCrash(info);
        }
    }

    void waitForBridgeToLeave()
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(config.stopTimeoutMs);
        while (isChildRunning() && std::chrono::steady_clock::now() < deadline)
            juce::Thread::sleep(5);
    }

    // Returns when the bridge has to end: it left, it takes nothing for too long, or stop() was called.
    void exchangeLines()
    {
        std::string buffer;
        char chunk[512];
        std::optional<std::chrono::steady_clock::time_point> stalledSince;
        while (!threadShouldExit() && !stopRequested.load())
        {
            juce::StreamingSocket *sock = nullptr;
            {
                std::lock_guard<std::mutex> lock(ioMutex);
                sock = socket.get();
            }
            if (sock == nullptr)
                break;

            const Sending sending = sendWaiting();
            if (sending != Sending::noRoom)
                stalledSince.reset();
            else if (!stalledSince.has_value())
                stalledSince = std::chrono::steady_clock::now();
            else if (std::chrono::steady_clock::now() - *stalledSince >
                     std::chrono::milliseconds(config.stalledTimeoutMs))
                break;

            // The socket cannot wait to read and to write at the same time, so this is also how long a new
            // line may take to leave.
            const int waitMs = sending == Sending::sent ? 0 : sending == Sending::noRoom ? 5 : 50;
            const int ready = sock->waitUntilReady(true, waitMs);
            if (ready < 0)
                break;
            if (ready == 0)
            {
                if (!isChildRunning())
                    break;
                continue;
            }
            const int n = sock->read(chunk, static_cast<int>(sizeof(chunk)), false);
            if (n <= 0)
                break;

            buffer.append(chunk, static_cast<std::size_t>(n));
            for (;;)
            {
                const auto newline = buffer.find('\n');
                if (newline == std::string::npos)
                    break;
                std::string line = buffer.substr(0, newline);
                if (!line.empty() && line.back() == '\r')
                    line.pop_back();
                buffer.erase(0, newline + 1);
                if (!line.empty())
                    dispatchEvent(std::move(line));
            }
        }
    }

    void dispatchEvent(std::string line)
    {
        EventCallback cb;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            cb = eventCallback;
        }
        if (!cb)
            return;
        auto token = alive;
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
        {
            juce::MessageManager::callAsync([token = std::move(token), cb = std::move(cb), line = std::move(line)] {
                if (token->load())
                    cb(line);
            });
        }
        else if (token->load())
        {
            cb(line);
        }
    }

    void dispatchCrash(const BridgeCrashInfo &info)
    {
        CrashCallback crashCb;
        EventCallback eventCb;
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            crashCb = crashCallback;
            eventCb = eventCallback;
        }
        const std::string eventJson = encodeErrorEvent(info);
        auto token = alive;
        auto invoke = [token = std::move(token), crashCb = std::move(crashCb), eventCb = std::move(eventCb),
                       message = info.message, eventJson]() mutable {
            if (!token->load())
                return;
            if (eventCb)
                eventCb(eventJson);
            if (crashCb)
                crashCb(message);
        };
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            juce::MessageManager::callAsync(std::move(invoke));
        else
            invoke();
    }

    BridgeProcessConfig config;
    std::shared_ptr<std::atomic<bool>> alive = std::make_shared<std::atomic<bool>>(true);
    std::atomic<bool> running{false};
    std::atomic<bool> stopRequested{false};
    std::atomic<bool> stopDeferred{false};

    std::mutex ioMutex;
    std::unique_ptr<juce::StreamingSocket> socket;
    // What the bridge has not taken yet. The first line may already be partly sent.
    std::string outbox;
    std::mutex childMutex;
    std::unique_ptr<juce::ChildProcess> child;
    ProcessTree tree;

    std::mutex stateMutex;
    CrashCallback crashCallback;
    EventCallback eventCallback;
    std::optional<BridgeCrashInfo> crashInfo;
};

BridgeProcess::BridgeProcess(BridgeProcessConfig config) : impl_(std::make_unique<Impl>(std::move(config)))
{
}

BridgeProcess::~BridgeProcess() = default;

void BridgeProcess::onCrash(CrashCallback callback)
{
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    impl_->crashCallback = std::move(callback);
}

void BridgeProcess::onEvent(EventCallback callback)
{
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    impl_->eventCallback = std::move(callback);
}

bool BridgeProcess::start()
{
    return impl_->start();
}

// Not implemented yet: it still holds the caller and answers inside the call.
void BridgeProcess::open(std::function<void(bool)> done)
{
    done(impl_->start());
}

bool BridgeProcess::restart()
{
    if (impl_->isMonitorThread())
        return false;
    impl_->stop();
    return impl_->start();
}

void BridgeProcess::stop()
{
    impl_->stop();
}

// Not implemented yet.
void BridgeProcess::giveUp()
{
}

bool BridgeProcess::sendLine(const std::string &jsonLine)
{
    return impl_->sendLine(jsonLine);
}

bool BridgeProcess::isRunning() const noexcept
{
    return impl_->running.load();
}

std::optional<BridgeCrashInfo> BridgeProcess::lastCrash() const
{
    std::lock_guard<std::mutex> lock(impl_->stateMutex);
    return impl_->crashInfo;
}

void BridgeProcess::killForTest()
{
    impl_->killForTest();
}
} // namespace deejai
