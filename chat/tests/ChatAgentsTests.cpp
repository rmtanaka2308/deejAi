// RF-09, RF-12, ADR 0012 (decision 11). Who answers the requests, in which conversation, and what it knows about the
// requests before.
#include "ChatConversation.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::chat::test;
using namespace std::chrono_literals;
using State = chat::Turn::State;
using Action = chat::Problem::Action;
using Actions = std::vector<Action>;
using Code = agent::ErrorCode;
using Kind = agent::AgentKind;
using chat::Preferences;

constexpr auto claude = chat::Agent::Claude, codex = chat::Agent::Codex, openRouter = chat::Agent::OpenRouter;
constexpr auto later = "2026-12-26T21:30:00Z";

agent::Error errorOf(Code code)
{
    return {code, "O que houve.", "O que fazer.", later};
}
agent::AgentStatus notReady(Kind kind, Code code)
{
    return {kind, code != Code::AgentNotInstalled, false, errorOf(code)};
}

struct Talk : Conversation
{
    using Conversation::Conversation;

    void ask(const std::string &text)
    {
        const auto error = client.send({chat::Words{text}});
        INFO((error ? error->message : ""));
        REQUIRE_FALSE(error);
        agent.settle();
        client.tick();
    }
    chat::Turn last() const
    {
        const auto state = client.state();
        REQUIRE_FALSE(state.turns.empty());
        return state.turns.back();
    }
    // Takes the first request to where it is asked for.
    void reach(State state)
    {
        if (state == State::Conflict)
            REQUIRE_FALSE(room.play());
        begin(state == State::Proposed || state == State::Declined || state == State::Expired);
        use("remove_from_queue", state == State::Conflict ? b : d);
        use("remove_from_queue", c);
        if (state == State::Conflict)
            nextSong();
        if (state == State::Stopped)
        {
            REQUIRE_FALSE(client.stop(turn().id));
            client.agentSaid(agent::TurnCompleted{"", true});
        }
        else if (state == State::Failed)
            client.agentSaid(agent::Failed{noConnection});
        else if (state != State::Working)
            finish();
        if (state == State::Declined)
            REQUIRE_FALSE(client.decline(turn().id));
        if (state == State::Expired)
            advance(121s);
        if (state == State::Undone)
            REQUIRE_FALSE(client.undo(turn().id));
        REQUIRE(turn().state == state);
    }
};
} // namespace

// 1. Preferences

TEST_CASE("The app opens with the choices of the last time and keeps each change", "[chat_agents]")
{
    Talk talk{Preferences{codex, true}};
    CHECK(talk.client.state().agent == codex);
    CHECK(talk.client.state().askFirst);
    CHECK(talk.saved.empty());

    REQUIRE_FALSE(talk.client.chooseAgent(claude));
    CHECK(talk.client.state().agent == claude);
    CHECK(talk.saved == std::vector{Preferences{claude, true}});
    talk.client.setAskFirst(false);
    CHECK_FALSE(talk.client.state().askFirst);
    CHECK(talk.saved == std::vector{Preferences{claude, true}, Preferences{claude, false}});
}

// 2. Checking the agents

TEST_CASE_METHOD(Talk, "All agents are checked when a project opens and again when asked, always in the same order",
                 "[chat_agents]")
{
    CHECK(std::ranges::count(agent.asked, Kind::Claude) == 1);
    CHECK(std::ranges::count(agent.asked, Kind::Codex) == 1);
    CHECK(std::ranges::count(agent.asked, Kind::OpenRouter) == 1);
    const auto known = client.state().agents;
    REQUIRE(known.size() == 3);
    CHECK(known[0] == chat::AgentStatus{claude, true});
    CHECK(known[1] == chat::AgentStatus{codex, true});
    CHECK(known[2].agent == openRouter);
    CHECK_FALSE(known[2].ready);
    CHECK_FALSE(client.state().blocked);

    client.checkAgents();
    CHECK(client.state().agents ==
          std::vector{chat::AgentStatus{claude}, chat::AgentStatus{codex}, chat::AgentStatus{openRouter}});
    CHECK(client.state().blocked);
    REQUIRE(agent.questions.size() == 3);
    // The other one answers first.
    std::ranges::find(agent.questions, Kind::Codex, &Agent::Question::kind)->done(agent.codex);
    CHECK(client.state().agents ==
          std::vector{chat::AgentStatus{claude}, chat::AgentStatus{codex, true}, chat::AgentStatus{openRouter}});
    std::ranges::find(agent.questions, Kind::Claude, &Agent::Question::kind)->done(agent.claude);
    CHECK(client.state().agents ==
          std::vector{chat::AgentStatus{claude, true}, chat::AgentStatus{codex, true}, chat::AgentStatus{openRouter}});
    CHECK_FALSE(client.state().blocked);
}

TEST_CASE_METHOD(Talk, "An agent that is not ready says why, blocks the requests and can be checked again",
                 "[chat_agents]")
{
    using ProblemCode = chat::Problem::Code;
    const auto [code, told] = GENERATE(std::pair{Code::AgentNotInstalled, ProblemCode::AgentNotInstalled},
                                       std::pair{Code::NotLoggedIn, ProblemCode::NotLoggedIn},
                                       std::pair{Code::AgentNotResponding, ProblemCode::AgentNotResponding});
    // The agent may also say only that it is not connected, without a reason.
    const bool saysWhy = GENERATE(true, false);
    CAPTURE(int(code), saysWhy);
    agent.claude = notReady(Kind::Claude, code);
    if (!saysWhy)
        agent.claude.error.reset();
    client.checkAgents();
    agent.settle();
    const auto agents = client.state().agents;
    REQUIRE(agents.size() == 3);
    CHECK_FALSE(agents.front().ready);
    REQUIRE(agents.front().problem);
    if (saysWhy)
        CHECK(*agents.front().problem ==
              chat::Problem{"O que houve.", "O que fazer.", later, {Action::CheckAgents}, told});
    else
    {
        CHECK_FALSE(agents.front().problem->text.empty());
        CHECK(agents.front().problem->actions == Actions{Action::CheckAgents});
    }
    CHECK(agents[1] == chat::AgentStatus{codex, true});
    CHECK(client.state().blocked);
    CHECK(client.send({chat::Words{"Ajusta a fila"}}));
    CHECK(client.state().turns.empty());

    agent.claude = {Kind::Claude, true, true, {}};
    client.checkAgents();
    agent.settle();
    CHECK_FALSE(client.state().blocked);
    ask("Ajusta a fila");
    CHECK(agent.texts.size() == 1);
}

TEST_CASE_METHOD(Talk, "An answer to an earlier check does not count", "[chat_agents]")
{
    client.checkAgents();
    const auto earlier = std::exchange(agent.questions, {});
    agent.claude = notReady(Kind::Claude, Code::NotLoggedIn);
    client.checkAgents();
    agent.settle();
    const auto known = client.state().agents;
    REQUIRE(known.front().problem);
    for (const auto &[kind, configDir, done] : earlier)
        done({kind, true, true, {}});
    CHECK(client.state().agents == known);
}

TEST_CASE_METHOD(Talk, "Chat reports the computer system and the exact cause code on agent and turn problems",
                 "[chat_agents][setup]")
{
    using ProblemCode = chat::Problem::Code;
#ifdef _WIN32
    CHECK(client.state().system == chat::System::Windows);
#else
    CHECK(client.state().system == chat::System::Linux);
#endif

    // Every status error carries its own code so the screen never guesses from the Portuguese text.
    const std::vector<std::pair<Code, ProblemCode>> cases{
        {Code::AgentNotInstalled, ProblemCode::AgentNotInstalled},
        {Code::AgentNotReleased, ProblemCode::AgentNotReleased},
        {Code::AgentOutdated, ProblemCode::AgentOutdated},
        {Code::AgentNotResponding, ProblemCode::AgentNotResponding},
        {Code::WindowsCmdUnsupported, ProblemCode::WindowsCmdUnsupported},
        {Code::WindowsShellMissing, ProblemCode::WindowsShellMissing},
        {Code::NotLoggedIn, ProblemCode::NotLoggedIn},
        {Code::AccountBlocked, ProblemCode::AccountBlocked},
        {Code::AgentError, ProblemCode::AgentError},
    };
    for (const auto &[bridgeCode, problemCode] : cases)
    {
        CAPTURE(int(bridgeCode));
        agent.claude = notReady(Kind::Claude, bridgeCode);
        client.checkAgents();
        agent.settle();
        const auto status = client.state().agents.front();
        REQUIRE(status.problem);
        CHECK(status.problem->code == problemCode);
    }

    // A newer bridge may have a cause that this version does not know. The texts stay, and it is not taken for another.
    agent.claude = notReady(Kind::Claude, Code::Unknown);
    client.checkAgents();
    agent.settle();
    const auto unknown = client.state().agents.front();
    CHECK_FALSE(unknown.ready);
    CHECK(unknown.problem == chat::Problem{"O que houve.", "O que fazer.", later, {Action::CheckAgents}});

    // Even when the bridge omits `error`, unavailable vs not logged in still maps to the right code.
    agent.claude = {Kind::Claude, false, false, {}};
    client.checkAgents();
    agent.settle();
    REQUIRE(client.state().agents.front().problem);
    CHECK(client.state().agents.front().problem->code == ProblemCode::AgentNotInstalled);

    agent.claude = {Kind::Claude, true, false, {}};
    client.checkAgents();
    agent.settle();
    REQUIRE(client.state().agents.front().problem);
    CHECK(client.state().agents.front().problem->code == ProblemCode::NotLoggedIn);

    // A failure during a conversation also carries its code (e.g. NotLoggedIn -> chat shows "Entrar").
    agent.claude = {Kind::Claude, true, true, {}};
    client.checkAgents();
    agent.settle();
    begin(false);
    client.agentSaid(agent::Failed{errorOf(Code::NotLoggedIn)});
    const auto failed = last();
    REQUIRE(failed.state == State::Failed);
    REQUIRE(failed.problem);
    CHECK(failed.problem->code == ProblemCode::NotLoggedIn);
}

// 3. The chosen agent and its conversation

TEST_CASE("Nothing is sent until the person chooses an agent", "[chat_agents]")
{
    Talk talk{Preferences{}};
    CHECK_FALSE(talk.client.state().agent);
    CHECK(talk.client.state().blocked);
    CHECK(talk.client.send({chat::Words{"Ajusta a fila"}}));
    CHECK(talk.agent.texts.empty());
    CHECK(talk.agent.starts.empty());

    REQUIRE_FALSE(talk.client.chooseAgent(codex));
    talk.agent.settle();
    CHECK_FALSE(talk.client.state().blocked);
    talk.ask("Ajusta a fila");
    CHECK(talk.agent.readers == std::vector{std::optional(Kind::Codex)});
}

TEST_CASE_METHOD(Talk, "One conversation serves all the requests, and another opens only after it ended",
                 "[chat_agents]")
{
    const bool during = GENERATE(false, true);
    CAPTURE(during);
    begin(false);
    finish();
    ask("Outro pedido");
    REQUIRE(agent.starts.size() == 1);
    CHECK(agent.starts.front().kind == Kind::Claude);
    CHECK(agent.starts.front().target.url == firstProject.url);
    CHECK(agent.starts.front().target.token == firstProject.token);
    CHECK(agent.readers == std::vector(2, std::optional(Kind::Claude)));
    if (!during)
        finish();
    agent.crash();
    // It does not open again by itself, or an agent that always crashes would never stop.
    agent.settle();
    CHECK(agent.starts.size() == 1);
    if (during)
    {
        REQUIRE(last().state == State::Failed);
        CHECK(last().problem->actions == Actions{Action::SendAgain});
        REQUIRE_FALSE(client.sendAgain(last().id));
        agent.settle();
        client.tick();
    }
    else
    {
        CHECK(last().state == State::Done);
        ask("Outro pedido");
    }
    CHECK(agent.starts.size() == 2);
    REQUIRE(agent.texts.size() == 3);
    CHECK(agent.texts.back() == "Outro pedido");
    CHECK(agent.readers.back() == Kind::Claude);
    CHECK(last().state == State::Working);
}

TEST_CASE_METHOD(Talk, "A request dropped while the conversation opens never reaches an agent", "[chat_agents]")
{
    const bool switches = GENERATE(false, true);
    CAPTURE(switches);
    REQUIRE_FALSE(client.send({chat::Words{"Ajusta a fila"}}));
    CHECK(last().state == State::Working);
    CHECK(client.state().blocked);
    if (switches)
        REQUIRE_FALSE(client.chooseAgent(codex));
    else
    {
        REQUIRE_FALSE(client.stop(last().id));
        CHECK(last().state == State::Stopped);
    }
    agent.settle();
    client.tick();
    CHECK(agent.texts.empty());
    CHECK(drafts.canOpen() == DraftSession::Opening::Free);
    ask("Outra coisa");
    REQUIRE(agent.texts.size() == 1);
    CHECK(agent.texts.back().ends_with("Outra coisa"));
    CHECK(agent.readers.back() == (switches ? Kind::Codex : Kind::Claude));
}

TEST_CASE_METHOD(Talk, "A request that waits when the conversation ends goes to another one", "[chat_agents]")
{
    begin(false);
    REQUIRE_FALSE(client.stop(turn().id));
    // The agent has not ended the one before yet.
    ask("Outro pedido");
    REQUIRE(agent.texts.size() == 1);
    agent.crash();
    agent.settle();
    client.tick();
    CHECK(agent.starts.size() == 2);
    REQUIRE(agent.texts.size() == 2);
    CHECK(agent.texts.back().ends_with("Outro pedido"));
    CHECK(agent.readers.back() == Kind::Claude);
    CHECK(last().state == State::Working);
}

TEST_CASE_METHOD(Talk, "A conversation that does not open fails the request with the reason", "[chat_agents]")
{
    agent.doesNotOpen = noConnection;
    REQUIRE_FALSE(client.send({chat::Words{"Ajusta a fila"}}));
    agent.settle();
    client.tick();
    REQUIRE(last().state == State::Failed);
    CHECK(last().problem ==
          chat::Problem{
              noConnection.message, noConnection.hint, "", {Action::SendAgain}, chat::Problem::Code::NoConnection});
    CHECK(agent.texts.empty());
    checkFree();

    agent.doesNotOpen.reset();
    REQUIRE_FALSE(client.sendAgain(last().id));
    agent.settle();
    client.tick();
    CHECK(agent.texts == Names{"Ajusta a fila"});
}

TEST_CASE_METHOD(Talk, "Closing the project ends the conversation, and the next one has its own tools", "[chat_agents]")
{
    begin(false);
    finish();
    REQUIRE(agent.conversation);
    client.detach();
    agent.settle();
    CHECK_FALSE(agent.conversation);
    // What was said stays on the screen.
    CHECK(client.state().turns.size() == 1);

    open(otherProject);
    ask("Outra coisa");
    REQUIRE(agent.conversation);
    CHECK(agent.conversation->target.url == otherProject.url);
    CHECK(agent.conversation->target.token == otherProject.token);
}

TEST_CASE_METHOD(Talk, "Choosing the same agent again keeps the conversation", "[chat_agents]")
{
    begin(false);
    finish();
    REQUIRE_FALSE(client.chooseAgent(claude));
    agent.settle();
    CHECK(client.state().turns.size() == 1);
    ask("Outra coisa");
    CHECK(agent.starts.size() == 1);
}

TEST_CASE_METHOD(Talk, "The warning about the plan of an agent leaves with it", "[chat_agents]")
{
    client.agentSaid(agent::UsageWarning{"Perto do limite.", later});
    REQUIRE(client.state().warning);
    client.newConversation();
    CHECK(client.state().warning);
    REQUIRE_FALSE(client.chooseAgent(codex));
    CHECK_FALSE(client.state().warning);
}

// 4. Another conversation, also because of another agent

TEST_CASE_METHOD(Talk, "Another conversation drops what did not enter and forgets the talk, but not the project",
                 "[chat_agents]")
{
    const bool switches = GENERATE(false, true);
    const auto state = GENERATE(State::Working, State::Proposed, State::Conflict, State::Done);
    CAPTURE(switches, int(state));
    reach(state);
    const auto before = bus.snapshot();
    const auto old = turn();
    const auto known = client.state().agents;
    if (switches)
        REQUIRE_FALSE(client.chooseAgent(codex));
    else
        client.newConversation();
    // Also before the agent knows about it.
    CHECK(client.state().turns.empty());
    CHECK_FALSE(client.state().blocked);
    CHECK(drafts.canOpen() == DraftSession::Opening::Free);
    CHECK(tools.pending().empty());
    agent.settle();
    // Late, from the conversation before.
    finish();
    client.tick();
    CHECK(client.accept(old.proposal));
    CHECK(client.applyRest(old.id));
    CHECK(client.undo(old.id));
    CHECK(client.sendAgain(old.id));
    CHECK(client.state().turns.empty());
    CHECK(bus.snapshot() == before);
    CHECK(client.state().agent == (switches ? codex : claude));
    CHECK(client.state().agents == known);

    ask("Outra coisa");
    CHECK(client.state().turns.size() == 1);
    CHECK(agent.starts.size() == 2);
    CHECK(agent.readers.back() == (switches ? Kind::Codex : Kind::Claude));
    CHECK(agent.texts.back() == "Outra coisa");
}

// 5. What went wrong with the agent

TEST_CASE_METHOD(Talk, "Each failure of the agent offers what solves it", "[chat_agents]")
{
    struct Case
    {
        Code code;
        bool otherIsReady;
        Actions actions;
    };
    const auto [code, otherIsReady, actions] = GENERATE(values<Case>({
        {Code::UsageLimitReached, true, {Action::SwitchAgent}},
        {Code::UsageLimitReached, false, {Action::SendAgain}},
        {Code::OutOfCredit, true, {Action::SwitchAgent}},
        {Code::OutOfCredit, false, {Action::SendAgain}},
        {Code::NotLoggedIn, true, {Action::CheckAgents, Action::SwitchAgent}},
        {Code::NotLoggedIn, false, {Action::CheckAgents}},
        {Code::AgentNotInstalled, true, {Action::CheckAgents, Action::SwitchAgent}},
        {Code::AgentNotInstalled, false, {Action::CheckAgents}},
        {Code::ConversationTooLong, true, {Action::NewConversation}},
        {Code::NoConnection, true, {Action::SendAgain}},
        {Code::ServiceUnavailable, true, {Action::SendAgain}},
        {Code::BridgeCrashed, true, {Action::SendAgain}},
        {Code::AgentError, true, {Action::SendAgain}},
    }));
    CAPTURE(int(code), otherIsReady);
    if (!otherIsReady)
        agent.codex = notReady(Kind::Codex, Code::NotLoggedIn);
    client.checkAgents();
    agent.settle();
    begin(false);
    use("remove_from_queue", d);
    client.agentSaid(agent::Failed{errorOf(code)});
    REQUIRE(turn().state == State::Failed);
    const auto problem = *turn().problem;
    CHECK(problem.text == "O que houve.");
    CHECK(problem.hint == "O que fazer.");
    CHECK(problem.resetsAt == later);
    CHECK(std::ranges::is_permutation(problem.actions, actions));
    checkFree();
}

TEST_CASE_METHOD(Talk, "A conversation that is too long blocks the requests until another starts", "[chat_agents]")
{
    begin(false);
    client.agentSaid(agent::Failed{errorOf(Code::ConversationTooLong)});
    CHECK(client.state().blocked);
    CHECK(client.send({chat::Words{"Outra coisa"}}));
    CHECK(agent.texts.size() == 1);
    client.newConversation();
    agent.settle();
    CHECK_FALSE(client.state().blocked);
    ask("Outra coisa");
    CHECK(agent.starts.size() == 2);
}

TEST_CASE_METHOD(Talk, "An agent that lost its account in the middle is not ready until it is checked", "[chat_agents]")
{
    begin(false);
    client.agentSaid(agent::Failed{errorOf(Code::NotLoggedIn)});
    const auto agents = client.state().agents;
    REQUIRE(agents.size() == 3);
    CHECK_FALSE(agents.front().ready);
    REQUIRE(agents.front().problem);
    CHECK(agents.front().problem->actions == Actions{Action::CheckAgents});
    CHECK(client.state().blocked);
    client.checkAgents();
    agent.settle();
    CHECK_FALSE(client.state().blocked);
}

// 6. What the agent has to know about the requests before

TEST_CASE_METHOD(Talk, "The next request tells once that the changes before are not in the project", "[chat_agents]")
{
    const auto state =
        GENERATE(State::Stopped, State::Declined, State::Expired, State::Undone, State::Conflict, State::Failed);
    CAPTURE(int(state));
    reach(state);
    // A conflict becomes declined with this one.
    ask("Outro pedido");
    REQUIRE(agent.texts.size() == 2);
    CHECK(agent.texts.front() == "Ajusta a fila");
    CHECK(agent.texts.back() != "Outro pedido");
    CHECK(agent.texts.back().ends_with("Outro pedido"));
    // The person sees only what they wrote.
    CHECK(last().request == std::vector<chat::Piece>{chat::Words{"Outro pedido"}});
    finish();
    ask("Mais um");
    CHECK(agent.texts.back() == "Mais um");
}

TEST_CASE_METHOD(Talk, "Changes that are in the project need no note", "[chat_agents]")
{
    const bool redone = GENERATE(false, true);
    reach(redone ? State::Undone : State::Done);
    if (redone)
        REQUIRE(bus.redo().ok);
    ask("Outro pedido");
    CHECK(agent.texts.back() == "Outro pedido");
    // Undone from the top of the screen, after another request.
    finish();
    REQUIRE(bus.undo().ok);
    ask("Mais um");
    CHECK(agent.texts.back() != "Mais um");
    CHECK(agent.texts.back().ends_with("Mais um"));
}

TEST_CASE_METHOD(Talk, "A new conversation gets no note about what another one heard", "[chat_agents]")
{
    const std::string why = GENERATE("new conversation", "another agent", "another project", "the agent left");
    CAPTURE(why);
    reach(State::Declined);
    if (why == "new conversation")
        client.newConversation();
    else if (why == "another agent")
        REQUIRE_FALSE(client.chooseAgent(codex));
    else if (why == "another project")
    {
        client.detach();
        open(otherProject);
    }
    else
        agent.crash();
    agent.settle();
    ask("Outro pedido");
    CHECK(agent.starts.size() == 2);
    CHECK(agent.texts.back() == "Outro pedido");
}

// Acceptance tests for configurable AI accounts (#574, PR 2, RF-11, RNF-09).

namespace
{
std::string testFolder(const std::string &leaf)
{
    return (std::filesystem::temp_directory_path() / "deejai-acc-tests" / leaf).string();
}

std::string altSeparatorVariant(std::string path)
{
    for (char &ch : path)
        if (ch == '\\')
            ch = '/';
        else if (ch == '/')
            ch = '\\';
#if defined(_WIN32)
    for (char &ch : path)
        ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));
#endif
    return path + "/";
}
} // namespace

TEST_CASE("Default account keeps empty configDir so startup CLAUDE_CONFIG_DIR is inherited unchanged",
          "[chat_agents][accounts]")
{
    Talk talk{Preferences{}};
    REQUIRE(talk.client.state().accounts.size() == 3);
    CHECK(talk.client.state().accounts[0].id == chat::kDefaultClaudeAccountId);
    CHECK(talk.client.state().accounts[0].folder.empty());
    CHECK(talk.client.state().accounts[0].isDefault);
    CHECK(talk.client.state().accounts[1].id == chat::kDefaultCodexAccountId);
    CHECK(talk.client.state().accounts[1].isDefault);
    for (const auto &question : talk.agent.questions)
        CHECK(question.configDir.empty());

    REQUIRE_FALSE(talk.client.chooseAgent(claude));
    CHECK(talk.client.state().activeAccountId == chat::kDefaultClaudeAccountId);
    talk.ask("Oi");
    REQUIRE(talk.agent.starts.size() == 1);
    CHECK(talk.agent.starts[0].configDir.empty());
}

TEST_CASE_METHOD(Talk, "Managing AI accounts validates rules and never deletes the folder from disk",
                 "[chat_agents][accounts]")
{
    const std::string workFolder = testFolder("claude-work");
    const std::string altFolder = testFolder("claude-alt");
    const std::string defaultClaude = testFolder("default-claude");
    const std::string defaultCodex = testFolder("default-codex");
    chat::Chat scoped{[this] { return now; },
                      Preferences{claude},
                      [this](const Preferences &changed) { saved.push_back(changed); },
                      {},
                      chat::DefaultFolders{defaultClaude, defaultCodex}};

    // Refusals on add.
    CHECK(scoped.addAccount(claude, "   ", "#3b82f6", workFolder).has_value());
    CHECK(scoped.addAccount(claude, "Trabalho", "azul", workFolder).has_value());
    CHECK(scoped.addAccount(claude, "Trabalho", "#123", workFolder).has_value());
    CHECK(scoped.addAccount(claude, "Trabalho", "#3b82f6", "pasta/relativa").has_value());
    CHECK(scoped.addAccount(claude, "Trabalho", "#3b82f6", "").has_value());
    // Known default folder counts as duplicate for that program.
    CHECK(scoped.addAccount(claude, "Padrao Copia", "#3b82f6", altSeparatorVariant(defaultClaude)).has_value());

    // Valid add does not switch the active account automatically.
    REQUIRE_FALSE(scoped.addAccount(claude, "Trabalho", "#3B82F6", workFolder));
    const auto afterAdd = scoped.state();
    REQUIRE(afterAdd.accounts.size() == 4);
    const auto workId = afterAdd.accounts[3].id;
    CHECK(afterAdd.accounts[3].color == "#3b82f6");
    CHECK(afterAdd.activeAccountId == chat::kDefaultClaudeAccountId);

    // Normalized duplicate folder for the same program is refused; same folder for the other program is allowed.
    CHECK(scoped.addAccount(claude, "Duplicada", "#ef4444", altSeparatorVariant(workFolder)).has_value());
    REQUIRE_FALSE(scoped.addAccount(codex, "Codex Extra", "#a855f7", workFolder));

    // Default account is currently active: cannot be removed, folder cannot change, and cannot be disabled while in
    // use.
    CHECK(scoped.removeAccount(chat::kDefaultClaudeAccountId).has_value());
    CHECK(scoped.updateAccount(chat::kDefaultClaudeAccountId, {.folder = altFolder}).has_value());
    CHECK(scoped.updateAccount(chat::kDefaultClaudeAccountId, {.enabled = false}).has_value());

    // Edit non-active custom account and disable it; choosing a disabled account is refused.
    REQUIRE_FALSE(scoped.updateAccount(workId, {.name = "Estúdio", .color = "#22c55e", .enabled = false}));
    CHECK(scoped.chooseAccount(workId).has_value());
    REQUIRE_FALSE(scoped.updateAccount(workId, {.enabled = true}));

    // Choose work account; then editing its folder, disabling it, or removing it are all refused.
    REQUIRE_FALSE(scoped.chooseAccount(workId));
    CHECK(scoped.state().activeAccountId == workId);
    CHECK(scoped.updateAccount(workId, {.folder = altFolder}).has_value());
    CHECK(scoped.updateAccount(workId, {.enabled = false}).has_value());
    CHECK(scoped.removeAccount(workId).has_value());

    // Default account CAN be disabled while NOT in use, and still can never be removed.
    REQUIRE_FALSE(scoped.updateAccount(chat::kDefaultClaudeAccountId, {.enabled = false}));
    CHECK(scoped.removeAccount(chat::kDefaultClaudeAccountId).has_value());
    REQUIRE_FALSE(scoped.updateAccount(chat::kDefaultClaudeAccountId, {.enabled = true}));

    // Switching program via chooseAgent picks the last-used account of that program (or default).
    REQUIRE_FALSE(scoped.chooseAgent(codex));
    CHECK(scoped.state().activeAccountId == chat::kDefaultCodexAccountId);
    REQUIRE_FALSE(scoped.chooseAgent(claude));
    CHECK(scoped.state().activeAccountId == workId);

    // Switching away allows editing folder and removing from the list.
    REQUIRE_FALSE(scoped.chooseAccount(chat::kDefaultClaudeAccountId));
    REQUIRE_FALSE(scoped.updateAccount(workId, {.folder = altFolder}));
    REQUIRE_FALSE(scoped.removeAccount(workId));
    const auto finalAccounts = scoped.state().accounts;
    CHECK(std::ranges::none_of(finalAccounts, [&](const auto &acc) { return acc.id == workId; }));
}

TEST_CASE_METHOD(Talk, "Switching accounts stops an in-flight request, clears stale quota error, and hides the folder",
                 "[chat_agents][accounts]")
{
    const std::string secretFolder = testFolder("pasta-privada-conta-2");
    REQUIRE_FALSE(client.addAccount(claude, "Trabalho", "#3b82f6", secretFolder));
    const auto workId = client.state().accounts.back().id;
    agent.settle();

    // Case 1: switch with a manual request in flight drops the draft cleanly without leaking the folder.
    REQUIRE_FALSE(client.send({chat::Words{"Reorganiza a fila"}}));
    agent.settle();
    REQUIRE(client.state().turns.back().state == State::Working);

    REQUIRE_FALSE(client.chooseAccount(workId));
    {
        const auto afterSwitch = client.state();
        CHECK(afterSwitch.activeAccountId == workId);
        CHECK(afterSwitch.turns.empty());
        CHECK_FALSE(afterSwitch.warning.has_value());
    }

    ask("Continua com a outra conta");
    REQUIRE(agent.starts.back().configDir == secretFolder);
    finish();
    for (const auto &text : agent.texts)
        CHECK(text.find(secretFolder) == std::string::npos);
    for (const auto &turn : client.state().turns)
    {
        CHECK(turn.answer.find(secretFolder) == std::string::npos);
        if (turn.problem)
        {
            CHECK(turn.problem->text.find(secretFolder) == std::string::npos);
            CHECK(turn.problem->hint.find(secretFolder) == std::string::npos);
        }
    }
    // Project snapshot never holds the account folder.
    const auto snap = bus.snapshot();
    for (const auto &media : snap.media)
        CHECK(media.path.find(secretFolder) == std::string::npos);

    // Case 2: quota error during an automatic round stops auto mode and marks only the active account exhausted;
    // switching back keeps auto mode OFF and clears the stale quota problem.
    REQUIRE_FALSE(client.setAutoMode(true));
    client.tick();
    agent.settle();
    if (!client.state().turns.empty() && client.state().turns.back().automatic &&
        client.state().turns.back().state == State::Working)
    {
        client.agentSaid(agent::Failed{errorOf(Code::UsageLimitReached)});
        agent.settle();
    }
    else
    {
        // Trigger an automatic round by adding a song if none started immediately.
        const auto extraSong = generateId();
        const auto extraMedia = generateId();
        REQUIRE(bus.executeGroup("Import", {ImportMediaCommand{extraMedia, "media/" + extraMedia + ".wav",
                                                               "hash-" + extraMedia, 200 * rate, "Nova"},
                                            AddToQueueCommand{extraSong, "Nova.wav"},
                                            LinkQueueEntryCommand{extraSong, extraMedia}})
                    .ok);
        advance(10s);
        client.tick();
        agent.settle();
        REQUIRE_FALSE(client.state().turns.empty());
        REQUIRE(client.state().turns.back().automatic);
        client.agentSaid(agent::Failed{errorOf(Code::UsageLimitReached)});
        agent.settle();
    }
    REQUIRE_FALSE(client.state().autoMode.on);
    REQUIRE(client.state().autoMode.problem.has_value());
    {
        const auto st = client.state();
        const auto defAcc = std::ranges::find(st.accounts, chat::kDefaultClaudeAccountId, &chat::AccountStatus::id);
        const auto workAcc = std::ranges::find(st.accounts, workId, &chat::AccountStatus::id);
        REQUIRE(defAcc != st.accounts.end());
        REQUIRE(workAcc != st.accounts.end());
        CHECK(workAcc->quotaExhausted);
        CHECK_FALSE(defAcc->quotaExhausted);
    }

    REQUIRE_FALSE(client.chooseAccount(chat::kDefaultClaudeAccountId));
    CHECK(client.state().activeAccountId == chat::kDefaultClaudeAccountId);
    CHECK_FALSE(client.state().autoMode.on);
    CHECK_FALSE(client.state().autoMode.problem.has_value());
}

TEST_CASE_METHOD(Talk, "Switching accounts while auto mode is active keeps auto mode on and checks the new account",
                 "[chat_agents][accounts]")
{
    const std::string workFolder = testFolder("claude-work-auto");
    REQUIRE_FALSE(client.addAccount(claude, "Trabalho", "#3b82f6", workFolder));
    const auto workId = client.state().accounts.back().id;
    agent.settle();

    REQUIRE_FALSE(client.setAutoMode(true));
    REQUIRE(client.state().autoMode.on);

    REQUIRE_FALSE(client.chooseAccount(workId));
    CHECK(client.state().autoMode.on);
    CHECK(client.state().activeAccountId == workId);
}

TEST_CASE_METHOD(Talk, "Stale check response for one account does not overwrite another account state",
                 "[chat_agents][accounts]")
{
    const std::string folderA = testFolder("stale-a");
    const std::string folderB = testFolder("stale-b");
    REQUIRE_FALSE(client.addAccount(claude, "Conta A", "#3b82f6", folderA));
    const auto idA = client.state().accounts.back().id;
    REQUIRE_FALSE(client.addAccount(claude, "Conta B", "#22c55e", folderB));
    const auto idB = client.state().accounts.back().id;

    // Answer B as connected, hold A's pending question, switch to B, then deliver A's failure late.
    auto qA = std::ranges::find(agent.questions, folderA, &Agent::Question::configDir);
    auto qB = std::ranges::find(agent.questions, folderB, &Agent::Question::configDir);
    REQUIRE(qA != agent.questions.end());
    REQUIRE(qB != agent.questions.end());
    auto doneA = std::move(qA->done);
    auto doneB = std::move(qB->done);
    doneB(agent::AgentStatus{Kind::Claude, true, true, {}});
    REQUIRE_FALSE(client.chooseAccount(idB));
    doneA(notReady(Kind::Claude, Code::NotLoggedIn));

    const auto st = client.state();
    const auto accA = std::ranges::find(st.accounts, idA, &chat::AccountStatus::id);
    const auto accB = std::ranges::find(st.accounts, idB, &chat::AccountStatus::id);
    REQUIRE(accA != st.accounts.end());
    REQUIRE(accB != st.accounts.end());
    CHECK(accA->state == chat::AccountState::NotLoggedIn);
    CHECK(accB->state == chat::AccountState::Connected);
    CHECK(st.activeAccountId == idB);
}

TEST_CASE_METHOD(Talk, "chooseAccount with resumeAutoMode turns auto mode on only when the new account is ready",
                 "[chat_agents][accounts]")
{
    const std::string readyFolder = testFolder("resume-ready");
    const std::string loggedOutFolder = testFolder("resume-out");
    REQUIRE_FALSE(client.addAccount(claude, "Pronta", "#22c55e", readyFolder));
    const auto readyId = client.state().accounts.back().id;
    REQUIRE_FALSE(client.addAccount(claude, "Sem Login", "#ef4444", loggedOutFolder));
    const auto outId = client.state().accounts.back().id;

    for (auto &q : agent.questions)
        q.done(q.configDir == loggedOutFolder ? notReady(Kind::Claude, Code::NotLoggedIn)
                                              : agent::AgentStatus{Kind::Claude, true, true, {}});

    // Ready account -> switches and turns auto mode back on.
    REQUIRE_FALSE(client.chooseAccount(readyId, true));
    CHECK(client.state().activeAccountId == readyId);
    CHECK(client.state().autoMode.on);

    // Logged-out account -> switches, keeps auto mode off, and reports why.
    REQUIRE(client.chooseAccount(outId, true).has_value());
    CHECK(client.state().activeAccountId == outId);
    CHECK_FALSE(client.state().autoMode.on);
    CHECK(client.state().autoMode.problem.has_value());
}

TEST_CASE_METHOD(Talk, "quotaExhausted expires when quotaResetsAt passes and is never saved to preferences",
                 "[chat_agents][accounts]")
{
    auto wall = std::chrono::system_clock::time_point{std::chrono::seconds{1798000000}}; // ~2026-12-23
    std::vector<Preferences> localSaved;
    chat::Chat scoped{[this] { return now; }, Preferences{claude},
                      [&](const Preferences &p) { localSaved.push_back(p); }, [&] { return wall; },
                      chat::DefaultFolders{}};
    agent.onEvent([&](const agent::Event &event) { scoped.agentSaid(event); });
    scoped.attach({drafts, tools, room, agent, [] {}, [] {}}, bus, playhead, {"http://127.0.0.1:1/mcp", "tok"});
    scoped.checkAgents();
    agent.settle();

    REQUIRE_FALSE(scoped.send({chat::Words{"Oi"}}));
    agent.settle();
    scoped.agentSaid(agent::Failed{{Code::UsageLimitReached, "Limite.", "Espere.", "2026-12-23T05:00:00Z"}});
    REQUIRE(scoped.state().accounts[0].quotaExhausted);
    CHECK(scoped.state().accounts[0].quotaResetsAt == "2026-12-23T05:00:00Z");

    // Advances past 2026-12-23T05:00:00Z (1798002000).
    wall = std::chrono::system_clock::time_point{std::chrono::seconds{1798002001}};
    scoped.tick();
    CHECK_FALSE(scoped.state().accounts[0].quotaExhausted);
    CHECK(scoped.state().accounts[0].quotaResetsAt.empty());
    CHECK(localSaved.empty());
}
