#include "BridgeProcess.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <csignal>
#include <cstdlib>
#endif

namespace
{
using namespace deejai;

// stop() runs on the message thread, which also draws the screen. A second is about how long an app can
// stay still before it looks stuck, and it is twice what the bridge gives the agent to leave (500 ms).
constexpr int kStopLimitMs = 1000;
// How late a busy machine may be to end the processes and wake the test. It is not part of the limit.
constexpr int kBusyMachineMs = 2000;

constexpr const char *kSessionToken = "fake-session-token-5f0c2a";

// Returns as soon as the condition holds; the limit only ends a test that already failed.
bool waitUntil(const std::function<bool()> &condition, int limitMs = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limitMs);
    while (!condition())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        juce::Thread::sleep(10);
    }
    return true;
}

// Changes the environment that the processes started by the test inherit.
class ScopedEnvironment
{
  public:
    ScopedEnvironment(juce::String name, const juce::String &value)
        : name_(std::move(name)), previous_(juce::SystemStats::getEnvironmentVariable(name_, {}))
    {
        set(value);
    }
    ~ScopedEnvironment()
    {
        set(previous_);
    }
    ScopedEnvironment(const ScopedEnvironment &) = delete;
    ScopedEnvironment &operator=(const ScopedEnvironment &) = delete;

  private:
    void set(const juce::String &value) const
    {
#if JUCE_WINDOWS
        SetEnvironmentVariableW(name_.toWideCharPointer(), value.isEmpty() ? nullptr : value.toWideCharPointer());
#else
        if (value.isEmpty())
            unsetenv(name_.toRawUTF8());
        else
            setenv(name_.toRawUTF8(), value.toRawUTF8(), 1);
#endif
    }

    juce::String name_;
    juce::String previous_;
};

// One process started by the test, followed by handle or pid and never by name: real agents may be
// running on this computer.
class OwnProcess
{
  public:
    explicit OwnProcess(int pid) : pid_(pid)
    {
#if JUCE_WINDOWS
        // Holding the handle also keeps Windows from giving the pid to another process.
        handle_ = OpenProcess(SYNCHRONIZE | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
#endif
    }
    ~OwnProcess()
    {
        // Only a failed test gets here with the process still running.
#if JUCE_WINDOWS
        if (isAlive())
            TerminateProcess(handle_, 1);
        if (handle_ != nullptr)
            CloseHandle(handle_);
#else
        if (isAlive())
            ::kill(pid_, SIGKILL);
#endif
    }
    OwnProcess(const OwnProcess &) = delete;
    OwnProcess &operator=(const OwnProcess &) = delete;

    bool isAlive() const
    {
#if JUCE_WINDOWS
        return handle_ != nullptr && WaitForSingleObject(handle_, 0) == WAIT_TIMEOUT;
#else
        // A dead process that nobody has collected yet is still listed, in state Z.
        const auto stat = juce::File("/proc/" + juce::String(pid_) + "/stat").loadFileAsString();
        return stat.isNotEmpty() && !stat.fromLastOccurrenceOf(")", false, false).trimStart().startsWithChar('Z');
#endif
    }

  private:
    int pid_;
#if JUCE_WINDOWS
    HANDLE handle_ = nullptr;
#endif
};

struct AgentTree
{
    std::unique_ptr<OwnProcess> bridge;
    std::unique_ptr<OwnProcess> agent;
    std::unique_ptr<OwnProcess> child;
};

// A temporary folder that only this test uses, so everything found in it was left by the bridge.
class Scene
{
  public:
    explicit Scene(const juce::String &agentExit = {})
    {
        REQUIRE(outside_.createDirectory().wasOk());
        REQUIRE(temporary_.createDirectory().wasOk());
        for (const auto *name : {"TEMP", "TMP", "TMPDIR"})
            environment_.push_back(std::make_unique<ScopedEnvironment>(name, temporary_.getFullPathName()));
        environment_.push_back(std::make_unique<ScopedEnvironment>("FAKE_AGENT_TREE", tree_.getFullPathName()));
        environment_.push_back(std::make_unique<ScopedEnvironment>("FAKE_AGENT_EXIT", agentExit));
    }
    ~Scene()
    {
        environment_.clear();
        // The processes are gone by now, but Windows may take a moment to let go of their folders.
        waitUntil([&] { return outside_.deleteRecursively(); });
    }

    // Waits until the fake agent says who it is, who started it and what it started.
    AgentTree waitForAgent() const
    {
        juce::var report;
        REQUIRE(waitUntil(
            [&] {
                report = juce::JSON::parse(tree_);
                return static_cast<int>(report["child"]) > 0;
            },
            10000));
        const auto follow = [&](const char *name) {
            return std::make_unique<OwnProcess>(static_cast<int>(report[name]));
        };
        AgentTree tree{follow("bridge"), follow("agent"), follow("child")};
        REQUIRE(tree.bridge->isAlive());
        REQUIRE(tree.agent->isAlive());
        REQUIRE(tree.child->isAlive());
        return tree;
    }

    bool agentStarted() const
    {
        return tree_.existsAsFile();
    }

    juce::StringArray filesWithToken() const
    {
        juce::StringArray found;
        for (const auto &entry : juce::RangedDirectoryIterator(temporary_, true, "*", juce::File::findFiles))
            if (entry.getFile().loadFileAsString().contains(kSessionToken))
                found.add(entry.getFile().getFileName());
        return found;
    }

  private:
    juce::File outside_ = juce::File::getSpecialLocation(juce::File::tempDirectory)
                              .getChildFile("deejai-shutdown-test-" + juce::Uuid().toDashedString());
    juce::File temporary_ = outside_.getChildFile("temp");
    juce::File tree_ = outside_.getChildFile("tree.json");
    std::vector<std::unique_ptr<ScopedEnvironment>> environment_;
};

std::string startRequest()
{
    const auto quoted = [](const char *text) {
        return "\"" + juce::JSON::escapeString(juce::String::fromUTF8(text)) + "\"";
    };
    return (R"({"id":"start","op":"start","agent":"claude","mcp":{"url":"http://127.0.0.1:9/mcp","token":)" +
            quoted(kSessionToken) + R"(},"options":{"command":)" + quoted(NODE_EXECUTABLE_PATH) +
            R"(,"commandArgsPrefix":[)" + quoted(FAKE_AGENT_SCRIPT_PATH) + "]}}")
        .toStdString();
}

// The token first, with no waiting: it must not be readable even for a moment after the end.
void checkNothingIsLeft(const Scene &scene, const AgentTree &tree)
{
    CHECK(scene.filesWithToken().joinIntoString(", ").toStdString() == "");
    CHECK(waitUntil([&] { return !tree.bridge->isAlive(); }));
    CHECK(waitUntil([&] { return !tree.agent->isAlive(); }));
    CHECK(waitUntil([&] { return !tree.child->isAlive(); }));
}

long long millisecondsToStop(BridgeProcess &bridge)
{
    const auto begin = std::chrono::steady_clock::now();
    bridge.stop();
    return std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - begin).count();
}

TEST_CASE("Stopping the bridge leaves no process and no token, whatever the agent does", "[bridge][shutdown]")
{
    const std::string agentExit = GENERATE("normal", "slow", "ignore");
    CAPTURE(agentExit);
    const Scene scene{agentExit};
    auto bridge =
        std::make_unique<BridgeProcess>(BridgeProcessConfig{NODE_EXECUTABLE_PATH, BRIDGE_PROCESS_SCRIPT_PATH});
    REQUIRE(bridge->start());
    REQUIRE(bridge->sendLine(startRequest()));
    const auto tree = scene.waitForAgent();

    CHECK(millisecondsToStop(*bridge) < kStopLimitMs + kBusyMachineMs);
    CHECK_FALSE(bridge->isRunning());
    // Nothing may still be using it, whatever the processes are doing.
    bridge.reset();
    checkNothingIsLeft(scene, tree);
}

TEST_CASE("A bridge that stopped reacting does not hold the app when it stops", "[bridge][shutdown]")
{
    const Scene scene{"ignore"};
    BridgeProcess bridge({NODE_EXECUTABLE_PATH, STUCK_BRIDGE_SCRIPT_PATH});
    REQUIRE(bridge.start());
    const auto tree = scene.waitForAgent();

    CHECK(millisecondsToStop(bridge) < kStopLimitMs + kBusyMachineMs);
    CHECK_FALSE(bridge.isRunning());
    checkNothingIsLeft(scene, tree);
}

TEST_CASE("A bridge killed by force takes the agent and what it started", "[bridge][shutdown]")
{
    const Scene scene{"ignore"};
    std::atomic<bool> crashReported{false};
    BridgeProcess bridge({NODE_EXECUTABLE_PATH, BRIDGE_PROCESS_SCRIPT_PATH});
    bridge.onCrash([&](const std::string &) { crashReported.store(true); });
    REQUIRE(bridge.start());
    REQUIRE(bridge.sendLine(startRequest()));
    const auto tree = scene.waitForAgent();

    bridge.killForTest();
    CHECK(waitUntil([&] { return crashReported.load(); }));
    checkNothingIsLeft(scene, tree);
}

TEST_CASE("A bridge that cannot be tied to the app does not open, and the person knows why", "[bridge][shutdown]")
{
    const Scene scene;
    // No system accepts this one.
    const ScopedEnvironment pid{"FAKE_BRIDGE_PID", "0"};
    std::string event;
    BridgeProcess bridge({NODE_EXECUTABLE_PATH, STUCK_BRIDGE_SCRIPT_PATH});
    bridge.onEvent([&](const std::string &line) { event = line; });

    CHECK_FALSE(bridge.start());
    CHECK_FALSE(bridge.isRunning());
    REQUIRE(bridge.lastCrash().has_value());
    CHECK(bridge.lastCrash()->code == "bridge_not_contained");
    const auto parsed = juce::JSON::parse(juce::String::fromUTF8(event.c_str()));
    CHECK(parsed["type"].toString() == "error");
    CHECK(parsed["error"]["message"].toString().isNotEmpty());
    CHECK_FALSE(scene.agentStarted());
}

// Not a test: the next one runs it in another process, to be the app that crashes.
TEST_CASE("Hosts a bridge until it is killed", "[.crashing-app]")
{
    BridgeProcess bridge({NODE_EXECUTABLE_PATH, BRIDGE_PROCESS_SCRIPT_PATH});
    REQUIRE(bridge.start());
    REQUIRE(bridge.sendLine(startRequest()));
    // Only cleans up after a failed test.
    juce::Thread::sleep(60000);
}

TEST_CASE("An app that crashes takes the bridge, the agent and what it started", "[bridge][shutdown]")
{
    const Scene scene{"ignore"};
    juce::ChildProcess app;
    REQUIRE(app.start(juce::StringArray{
        juce::File::getSpecialLocation(juce::File::currentExecutableFile).getFullPathName(), "[.crashing-app]"}));
    const auto tree = scene.waitForAgent();

    REQUIRE(app.kill());
    REQUIRE(waitUntil([&] { return !app.isRunning(); }));
    checkNothingIsLeft(scene, tree);
}

// The app side of a bridge that stops reading right after it opens.
class PausedBridge
{
  public:
    explicit PausedBridge(int stalledTimeoutMs = BridgeProcessConfig{}.stalledTimeoutMs)
        : bridge(makeConfig(stalledTimeoutMs))
    {
        bridge.onCrash([this](const std::string &) { crashReported.store(true); });
        bridge.onEvent([this](const std::string &line) { readEvent(line); });
        REQUIRE(bridge.start());
        REQUIRE(waitUntil([this] { return pid_.load() > 0; }));
        process = std::make_unique<OwnProcess>(pid_.load());
        REQUIRE(process->isAlive());
    }
    ~PausedBridge()
    {
        bridge.stop();
        resume_.deleteFile();
    }

    void startReading() const
    {
        REQUIRE(resume_.create().wasOk());
    }

    // The ids in the order they arrived, with a mark on the lines that did not arrive whole.
    std::string received()
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        return received_;
    }

  private:
    static BridgeProcessConfig makeConfig(int stalledTimeoutMs)
    {
        BridgeProcessConfig config{NODE_EXECUTABLE_PATH, PAUSED_BRIDGE_SCRIPT_PATH};
        config.stalledTimeoutMs = stalledTimeoutMs;
        return config;
    }

    void readEvent(const std::string &line)
    {
        const auto event = juce::JSON::parse(juce::String::fromUTF8(line.c_str()));
        if (event.hasProperty("pid"))
            pid_.store(static_cast<int>(event["pid"]));
        if (!event.hasProperty("received"))
            return;
        const std::lock_guard<std::mutex> lock(mutex_);
        received_ += event["received"].toString().toStdString() + (static_cast<bool>(event["whole"]) ? " " : "! ");
    }

    juce::File resume_ = juce::File::getSpecialLocation(juce::File::tempDirectory)
                             .getChildFile("deejai-resume-" + juce::Uuid().toDashedString());
    ScopedEnvironment environment_{"FAKE_BRIDGE_RESUME", resume_.getFullPathName()};
    std::atomic<int> pid_{0};
    std::mutex mutex_;
    std::string received_;

  public:
    std::atomic<bool> crashReported{false};
    BridgeProcess bridge;
    std::unique_ptr<OwnProcess> process;
};

constexpr std::size_t kMegabyte = 1024 * 1024;

std::string numberedLine(int id, std::size_t size)
{
    return "{\"id\":" + std::to_string(id) + ",\"size\":" + std::to_string(size) + ",\"text\":\"" +
           std::string(size, static_cast<char>('a' + id)) + "\"}";
}

TEST_CASE("A bridge that stopped reading never holds who sends, nor the app when it stops", "[bridge][send]")
{
    PausedBridge paused;
    const auto line = numberedLine(0, kMegabyte);
    std::size_t accepted = 0;
    long long slowestMs = 0;
    bool refused = false;
    // Far beyond the limit, only to end if nothing is ever refused.
    while (!refused && accepted < 4 * BridgeProcess::maxWaitingBytes)
    {
        const auto begin = std::chrono::steady_clock::now();
        refused = !paused.bridge.sendLine(line);
        const auto elapsed = std::chrono::steady_clock::now() - begin;
        slowestMs = std::max<long long>(slowestMs,
                                        std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
        if (!refused)
            accepted += line.size();
    }

    CHECK(slowestMs < kBusyMachineMs);
    CHECK(refused);
    // The whole limit is usable. The system also holds some of it, much less than the limit.
    CHECK(accepted + line.size() >= BridgeProcess::maxWaitingBytes);
    CHECK(accepted < 2 * BridgeProcess::maxWaitingBytes);
    // Refusing a line is not a crash: the bridge may still go on.
    CHECK(paused.bridge.isRunning());

    CHECK(millisecondsToStop(paused.bridge) < kStopLimitMs + kBusyMachineMs);
    CHECK_FALSE(paused.bridge.isRunning());
    CHECK_FALSE(paused.bridge.sendLine(line));
    CHECK(waitUntil([&] { return !paused.process->isAlive(); }));
}

TEST_CASE("Lines sent while the bridge was not reading arrive whole and in order", "[bridge][send]")
{
    PausedBridge paused;
    // Small lines between lines larger than what the system holds.
    const std::vector<std::size_t> sizes{10, 3 * kMegabyte, 20, kMegabyte / 2, 0, 2 * kMegabyte, 30};
    std::string expected;
    for (std::size_t id = 0; id < sizes.size(); ++id)
    {
        CAPTURE(id);
        CHECK(paused.bridge.sendLine(numberedLine(static_cast<int>(id), sizes[id])));
        expected += std::to_string(id) + " ";
    }
    // Refused whole: it must not leave a piece in the way of the next one.
    CHECK_FALSE(paused.bridge.sendLine(std::string(BridgeProcess::maxWaitingBytes, 'x')));
    CHECK(paused.received().empty());

    paused.startReading();
    waitUntil([&] { return paused.received().size() >= expected.size(); });
    CHECK(paused.received() == expected);

    CHECK(paused.bridge.sendLine(numberedLine(7, 5)));
    CHECK(waitUntil([&] { return paused.received() == expected + "7 "; }));
}

TEST_CASE("Who sent is told when the bridge never takes the line", "[bridge][send]")
{
    const bool killed = GENERATE(false, true);
    CAPTURE(killed);
    // Short only where the test waits for it.
    PausedBridge paused{killed ? BridgeProcessConfig{}.stalledTimeoutMs : 300};
    REQUIRE(paused.bridge.sendLine(numberedLine(0, 3 * kMegabyte)));
    REQUIRE(paused.bridge.sendLine(numberedLine(1, kMegabyte)));
    if (killed)
        paused.bridge.killForTest();

    CHECK(waitUntil([&] { return paused.crashReported.load(); }));
    REQUIRE(paused.bridge.lastCrash().has_value());
    CHECK(paused.bridge.lastCrash()->code == "bridge_crashed");
    CHECK_FALSE(paused.bridge.isRunning());
    CHECK_FALSE(paused.bridge.sendLine("{}"));
    CHECK(waitUntil([&] { return !paused.process->isAlive(); }));
}
} // namespace
