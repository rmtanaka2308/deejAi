#pragma once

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
    bool start();
    // Stops any existing process and starts a fresh bridge process.
    bool restart();
    void stop();

    // Sends one newline-delimited JSON request to the bridge worker.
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
