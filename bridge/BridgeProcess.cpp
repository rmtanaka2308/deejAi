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
#include <vector>

#if !JUCE_WINDOWS
#include <sys/socket.h>
#endif

namespace deejai
{
namespace
{
using Clock = std::chrono::steady_clock;

// How often a wait looks at whether the app gave up on it.
constexpr int kStopCheckMs = 25;
// The monitor never takes this long between two turns, unless the computer was suspended.
constexpr auto kSuspendedAfter = std::chrono::seconds(1);
// Tells the pings of the monitor from those of the app.
constexpr const char *kMonitorPingId = "deejai-monitor-ping";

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

BridgeCrashInfo makeNotOpenedInfo()
{
    return BridgeCrashInfo{
        "bridge_not_opened",
        "O chat com a IA não abriu, porque a parte do deejAi que conversa com ela não respondeu.",
        "Tente outra vez. Se continuar, feche o deejAi e abra de novo. O resto do app funciona normalmente.",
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

bool readSocketLine(juce::StreamingSocket &socket, std::string &outLine, int timeoutMs,
                    const std::atomic<bool> &stopRequested)
{
    outLine.clear();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    char ch = 0;
    while (!stopRequested.load() && std::chrono::steady_clock::now() < deadline)
    {
        const int ready = socket.waitUntilReady(true, kStopCheckMs);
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

std::unique_ptr<juce::StreamingSocket> connectToBridge(int port, int timeoutMs, const std::atomic<bool> &stopRequested)
{
    const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!stopRequested.load() && Clock::now() < deadline)
    {
        // The system itself takes a connection from this computer, at once, so a short wait is enough. One
        // that is left behind never proves the token, and the bridge ignores it.
        auto socket = std::make_unique<juce::StreamingSocket>();
        if (socket->connect("127.0.0.1", port, kStopCheckMs))
            return socket;
        juce::Thread::sleep(5);
    }
    return nullptr;
}

bool isMonitorPong(const std::string &line)
{
    // Almost no line has the id, so almost none is parsed twice.
    return line.find(kMonitorPingId) != std::string::npos &&
           juce::JSON::parse(juce::String::fromUTF8(line.c_str()))["id"].toString() == kMonitorPingId;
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

    bool waitForLine(std::string &outLine, int timeoutMs, const std::atomic<bool> &stopRequested)
    {
        startThread();
        const auto deadline = Clock::now() + std::chrono::milliseconds(timeoutMs);
        bool gotLine = false;
        while (!gotLine && !stopRequested.load() && Clock::now() < deadline)
            gotLine = done_.wait(kStopCheckMs);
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
    using OpenCallback = std::function<void(bool)>;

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
        if (running.load())
            return true;
        // A bridge that crashed, that the app gave up on or that open() was opening.
        if (isThreadRunning())
            stop();

        {
            std::lock_guard<std::mutex> lock(lifecycleMutex);
            stopRequested.store(false);
            bridgeMark = ++*currentMark;
        }
        if (!openBridge())
            return false;
        {
            std::lock_guard<std::mutex> lock(lifecycleMutex);
            running.store(true);
            monitorBusy = true;
        }
        startThread();
        return true;
    }

    void open(OpenCallback done)
    {
        bool alreadyOpen = false;
        {
            std::lock_guard<std::mutex> lock(lifecycleMutex);
            alreadyOpen = running.load();
            if (!alreadyOpen)
            {
                waitingToOpen.push_back(std::move(done));
                // Another call is already opening it, and one answer serves both.
                if (waitingToOpen.size() > 1)
                    return;
                ++*currentMark;
                openRequested = true;
                // If the monitor still ends the previous bridge, it opens this one right after.
                if (monitorBusy)
                    return;
                // It has nothing left to do but return.
                waitForThreadToExit(-1);
                monitorBusy = true;
                startThread();
            }
        }
        if (alreadyOpen)
            answer(std::move(done), true, currentMark->load());
    }

    // Opens the bridge in the thread that calls it. Returns false after reporting why, unless it was asked to
    // stop, which is not a problem to report.
    bool openBridge()
    {
        dropBridge();
        {
            std::lock_guard<std::mutex> lock(stateMutex);
            crashInfo.reset();
        }

        BridgeCrashInfo problem = makeNotOpenedInfo();
        auto sock = startProcess(problem) ? openChannel(problem) : nullptr;
        if (sock == nullptr)
        {
            tree.end();
            dropBridge();
            if (!stopRequested.load())
                reportNotOpened(problem);
            return false;
        }
        std::lock_guard<std::mutex> lock(ioMutex);
        socket = std::move(sock);
        return true;
    }

    bool startProcess(BridgeCrashInfo &problem)
    {
        if (config.nodeExecutable.empty() || config.scriptPath.empty())
            return false;
        for (const auto &path : {config.nodeExecutable, config.scriptPath})
        {
            const juce::File file(juce::String::fromUTF8(path.c_str()));
            if (!file.existsAsFile())
            {
                problem = makeMissingInfo(file);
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

        auto process = std::make_unique<juce::ChildProcess>();
        // Set before looking at stopRequested, so that finishStop() either sees it or nothing is created.
        creatingProcess.store(true);
        const bool started = !stopRequested.load() && process->start(args, juce::ChildProcess::wantStdOut);
        {
            std::lock_guard<std::mutex> lock(childMutex);
            if (started)
                child = std::move(process);
        }
        creatingProcess.store(false);
        return started;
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
    std::unique_ptr<juce::StreamingSocket> openChannel(BridgeCrashInfo &problem)
    {
        std::string readyLine;
        ReadyLineReader reader(*child);
        if (!reader.waitForLine(readyLine, config.startupTimeoutMs, stopRequested))
            return nullptr;

        const auto parsed = juce::JSON::parse(juce::String::fromUTF8(readyLine.c_str()));
        const bool isReady = static_cast<bool>(parsed["ready"]);
        const int port = static_cast<int>(parsed["port"]);
        const juce::String token = parsed["token"].toString();
        if (!isReady || port <= 0 || port > 65535 || token.isEmpty())
            return nullptr;

        if (!tree.adopt(static_cast<int>(parsed["pid"])))
        {
            problem = makeNotContainedInfo();
            return nullptr;
        }

        auto sock = connectToBridge(port, 2000, stopRequested);
        if (sock == nullptr)
            return nullptr;
        limitSystemBuffer(*sock);

        auto *authObj = new juce::DynamicObject();
        authObj->setProperty("op", "auth");
        authObj->setProperty("token", token);
        const std::string authLine = juce::JSON::toString(juce::var(authObj), true).toStdString() + "\n";
        if (sock->write(authLine.data(), static_cast<int>(authLine.size())) != static_cast<int>(authLine.size()))
            return nullptr;

        std::string authReply;
        if (!readSocketLine(*sock, authReply, 2000, stopRequested))
            return nullptr;
        const auto authParsed = juce::JSON::parse(juce::String::fromUTF8(authReply.c_str()));
        if (!static_cast<bool>(authParsed["ok"]) || !static_cast<bool>(authParsed["authenticated"]))
            return nullptr;
        return sock;
    }

    void stop()
    {
        giveUp();
        // From a callback on the monitor thread: it ends the bridge as soon as the callback returns.
        if (!isMonitorThread())
            finishStop();
    }

    void giveUp()
    {
        std::vector<OpenCallback> unanswered;
        const int mark = currentMark->load();
        {
            std::lock_guard<std::mutex> lock(lifecycleMutex);
            stopRequested.store(true);
            running.store(false);
            openRequested = false;
            ++*currentMark;
            unanswered.swap(waitingToOpen);
        }
        for (auto &done : unanswered)
            answer(std::move(done), false, mark);
    }

    // Asks the bridge to leave. Only the monitor thread does it, because it is the one using the socket.
    void askBridgeToLeave()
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
        // Ending the thread by force in the middle of this could leave behind a process that nobody knows.
        while (creatingProcess.load())
            waitForThreadToExit(kStopCheckMs);
        // The monitor waits for the bridge and ends it, so that nothing goes on after this. The extra time
        // is for a callback that is still running on it.
        if (isThreadRunning())
            stopThread(config.stopTimeoutMs + 2000);

        dropBridge();
        std::lock_guard<std::mutex> lock(lifecycleMutex);
        monitorBusy = false;
    }

    // Lets go of what is left of a bridge that ended or did not open.
    void dropBridge()
    {
        {
            std::lock_guard<std::mutex> lock(ioMutex);
            socket.reset();
            outbox.clear();
        }
        std::lock_guard<std::mutex> lock(childMutex);
        if (child != nullptr && child->isRunning())
            child->kill();
        child.reset();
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
        // start() leaves the bridge open; open() leaves that to this thread.
        if (!takeOpening(false) || openAndAnswer())
            serveBridge();
        while (takeOpening(true))
            if (openAndAnswer())
                serveBridge();
    }

    // Whether open() asked for a bridge. If not, and this was the last thing to do, the next open() needs a
    // new thread.
    bool takeOpening(bool isLast)
    {
        std::lock_guard<std::mutex> lock(lifecycleMutex);
        if (!openRequested)
        {
            if (isLast)
                monitorBusy = false;
            return false;
        }
        openRequested = false;
        stopRequested.store(false);
        bridgeMark = currentMark->load();
        return true;
    }

    // Returns true if there is a bridge to serve, even if only to end it.
    bool openAndAnswer()
    {
        const bool ok = openBridge();
        std::vector<OpenCallback> callbacks;
        {
            std::lock_guard<std::mutex> lock(lifecycleMutex);
            // Who asked to stop has already answered, and who waits now waits for the next bridge.
            if (stopRequested.load())
                return ok;
            running.store(ok);
            callbacks.swap(waitingToOpen);
        }
        for (auto &done : callbacks)
            answer(std::move(done), ok, bridgeMark);
        return ok;
    }

    void serveBridge()
    {
        exchangeLines();
        if (stopRequested.load())
        {
            askBridgeToLeave();
            waitForBridgeToLeave();
        }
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

    // Returns when the bridge has to end: it left, it takes or says nothing for too long, or it was asked to.
    void exchangeLines()
    {
        std::string buffer;
        char chunk[512];
        std::optional<Clock::time_point> stalledSince;
        std::optional<Clock::time_point> pingedAt;
        auto quietSince = Clock::now();
        auto lastTurn = quietSince;
        while (!stopRequested.load())
        {
            juce::StreamingSocket *sock = nullptr;
            {
                std::lock_guard<std::mutex> lock(ioMutex);
                sock = socket.get();
            }
            if (sock == nullptr)
                break;

            const auto turn = Clock::now();
            if (turn - lastTurn > kSuspendedAfter)
            {
                // The bridge was suspended too and had no chance to do anything, so every count starts again.
                quietSince = turn;
                if (pingedAt.has_value())
                    pingedAt = turn;
                stalledSince.reset();
            }
            lastTurn = turn;

            const Sending sending = sendWaiting();
            if (sending != Sending::noRoom)
                stalledSince.reset();
            else if (!stalledSince.has_value())
                stalledSince = turn;
            else if (turn - *stalledSince > std::chrono::milliseconds(config.stalledTimeoutMs))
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
                // Suspended during the wait: the next turn starts the counts again.
                const auto now = Clock::now();
                if (now - lastTurn > kSuspendedAfter)
                    continue;
                if (sending == Sending::noRoom)
                {
                    // It cannot see a ping behind what waits. Until it does, only the limit above applies.
                    quietSince = now;
                    if (pingedAt.has_value())
                        pingedAt = now;
                }
                else if (pingedAt.has_value())
                {
                    if (now - *pingedAt > std::chrono::milliseconds(config.pingReplyTimeoutMs))
                        break;
                }
                else if (now - quietSince > std::chrono::milliseconds(config.silenceBeforePingMs) && queuePing())
                {
                    pingedAt = now;
                }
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
                if (!line.empty() && !isMonitorPong(line))
                    dispatchEvent(std::move(line));
            }
            // Anything it says shows that it is there.
            pingedAt.reset();
            quietSince = Clock::now();
        }
    }

    bool queuePing()
    {
        std::lock_guard<std::mutex> lock(ioMutex);
        if (!outbox.empty())
            return false;
        outbox = std::string(R"({"op":"ping","id":")") + kMonitorPingId + "\"}\n";
        return true;
    }

    // On the message thread, unless there is none. A bridge that was stopped meanwhile did not open.
    void answer(OpenCallback done, bool ok, int mark)
    {
        auto invoke = [token = alive, current = currentMark, done = std::move(done), ok, mark] {
            if (token->load() && done)
                done(ok && current->load() == mark);
        };
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            juce::MessageManager::callAsync(std::move(invoke));
        else
            invoke();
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
        auto invoke = [token = alive, current = currentMark, mark = bridgeMark, cb = std::move(cb),
                       line = std::move(line)] {
            if (token->load() && current->load() == mark)
                cb(line);
        };
        if (juce::MessageManager::getInstanceWithoutCreating() != nullptr)
            juce::MessageManager::callAsync(std::move(invoke));
        else
            invoke();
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
        auto invoke = [token = std::move(token), current = currentMark, mark = bridgeMark, crashCb = std::move(crashCb),
                       eventCb = std::move(eventCb), message = info.message, eventJson]() mutable {
            if (!token->load() || current->load() != mark)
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
    std::atomic<bool> creatingProcess{false};

    // Which bridge a line, a crash or an answer comes from. The number changes when the app opens or stops
    // one, so that what is still on its way from the previous bridge is dropped.
    std::shared_ptr<std::atomic<int>> currentMark = std::make_shared<std::atomic<int>>(0);
    // Of the bridge that the monitor serves. Only used by the thread that opens and serves it.
    int bridgeMark = 0;

    // Guards the three below and every change of stopRequested. Taken before the other locks, and never held
    // while a callback runs.
    std::mutex lifecycleMutex;
    bool monitorBusy = false;
    bool openRequested = false;
    std::vector<OpenCallback> waitingToOpen;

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

void BridgeProcess::open(std::function<void(bool)> done)
{
    impl_->open(std::move(done));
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

void BridgeProcess::giveUp()
{
    impl_->giveUp();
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
