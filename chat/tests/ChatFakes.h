#pragma once

#include "AgentLink.h"
#include "SongAnalyses.h"
#include "Transport.h"

#include <functional>
#include <optional>
#include <stdexcept>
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
//
// Only one conversation is open at a time, as in the real one: start() takes the place of another without telling its
// end, and stop() tells it.
struct Agent final : agent::AgentLink
{
    using Kind = agent::AgentKind;
    struct Question
    {
        Kind kind;
        std::string configDir;
        StatusDone done;
    };
    struct Start
    {
        Kind kind;
        std::string configDir;
        agent::McpTarget target;
    };

    struct ModelsQuestion
    {
        Kind kind;
        std::string configDir;
        ModelsDone done;
    };

    Names texts;
    // What each text asked for.
    std::vector<agent::ModelChoice> choices;
    // Who had the conversation when each text came. Nobody when none was open.
    std::vector<std::optional<Kind>> readers;
    std::vector<Done> accepting, interrupting;
    // Refuses each text before prompt() returns. The real one never does, but nothing may break if it did.
    std::optional<agent::Error> refusesAtOnce{};

    // The questions that wait for an answer, and all the kinds asked so far.
    std::vector<Question> questions;
    std::vector<Kind> asked;
    // The same for the models. A list that is empty stands for a program that does not say.
    std::vector<ModelsQuestion> modelQuestions;
    std::vector<agent::Model> claudeModels, codexModels, openRouterModels;
    // What settle() answers.
    agent::AgentStatus claude{Kind::Claude, true, true, {}}, codex{Kind::Codex, true, true, {}};
    // Most people have no key of it.
    agent::AgentStatus openRouter{Kind::OpenRouter, true, false, {}};
    std::optional<agent::Error> doesNotOpen{};

    std::vector<Start> starts;
    std::optional<Start> conversation{};

    const agent::AgentStatus &statusOf(Kind kind) const
    {
        return kind == Kind::Claude ? claude : kind == Kind::Codex ? codex : openRouter;
    }
    // Answers what the chat asked about the agents and the conversations, and what it asks for because of that.
    void settle()
    {
        for (int round = 0; !questions.empty() || !modelQuestions.empty() || !waiting.empty(); ++round)
        {
            if (round == 100)
                throw std::runtime_error("The chat never stops asking.");
            for (auto &[kind, configDir, done] : std::exchange(questions, {}))
                done(statusOf(kind));
            for (auto &[kind, configDir, done] : std::exchange(modelQuestions, {}))
                done(kind == Kind::Claude ? claudeModels : kind == Kind::Codex ? codexModels : openRouterModels);
            for (auto &answer : std::exchange(waiting, {}))
                answer();
        }
    }
    // To whoever listens to it.
    void say(const agent::Event &event)
    {
        tell(event);
    }
    // The program of the agent is gone.
    void crash()
    {
        conversation.reset();
        tell(agent::SessionEnded{agent::SessionEnded::Reason::Crashed});
    }

    void onEvent(EventCallback callback) override
    {
        tell = std::move(callback);
    }
    void status(Kind kind, StatusDone done) override
    {
        status(kind, "", std::move(done));
    }
    void status(Kind kind, const std::string &configDir, StatusDone done) override
    {
        asked.push_back(kind);
        questions.push_back({kind, configDir, std::move(done)});
    }
    void models(Kind kind, ModelsDone done) override
    {
        models(kind, "", std::move(done));
    }
    void models(Kind kind, const std::string &configDir, ModelsDone done) override
    {
        modelQuestions.push_back({kind, configDir, std::move(done)});
    }
    void start(Kind kind, const agent::McpTarget &target, Done done) override
    {
        start(kind, "", target, std::move(done));
    }
    void start(Kind kind, const std::string &configDir, const agent::McpTarget &target, Done done) override
    {
        starts.push_back({kind, configDir, target});
        conversation.reset();
        waiting.push_back([this, mine = starts.size(), done = std::move(done)] {
            if (mine != starts.size())
                return done(agent::Error{agent::ErrorCode::AgentError, "Outra conversa tomou o lugar desta.", "", ""});
            if (!doesNotOpen)
                conversation = starts.back();
            done(doesNotOpen);
        });
    }
    void prompt(const std::string &text, const agent::ModelChoice &choice, Done done) override
    {
        choices.push_back(choice);
        texts.push_back(text);
        readers.push_back(conversation ? std::optional(conversation->kind) : std::nullopt);
        if (refusesAtOnce)
            return done(refusesAtOnce);
        accepting.push_back(std::move(done));
    }
    void interrupt(Done done) override
    {
        interrupting.push_back(std::move(done));
    }
    void stop(Done done) override
    {
        waiting.push_back([this, mine = starts.size(), done = std::move(done)] {
            if (mine == starts.size() && std::exchange(conversation, std::nullopt))
                tell(agent::SessionEnded{agent::SessionEnded::Reason::Requested});
            if (done)
                done({});
        });
    }

  private:
    EventCallback tell = [](const agent::Event &) {};
    std::vector<std::function<void()>> waiting;
};
} // namespace deejai::chat::test
