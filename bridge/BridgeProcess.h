#pragma once

#include <cstddef>
#include <functional>
#include <memory>
#include <optional>
#include <string>

namespace deejai
{
struct BridgeCrashInfo
{
    std::string code;
    std::string message;
    std::string hint;
};

struct BridgeProcessConfig
{
    std::string nodeExecutable;
    std::string scriptPath;
    int startupTimeoutMs = 5000;
    // The most that stop() waits for the bridge to close by itself before ending it by force. stop() runs
    // on the message thread, which also draws the screen, and about a second is how long an app can stay
    // still before it looks stuck. A bridge usually leaves in well under a tenth of that.
    int stopTimeoutMs = 1000;
    // How long the bridge may go without taking anything from what waits to be sent before it counts as
    // crashed. It reads all the time, even while the agent works, so a healthy one never gets near this.
    int stalledTimeoutMs = 10000;
    // How long the bridge may say nothing, with nothing waiting to be sent, before the monitor asks whether
    // it is still there.
    int silenceBeforePingMs = 5000;
    // How long it then has to say anything at all before it counts as crashed.
    int pingReplyTimeoutMs = 10000;
};

// Hosts the TypeScript agent bridge in a separate OS process, outside the real-time audio thread.
// If the bridge crashes, the engine and audio keep running and the host can restart it cleanly.
class BridgeProcess
{
  public:
    using CrashCallback = std::function<void(const std::string &)>;
    using EventCallback = std::function<void(const std::string &)>;

    explicit BridgeProcess(BridgeProcessConfig config);
    ~BridgeProcess();

    BridgeProcess(const BridgeProcess &) = delete;
    BridgeProcess &operator=(const BridgeProcess &) = delete;

    void onCrash(CrashCallback callback);
    void onEvent(EventCallback callback);

    // Starts the bridge process and waits until its local loopback channel is authenticated.
    // From the monitor thread (for example a crash callback without a MessageManager), start() and
    // restart() return false immediately, while stop() requests a stop and defers cleanup.
    // Returns false if it cannot open. The reason also arrives as an error event and stays in lastCrash().
    // The app uses open(), because this holds the caller for seconds.
    bool start();
    // Does what start() does without holding the caller, which must be the message thread. Calls done once,
    // on the message thread and never inside this call, or not at all if this object is destroyed first.
    // After done(false), lastCrash() tells why, and stays empty if stop() or giveUp() was called meanwhile.
    // A bridge that does not open is not a crash: onCrash() is not called.
    // From here on, nothing from the previous bridge arrives anymore, not even that it crashed.
    void open(std::function<void(bool)> done);
    // Stops any existing process and starts a fresh bridge process.
    bool restart();
    // Returns with the bridge and everything it started ended, or being ended by the system. Nothing goes
    // on in the background, so the object may be destroyed right away.
    void stop();
    // Asks for the same end as stop() and returns at once: the monitor thread does the waiting.
    void giveUp();

    // The most that may wait for the bridge to read. The largest request is a prompt, and the longest text
    // the agents accept, about a million tokens, takes some 4 MB. This holds twice that.
    static constexpr std::size_t maxWaitingBytes = 8 * 1024 * 1024;

    // Queues one newline-delimited JSON request and returns at once, whatever the bridge is doing. Lines
    // arrive whole and in order.
    // Returns false if the line was refused: the bridge is not running or, while isRunning(), what already
    // waits leaves no room for it. If an accepted line cannot be handed over, the crash callback and event
    // follow, unless stop() discarded it. Only the reply of the bridge tells that it read the line.
    bool sendLine(const std::string &jsonLine);

    bool isRunning() const noexcept;
    std::optional<BridgeCrashInfo> lastCrash() const;

    // Abruptly terminates the child process without graceful shutdown to test crash isolation.
    void killForTest();

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};
} // namespace deejai
