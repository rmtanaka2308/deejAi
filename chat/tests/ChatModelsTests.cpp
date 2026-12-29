// RF-10, RF-11 (#463). Which model and effort each request asks for, and what happens when the agent does not take
// them.
#include "ChatConversation.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::chat::test;
using State = chat::Turn::State;
using Action = chat::Problem::Action;
using Actions = std::vector<Action>;
using Kind = agent::AgentKind;
using Choice = agent::ModelChoice;
using chat::Preferences;

constexpr auto claude = chat::Agent::Claude, codex = chat::Agent::Codex;
const chat::ChosenModel sonnet{"sonnet", "Sonnet 5.6"}, sol{"gpt-6.1-sol", "GPT-6.1 Sol"};
const agent::Error refused{agent::ErrorCode::ModelRefused, "A sua conta não pode usar este modelo agora.",
                           "Escolha outro.", ""};

std::vector<agent::Model> claudeList()
{
    using enum agent::Effort;
    return {{"opus", "Opus 5.6", {Low, Medium, High, VeryHigh, Max}, true, false},
            {"sonnet", "Sonnet 5.6", {Low, Medium, High}, false, false},
            {"haiku-old", "Haiku 4.5", {}, false, true}};
}
Preferences chose(chat::ChosenModel model, std::optional<chat::Effort> effort = {})
{
    Preferences preferences{claude};
    preferences.claude = {std::move(model), effort};
    return preferences;
}

// As the app opens, but with agents that say their models.
struct Talk : Conversation
{
    explicit Talk(const Preferences &preferences = {claude}) : Conversation(preferences)
    {
        agent.claudeModels = claudeList();
        agent.codexModels = {{"gpt-6.1-sol", "GPT-6.1 Sol", {agent::Effort::High}, true, false}};
        client.checkAgents();
        agent.settle();
    }
    chat::AgentStatus status(chat::Agent which = claude) const
    {
        const auto agents = client.state().agents;
        const auto found = std::ranges::find(agents, which, &chat::AgentStatus::agent);
        REQUIRE(found != agents.end());
        return *found;
    }
    void ask(const std::string &text)
    {
        const auto error = client.send({chat::Words{text}});
        INFO((error ? error->message : ""));
        REQUIRE_FALSE(error);
        agent.settle();
        client.tick();
    }
    void choose(const std::optional<std::string> &model, std::optional<chat::Effort> effort = {},
                chat::Agent which = claude)
    {
        const auto error = client.chooseModel(which, model, effort);
        INFO((error ? error->message : ""));
        REQUIRE_FALSE(error);
        agent.settle();
    }
};
} // namespace

TEST_CASE("The page gets the models of each agent in the order of the agent, with the default at first",
          "[chat_models]")
{
    using enum chat::Effort;
    Talk talk;
    const auto status = talk.status();
    CHECK(status.models ==
          std::vector<chat::Model>{{"opus", "Opus 5.6", {Low, Medium, High, VeryHigh, Max}, true, false},
                                   {"sonnet", "Sonnet 5.6", {Low, Medium, High}, false, false},
                                   {"haiku-old", "Haiku 4.5", {}, false, true}});
    CHECK_FALSE(status.model);
    CHECK_FALSE(status.effort);
    CHECK_FALSE(status.modelProblem);
    REQUIRE(talk.status(codex).models.size() == 1);
    CHECK(talk.status(codex).models.front().id == "gpt-6.1-sol");
}

TEST_CASE("The list is asked only of an agent that is ready, and the first request does not wait for it",
          "[chat_models]")
{
    Talk talk;
    talk.agent.codex = {Kind::Codex, true, false, {}};
    talk.client.checkAgents();
    CHECK(talk.agent.modelQuestions.empty());
    for (auto &[kind, configDir, done] : std::exchange(talk.agent.questions, {}))
        done(kind == Kind::Claude ? talk.agent.claude : talk.agent.codex);
    REQUIRE(talk.agent.modelQuestions.size() == 1);
    const auto question = std::exchange(talk.agent.modelQuestions, {}).front();
    CHECK(question.kind == Kind::Claude);

    CHECK_FALSE(talk.client.state().blocked);
    talk.ask("Ajusta a fila");
    CHECK(talk.agent.texts.size() == 1);
    CHECK(talk.turn().state == State::Working);
    question.done(claudeList());
    CHECK(talk.status().models.size() == 3);
    CHECK(talk.turn().state == State::Working);
}

TEST_CASE("A list that comes after another check does not count", "[chat_models]")
{
    Talk talk;
    const auto check = [&] {
        talk.client.checkAgents();
        for (auto &[kind, configDir, done] : std::exchange(talk.agent.questions, {}))
            done(kind == Kind::Claude ? talk.agent.claude : talk.agent.codex);
        return std::exchange(talk.agent.modelQuestions, {});
    };
    const auto earlier = check();
    const auto now = check();
    REQUIRE(earlier.size() == 2);
    REQUIRE(now.size() == 2);
    for (const auto &[kind, configDir, done] : now)
        done(claudeList());
    for (const auto &[kind, configDir, done] : earlier)
        done({});
    CHECK(talk.status().models.size() == 3);
}

TEST_CASE("A choice counts from the next request on, in the same conversation", "[chat_models]")
{
    Talk talk;
    talk.begin(false);
    talk.choose("sonnet", chat::Effort::High);
    CHECK(talk.status().model == sonnet);
    CHECK(talk.status().effort == chat::Effort::High);
    // The one in progress goes on as it was.
    CHECK(talk.turn().state == State::Working);
    CHECK(talk.agent.choices == std::vector{Choice{}});
    CHECK(talk.agent.interrupting.empty());
    talk.finish();

    talk.ask("Outra coisa");
    CHECK(talk.agent.choices.back() == Choice{"sonnet", agent::Effort::High});
    CHECK(talk.agent.starts.size() == 1);
    CHECK(talk.client.state().turns.size() == 2);
    talk.finish();

    talk.choose({});
    CHECK_FALSE(talk.status().model);
    CHECK_FALSE(talk.status().effort);
    talk.ask("Mais uma");
    CHECK(talk.agent.choices.back() == Choice{});
    CHECK(talk.agent.starts.size() == 1);
}

TEST_CASE("A request that still waits for the conversation keeps the choice of when it was sent", "[chat_models]")
{
    Talk talk;
    REQUIRE_FALSE(talk.client.chooseModel(claude, "sonnet", {}));
    REQUIRE_FALSE(talk.client.send({chat::Words{"Ajusta a fila"}}));
    REQUIRE(talk.agent.texts.empty());
    REQUIRE_FALSE(talk.client.chooseModel(claude, "opus", {}));
    talk.agent.settle();
    talk.client.tick();
    CHECK(talk.agent.choices == std::vector{Choice{"sonnet", {}}});
}

TEST_CASE("While the agent changes the model the request is in progress, and stopping it does not wait",
          "[chat_models]")
{
    Talk talk;
    talk.choose("sonnet");
    talk.ask("Ajusta a fila");
    // The agent only takes the text after the model changed, which can take half a minute.
    REQUIRE(talk.agent.accepting.size() == 1);
    CHECK(talk.turn().state == State::Working);
    CHECK(talk.client.state().blocked);

    REQUIRE_FALSE(talk.client.stop(talk.turn().id));
    CHECK(talk.turn().state == State::Stopped);
    CHECK_FALSE(talk.client.state().blocked);
    CHECK(talk.agent.interrupting.size() == 1);

    // The next one goes only when the agent is free of the first.
    talk.ask("Outra coisa");
    CHECK(talk.agent.texts.size() == 1);
    CHECK(talk.client.state().turns.back().state == State::Working);
    talk.agent.accepting.front()({});
    talk.client.agentSaid(agent::TurnCompleted{"", true});
    talk.client.tick();
    CHECK(talk.agent.texts.size() == 2);
}

TEST_CASE("Each agent keeps its own choice, also for the next time that the app opens", "[chat_models]")
{
    Talk talk;
    talk.choose("sonnet", chat::Effort::Low);
    auto expected = chose(sonnet, chat::Effort::Low);
    CHECK(talk.saved == std::vector{expected});
    talk.begin(false);
    talk.finish();

    // Another agent, in one step: as chooseAgent(), it does not know what was said to the first one.
    talk.choose("gpt-6.1-sol", chat::Effort::High, codex);
    CHECK(talk.client.state().agent == codex);
    CHECK(talk.client.state().turns.empty());
    expected.agent = codex;
    expected.codex = {sol, chat::Effort::High};
    CHECK(talk.saved.back() == expected);
    talk.ask("Ajusta a fila");
    CHECK(talk.agent.choices.back() == Choice{"gpt-6.1-sol", agent::Effort::High});
    CHECK(talk.agent.readers.back() == Kind::Codex);
    talk.finish();

    REQUIRE_FALSE(talk.client.chooseAgent(claude));
    CHECK(talk.status().model == sonnet);
    CHECK(talk.status().effort == chat::Effort::Low);

    Talk again{talk.saved.back()};
    CHECK(again.status().model == sonnet);
    CHECK(again.status(codex).model == sol);
    again.ask("Ajusta a fila");
    CHECK(again.agent.choices == std::vector{Choice{"sonnet", agent::Effort::Low}});
}

TEST_CASE("Without a list there is only the default, and the choice of before still counts", "[chat_models]")
{
    Talk talk{chose(sonnet, chat::Effort::High)};
    talk.agent.claudeModels.clear();
    talk.client.checkAgents();
    talk.agent.settle();
    const auto status = talk.status();
    CHECK(status.ready);
    CHECK(status.models.empty());
    CHECK(status.model == sonnet);
    CHECK_FALSE(status.modelProblem);
    talk.ask("Ajusta a fila");
    CHECK(talk.agent.choices == std::vector{Choice{"sonnet", agent::Effort::High}});
    talk.finish();

    CHECK(talk.client.chooseModel(claude, "opus", {}));
    CHECK(talk.client.chooseModel(claude, {}, chat::Effort::Low));
    CHECK(talk.status().model == sonnet);
    talk.choose({});
    CHECK_FALSE(talk.status().model);
}

TEST_CASE("What the agent does not offer is refused and changes nothing", "[chat_models]")
{
    Talk talk;
    talk.choose("sonnet", chat::Effort::High);
    const auto saves = talk.saved.size();
    for (const auto &[model, effort] : {std::pair<std::optional<std::string>, std::optional<chat::Effort>>{"nada", {}},
                                        {"", {}},
                                        {"sonnet", chat::Effort::Max},
                                        {"haiku-old", chat::Effort::Low}})
    {
        const auto error = talk.client.chooseModel(claude, model, effort);
        REQUIRE(error);
        CHECK_FALSE(error->message.empty());
    }
    CHECK(talk.status().model == sonnet);
    CHECK(talk.status().effort == chat::Effort::High);
    CHECK(talk.saved.size() == saves);
    // The default takes the efforts of the model that it stands for.
    talk.choose({}, chat::Effort::Max);
    CHECK(talk.status().effort == chat::Effort::Max);
}

TEST_CASE("A model that the agent no longer offers blocks the requests until the person chooses again", "[chat_models]")
{
    Talk talk{chose({"velho", "Opus 4"}, chat::Effort::High)};
    const auto problem = talk.status().modelProblem;
    REQUIRE(problem);
    CHECK(problem->text == "O modelo Opus 4 não está mais disponível no Claude Code.");
    CHECK(problem->hint == "Escolha outro modelo ou volte ao padrão.");
    CHECK(problem->actions == Actions{Action::ChooseModel});
    CHECK(talk.status().ready);
    CHECK(talk.client.state().blocked == "O modelo Opus 4 não está mais disponível. Escolha outro para continuar.");
    // Refused, so what the person wrote stays in the field.
    CHECK(talk.client.send({chat::Words{"Ajusta a fila"}}));
    CHECK(talk.agent.texts.empty());
    CHECK(talk.client.state().turns.empty());
    // Nobody changes the choice of the person without asking.
    CHECK(talk.saved.empty());

    talk.choose({});
    CHECK_FALSE(talk.status().modelProblem);
    CHECK_FALSE(talk.client.state().blocked);
    talk.ask("Ajusta a fila");
    CHECK(talk.agent.choices == std::vector{Choice{}});
}

TEST_CASE("An effort that the model no longer takes goes back to its default", "[chat_models]")
{
    Talk talk{chose(sonnet, chat::Effort::Max)};
    CHECK_FALSE(talk.status().modelProblem);
    CHECK_FALSE(talk.status().effort);
    talk.ask("Ajusta a fila");
    CHECK(talk.agent.choices == std::vector{Choice{"sonnet", {}}});
}

TEST_CASE("A model that the account refuses fails the request, which goes again with the default", "[chat_models]")
{
    // The program may refuse it before the text goes, or the service after.
    const bool before = GENERATE(true, false);
    CAPTURE(before);
    Talk talk;
    talk.choose("sonnet");
    talk.ask("Ajusta a fila");
    REQUIRE(talk.agent.accepting.size() == 1);
    talk.agent.accepting.front()(before ? std::optional(refused) : std::nullopt);
    if (!before)
        talk.client.agentSaid(agent::Failed{refused});

    const auto failed = talk.turn();
    REQUIRE(failed.state == State::Failed);
    REQUIRE(failed.problem);
    CHECK(failed.problem->text == refused.message);
    CHECK(failed.problem->actions == Actions{Action::ChooseModel, Action::SendAgain});
    CHECK(failed.problem->code == chat::Problem::Code::ModelRefused);
    CHECK(failed.request == std::vector<chat::Piece>{chat::Words{"Ajusta a fila"}});
    // It is about the model, and not about the agent.
    CHECK(talk.status().ready);
    CHECK_FALSE(talk.client.state().blocked);

    talk.choose({});
    REQUIRE_FALSE(talk.client.sendAgain(failed.id));
    talk.agent.settle();
    talk.client.tick();
    CHECK(talk.agent.choices.back() == Choice{});
    CHECK(talk.agent.starts.size() == 1);
}
