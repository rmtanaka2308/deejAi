// RF-10, RF-11 (#599). OpenRouter as a third agent: the key of this computer, one account, and only free models.
#include "ChatConversation.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::chat::test;
using namespace std::chrono_literals;
using State = chat::Turn::State;
using Action = chat::Problem::Action;
using Kind = agent::AgentKind;
using Choice = agent::ModelChoice;
using chat::Preferences;

constexpr auto claude = chat::Agent::Claude, openRouter = chat::Agent::OpenRouter;
constexpr auto freeId = "deepseek/deepseek-chat-v3.1:free";

struct Talk : Conversation
{
    explicit Talk(const Preferences &preferences = {openRouter}, bool hasKey = true) : Conversation(preferences)
    {
        if (hasKey)
            agent.openRouter = {Kind::OpenRouter, true, true, {}};
        agent.openRouterModels = {{"openrouter/free", "Gratuito automático", {}, true, false},
                                  {freeId, "DeepSeek V3.1", {agent::Effort::High}, false, false},
                                  {"openai/gpt-5", "GPT-5", {agent::Effort::High}, false, false},
                                  {":free", "Sem nome", {}, false, false}};
        client.checkAgents();
        agent.settle();
    }
    chat::AgentStatus status() const
    {
        const auto agents = client.state().agents;
        const auto found = std::ranges::find(agents, openRouter, &chat::AgentStatus::agent);
        REQUIRE(found != agents.end());
        return *found;
    }
};

TEST_CASE("OpenRouter is one more account, and nobody uses it until the person chooses", "[chat_agents][openrouter]")
{
    const auto before = GENERATE(Preferences{}, Preferences{claude});
    Talk talk{before};
    const auto state = talk.client.state();
    CHECK(state.agent == before.agent);
    CHECK(state.activeAccountId != chat::kDefaultOpenRouterAccountId);
    CHECK(talk.saved.empty());
    REQUIRE(state.accounts.size() == 3);
    const auto &account = state.accounts.back();
    CHECK(account.id == chat::kDefaultOpenRouterAccountId);
    CHECK(account.agent == openRouter);
    CHECK(account.name == "OpenRouter");
    CHECK(account.folder.empty());
    CHECK(account.isDefault);
    CHECK(account.state == chat::AccountState::Connected);

    // Another agent that fails does not hand the request to it.
    if (before.agent)
    {
        talk.begin(false);
        talk.client.agentSaid(agent::Failed{{agent::ErrorCode::UsageLimitReached, "Limite.", "Espere.", ""}});
        talk.agent.settle();
        CHECK(talk.turn().problem->actions == std::vector{Action::SwitchAgent});
        CHECK(talk.client.state().agent == claude);
        CHECK(talk.agent.starts.size() == 1);
    }
}

TEST_CASE("OpenRouter has a single account without a folder, also in preferences edited by hand",
          "[chat_agents][openrouter]")
{
#ifdef _WIN32
    const std::string folder = "C:\\openrouter";
#else
    const std::string folder = "/openrouter";
#endif
    Talk talk;
    const auto refused = talk.client.addAccount(openRouter, "Outra", "#3b82f6", folder);
    REQUIRE(refused);
    CHECK(refused->message == "O OpenRouter usa uma conta só, com a chave deste computador.");
    CHECK(talk.client.updateAccount(chat::kDefaultOpenRouterAccountId, {.folder = folder}));
    CHECK(talk.client.removeAccount(chat::kDefaultOpenRouterAccountId));
    CHECK(talk.client.state().accounts.size() == 3);

    // Preferences of a version before it, and then with an account that should not exist.
    auto list = chat::defaultAccounts();
    std::erase_if(list, [](const chat::Account &account) { return account.agent == openRouter; });
    list.push_back({generateId(), openRouter, "Outra", "#3b82f6", folder, true, false});
    list.push_back({chat::kDefaultOpenRouterAccountId, openRouter, "Grátis", "#112233", folder, false, true});
    const auto accounts = chat::normalizeAccounts(list);
    REQUIRE(accounts.size() == 3);
    CHECK(accounts.back() ==
          chat::Account{chat::kDefaultOpenRouterAccountId, openRouter, "Grátis", "#112233", "", false, true});
}

TEST_CASE("Without the key OpenRouter says what is missing, and the other agents go on", "[chat_agents][openrouter]")
{
    Talk talk{{openRouter}, false};
    const auto problem = talk.status().problem;
    REQUIRE(problem);
    CHECK(problem->text == "Falta a chave do OpenRouter neste computador.");
    CHECK(problem->hint.find("OPENROUTER_API_KEY") != std::string::npos);
    CHECK(problem->code == chat::Problem::Code::NotLoggedIn);
    CHECK(problem->actions == std::vector{Action::CheckAgents});
    CHECK(talk.client.state().accounts.back().state == chat::AccountState::NotLoggedIn);
    CHECK(talk.client.state().blocked == "O OpenRouter não está pronto para conversar.");
    CHECK(talk.client.setAutoMode(true));
    CHECK_FALSE(talk.client.state().autoMode.on);
    CHECK(talk.agent.starts.empty());

    // There is no program to install, so it never asks for that.
    talk.agent.openRouter = {Kind::OpenRouter, false, false, {}};
    talk.client.checkAgents();
    talk.agent.settle();
    REQUIRE(talk.status().problem);
    CHECK(talk.status().problem->code == chat::Problem::Code::AgentError);

    REQUIRE_FALSE(talk.client.chooseAgent(claude));
    CHECK_FALSE(talk.client.state().blocked);
}

TEST_CASE("OpenRouter offers only free models, without effort, and keeps the choice", "[chat_agents][openrouter]")
{
    Talk talk{{claude}};
    CHECK(talk.status().models == std::vector<chat::Model>{{"openrouter/free", "Gratuito automático", {}, true, false},
                                                           {freeId, "DeepSeek V3.1", {}, false, false}});
    CHECK(talk.client.chooseModel(openRouter, "openai/gpt-5", {}));
    CHECK(talk.client.chooseModel(openRouter, freeId, chat::Effort::High));
    CHECK(talk.client.chooseModel(openRouter, {}, chat::Effort::High));
    CHECK(talk.client.state().agent == claude);
    CHECK(talk.saved.empty());

    REQUIRE_FALSE(talk.client.chooseModel(openRouter, freeId, {}));
    Preferences expected{openRouter};
    expected.openRouter.model = {freeId, "DeepSeek V3.1"};
    CHECK(talk.saved.back().agent == openRouter);
    CHECK(talk.saved.back().openRouter == expected.openRouter);
    CHECK(talk.saved.back().claude == Preferences::Choice{});
    CHECK(talk.saved.back().codex == Preferences::Choice{});

    Talk again{expected};
    again.begin(false);
    CHECK(again.agent.choices == std::vector{Choice{freeId, {}}});
    CHECK(again.agent.starts.back().configDir.empty());
}

TEST_CASE("A paid model in the preferences never reaches OpenRouter, even without a list", "[chat_agents][openrouter]")
{
    const bool hasList = GENERATE(true, false);
    Preferences edited{openRouter};
    edited.openRouter = {chat::ChosenModel{"openai/gpt-5", "GPT-5"}, chat::Effort::High};
    Talk talk{edited};
    if (!hasList)
    {
        talk.agent.openRouterModels.clear();
        talk.client.checkAgents();
        talk.agent.settle();
        REQUIRE(talk.status().models.empty());
    }
    REQUIRE(talk.status().modelProblem);
    CHECK(talk.status().modelProblem->text == "O modelo GPT-5 não está mais disponível no OpenRouter.");
    CHECK_FALSE(talk.status().effort);
    CHECK(talk.client.send({chat::Words{"Ajusta a fila"}}));
    CHECK(talk.client.setAutoMode(true));
    CHECK(talk.agent.texts.empty());

    REQUIRE_FALSE(talk.client.chooseModel(openRouter, {}, {}));
    talk.begin(false);
    CHECK(talk.agent.choices == std::vector{Choice{}});
}

TEST_CASE("OpenRouter changes the queue with the tools of the app, stops, and gives its place to another",
          "[chat_agents][openrouter]")
{
    Talk talk;
    talk.begin(false);
    CHECK(talk.agent.readers == std::vector{std::optional(Kind::OpenRouter)});
    CHECK(talk.agent.starts.back().target.url == firstProject.url);
    SECTION("the change enters as one step")
    {
        talk.use("remove_from_queue", talk.d);
        talk.finish();
        CHECK(talk.turn().state == State::Done);
        CHECK_FALSE(talk.turn().changes.empty());
        REQUIRE_FALSE(talk.client.undo(talk.turn().id));
        CHECK(talk.turn().state == State::Undone);
    }
    SECTION("the person stops it")
    {
        const auto revision = talk.bus.revision();
        talk.use("remove_from_queue", talk.d);
        REQUIRE_FALSE(talk.client.stop(talk.turn().id));
        CHECK(talk.agent.interrupting.size() == 1);
        CHECK(talk.turn().state == State::Stopped);
        CHECK(talk.bus.revision() == revision);
    }
    SECTION("the person goes back to Claude Code")
    {
        REQUIRE_FALSE(talk.client.chooseAccount(chat::kDefaultClaudeAccountId));
        talk.agent.settle();
        CHECK(talk.client.state().turns.empty());
        talk.agent.accepting.clear();
        talk.begin(false);
        CHECK(talk.agent.readers.back() == Kind::Claude);
        // Going to OpenRouter and back forgets the account of nobody.
        CHECK(talk.saved.back().lastClaudeAccountId == chat::kDefaultClaudeAccountId);
        CHECK_FALSE(talk.saved.back().lastCodexAccountId);
    }
}

TEST_CASE("Automatic mode runs with OpenRouter and stops at the limit of the free models", "[chat_agents][openrouter]")
{
    Talk talk;
    REQUIRE_FALSE(talk.client.setAutoMode(true));
    talk.agent.settle();
    talk.advance(10s);
    talk.agent.settle();
    REQUIRE(talk.client.state().autoMode.on);
    REQUIRE_FALSE(talk.agent.texts.empty());
    CHECK(talk.agent.readers.back() == Kind::OpenRouter);
    talk.agent.accepting.back()({});
    talk.client.agentSaid(agent::Failed{{agent::ErrorCode::UsageLimitReached, "Limite.", "Espere.", ""}});
    CHECK_FALSE(talk.client.state().autoMode.on);
    CHECK(talk.client.state().accounts.back().quotaExhausted);
    CHECK(talk.client.state().agent == openRouter);
}
} // namespace
