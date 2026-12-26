#pragma once

#include "AgentLink.h"
#include "SongAnalyses.h"
#include "Transport.h"

#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace deejai::chat::test
{
using Names = std::vector<std::string>;

constexpr int rate = 48000;
const agent::Error noConnection{agent::ErrorCode::NoConnection, "Sem internet.", "Confira a conexão.", ""};

struct Playhead final : Transport
{
    Status now{State::stopped, 0, rate, true};

    std::optional<CommandError> play() override
    {
        now.state = State::playing;
        return {};
    }
    std::optional<CommandError> pause() override
    {
        now.state = State::paused;
        return {};
    }
    std::optional<CommandError> stop() override
    {
        now = {State::stopped, 0, rate, true};
        return {};
    }
    std::optional<CommandError> seek(std::int64_t sample) override
    {
        now.sample = sample;
        return {};
    }
    Status status() const override
    {
        return now;
    }
};

struct NoAnalyses final : SongAnalyses
{
    Status read(const Id &, const std::optional<Range> &) const override
    {
        return {};
    }
};

// Keeps what it is asked for. The test answers, at the moment that it wants, also after the request is gone.
struct Agent final : agent::AgentLink
{
    Names texts;
    std::vector<Done> accepting, interrupting;
    // Refuses each text before prompt() returns. The real one never does, but nothing may break if it did.
    std::optional<agent::Error> refusesAtOnce{};

    void onEvent(EventCallback) override
    {
    }
    void status(agent::AgentKind, StatusDone) override
    {
    }
    void start(agent::AgentKind, const agent::McpTarget &, Done) override
    {
    }
    void prompt(const std::string &text, Done done) override
    {
        texts.push_back(text);
        if (refusesAtOnce)
            return done(refusesAtOnce);
        accepting.push_back(std::move(done));
    }
    void interrupt(Done done) override
    {
        interrupting.push_back(std::move(done));
    }
    void stop(Done) override
    {
    }
};
} // namespace deejai::chat::test
