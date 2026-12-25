#pragma once

#include "Json.h"

#include <juce_core/juce_core.h>

#include <chrono>
#include <cstddef>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <utility>

// What the tests of the server share: the thread that the tools run on, and a client.
namespace deejai::mcp::test
{
using namespace std::chrono_literals;
using Clock = std::chrono::steady_clock;

// Far more than anything here takes, because the computers of the CI are slow and shared.
inline constexpr auto kPatience = 30s;

// The part of the app that a tool runs on. The tools only run while it turns.
class MessageThread
{
  public:
    void post(std::function<void()> job)
    {
        const std::lock_guard lock(mutex_);
        jobs_.push_back(std::move(job));
    }
    bool isEmpty()
    {
        const std::lock_guard lock(mutex_);
        return jobs_.empty();
    }
    void turn()
    {
        for (;;)
        {
            std::function<void()> job;
            {
                const std::lock_guard lock(mutex_);
                if (jobs_.empty())
                    return;
                job = std::move(jobs_.front());
                jobs_.pop_front();
            }
            job();
        }
    }

  private:
    std::mutex mutex_;
    std::deque<std::function<void()>> jobs_;
};

struct Answer
{
    // 0 when the server closed the connection without one.
    int status = 0;
    std::string body;
    wire::Json json() const
    {
        return wire::parse(body);
    }
    // What the agent reads. An error of the protocol has none.
    std::string text() const
    {
        return json()["result"]["content"].array().at(0)["text"].str();
    }
    bool isToolError() const
    {
        return json()["result"]["isError"].boolean();
    }
    int errorCode() const
    {
        return static_cast<int>(json()["error"]["code"].number());
    }
};

// A client without manners: it sends exactly these bytes.
class Wire
{
  public:
    explicit Wire(int port)
    {
        connected_ = socket_.connect("127.0.0.1", port, 10000);
    }
    bool connected() const
    {
        return connected_;
    }
    bool send(const std::string &bytes)
    {
        return socket_.write(bytes.data(), static_cast<int>(bytes.size())) == static_cast<int>(bytes.size());
    }
    // Something came, which here is always the answer or the end.
    bool heard(std::chrono::milliseconds wait = 0ms)
    {
        return socket_.waitUntilReady(true, static_cast<int>(wait.count())) != 0;
    }
    // The server closed the connection. Seen without reading, because reading would let its answer go on.
    bool wasDropped()
    {
        for (const auto until = Clock::now() + kPatience; send("x"); std::this_thread::sleep_for(50ms))
            if (Clock::now() >= until)
                return false;
        return true;
    }
    Answer read()
    {
        std::string all;
        std::size_t head = std::string::npos, whole = std::string::npos;
        const auto until = Clock::now() + kPatience;
        while (all.size() < whole && Clock::now() < until)
        {
            const int ready = socket_.waitUntilReady(true, 50);
            if (ready == 0)
                continue;
            char bytes[4096];
            const int count = ready < 0 ? 0 : socket_.read(bytes, sizeof(bytes), false);
            if (count <= 0)
                return {};
            all.append(bytes, static_cast<std::size_t>(count));
            if (head == std::string::npos && (head = all.find("\r\n\r\n")) != std::string::npos)
                whole = head + 4 + std::stoul(all.substr(all.find("Content-Length: ") + 16));
        }
        if (all.size() < whole)
            return {};
        return {std::stoi(all.substr(9, 3)), all.substr(head + 4)};
    }

  private:
    juce::StreamingSocket socket_;
    bool connected_ = false;
};
} // namespace deejai::mcp::test
