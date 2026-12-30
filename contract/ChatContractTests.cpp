// Acceptance tests for the chat with the AI in the contract (RF-09, RF-11, RF-12, RF-29), with a false chat in place of
// the agents.
#include "CommandBridge.h"
#include "Json.h"
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <optional>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::wire;
using Turn = chat::Turn;
using Action = chat::Problem::Action;

std::string nameOf(chat::Agent agent)
{
    return agent == chat::Agent::Claude ? "claude" : agent == chat::Agent::Codex ? "codex" : "openrouter";
}

struct FakeChat final : chat::Control
{
    chat::State current;
    std::vector<std::string> calls;
    std::optional<CommandError> refusal;

    std::optional<CommandError> called(std::string call)
    {
        calls.push_back(std::move(call));
        // As in the app, the new state can be read as soon as the call returns.
        if (!refusal)
            current.blocked = calls.back();
        return refusal;
    }
    chat::State state() const override
    {
        return current;
    }
    std::optional<CommandError> chooseAgent(chat::Agent agent) override
    {
        return called("choose " + nameOf(agent));
    }
    std::optional<CommandError> addAccount(chat::Agent agent, const std::string &name, const std::string &color,
                                           const std::string &folder, bool enabled) override
    {
        return called("add account " + nameOf(agent) + " " + name + " " + color + " " + folder +
                      (enabled ? " on" : " off"));
    }
    std::optional<CommandError> updateAccount(const Id &id, const AccountUpdate &update) override
    {
        return called("update account " + id + " " + update.name.value_or("-") + " " + update.color.value_or("-") +
                      " " + update.folder.value_or("-") + (update.enabled ? (*update.enabled ? " on" : " off") : " -"));
    }
    std::optional<CommandError> removeAccount(const Id &id) override
    {
        return called("remove account " + id);
    }
    std::optional<CommandError> chooseAccount(const Id &id, bool resumeAutoMode) override
    {
        return called("choose account " + id + (resumeAutoMode ? " resume" : ""));
    }
    std::optional<CommandError> chooseModel(chat::Agent agent, const std::optional<std::string> &model,
                                            std::optional<chat::Effort> effort) override
    {
        return called("model " + nameOf(agent) + " " + model.value_or("default") +
                      (effort ? " " + std::to_string(int(*effort)) : ""));
    }
    void checkAgents() override
    {
        called("check");
    }
    void setAskFirst(bool on) override
    {
        called(on ? "ask first" : "apply at once");
    }
    std::optional<CommandError> setAutoMode(bool on) override
    {
        return called(on ? "auto mode on" : "auto mode off");
    }
    std::optional<CommandError> send(const std::vector<chat::Piece> &request) override
    {
        std::string call = "send";
        for (const auto &piece : request)
        {
            if (const auto *words = std::get_if<chat::Words>(&piece))
                call += " [" + words->text + "]";
            else if (const auto *song = std::get_if<chat::SongMention>(&piece))
                call += " song " + song->id + "=" + song->name;
            else if (const auto *change = std::get_if<chat::TransitionMention>(&piece))
                call += " transition " + change->from + ">" + change->to + "=" + change->name;
        }
        return called(call);
    }
    std::optional<CommandError> sendAgain(const Id &turn) override
    {
        return called("again " + turn);
    }
    std::optional<CommandError> applyRest(const Id &turn) override
    {
        return called("rest " + turn);
    }
    std::optional<CommandError> stop(const Id &turn) override
    {
        return called("stop " + turn);
    }
    std::optional<CommandError> accept(const Id &proposal) override
    {
        return called("accept " + proposal);
    }
    std::optional<CommandError> decline(const Id &turn) override
    {
        return called("decline " + turn);
    }
    std::optional<CommandError> undo(const Id &turn) override
    {
        return called("undo " + turn);
    }
    void newConversation() override
    {
        called("new");
    }
};

struct Session
{
    CommandBus bus;
    BridgeServices services;

    explicit Session(FakeChat *chat)
    {
        services.chat = chat;
    }
    Json ask(const std::string &request)
    {
        Json answer;
        handleRequest(bus, request, services, [&](const std::string &text) {
            INFO(text);
            answer = parse(text);
            validate(answer, definitions()["Response"]);
        });
        return answer;
    }
    // The whole state, as a page that has just opened gets it.
    Json read()
    {
        const auto answer = ask(R"({"op":"readChat"})");
        INFO(encode(answer));
        REQUIRE(answer["ok"].boolean());
        return answer["chat"];
    }
    // What the page hears by itself, checked against the contract.
    std::pair<std::string, Json> hear()
    {
        const auto event = encodeChat(services);
        REQUIRE(event);
        auto text = parse(event->text);
        validate(text, definitions()[event->name == "chatText" ? "ChatText" : "ChatStatus"]);
        return {event->name, std::move(text)};
    }
};

std::string request(const std::string &action)
{
    return R"({"op":"chat","action":)" + action + "}";
}
// The number changes from one run to the other.
std::string withoutRevision(const Json &chat)
{
    auto fields = chat.object();
    REQUIRE(fields.erase("revision") == 1);
    return encode(std::move(fields));
}
Turn working(const Id &id, std::string answer = {})
{
    Turn turn{.id = id, .request = {chat::Words{"Oi"}}};
    turn.answer = std::move(answer);
    return turn;
}

TEST_CASE("The page gets the whole state of the chat, by asking and by the event", "[chat]")
{
    // The same state is shown in contract/README.md.
    const std::string expected =
        R"({"agent":"claude","agents":[{"agent":"claude","ready":true},{"agent":"codex","problem":{"actions":["checkAgents"],"hint":"Instale o Codex e verifique de novo.","text":"O Codex não está instalado."},"ready":false}],"askFirst":true,"blocked":"Responda à proposta antes de pedir outra coisa.",)"
        R"("turns":[{"answer":"Feito.","changes":[{"after":"2º lugar","before":"3º lugar","what":"Pulso"}],"heard":"Você vai ouvir na próxima troca.","id":"t1","request":[{"kind":"text","text":"Sobe "},{"id":"s4","kind":"song","name":"Pulso"}],"state":"done","undoBlocked":"Você mudou outra coisa depois."},)"
        R"({"answer":"","changes":[{"what":"Passa para a próxima música"}],"id":"t2","proposalId":"p1","question":"A troca já começou. Vale para a próxima?","request":[{"kind":"text","text":"Alonga "},{"fromId":"s1","kind":"transition","name":"Maré → Lume","toId":"s2"}],"state":"proposed"}],)"
        R"("warning":{"resetsAt":"2026-12-24T21:30:00Z","text":"O limite de uso do seu plano do Claude está perto do fim."}})";
    FakeChat fake;
    Session session(&fake);
    CHECK(withoutRevision(session.read()) == R"({"agents":[],"askFirst":false,"turns":[]})");

    auto &now = fake.current;
    now.agents = {
        {chat::Agent::Claude, true},
        {chat::Agent::Codex, false,
         chat::Problem{
             "O Codex não está instalado.", "Instale o Codex e verifique de novo.", {}, {Action::CheckAgents}}}};
    now.agent = chat::Agent::Claude;
    now.askFirst = true;
    now.blocked = "Responda à proposta antes de pedir outra coisa.";
    now.warning = chat::Warning{"O limite de uso do seu plano do Claude está perto do fim.", "2026-12-24T21:30:00Z"};
    Turn done{
        .id = "t1", .request = {chat::Words{"Sobe "}, chat::SongMention{"s4", "Pulso"}}, .state = Turn::State::Done};
    done.answer = "Feito.";
    done.changes = {{"Pulso", "3º lugar", "2º lugar"}};
    done.heard = "Você vai ouvir na próxima troca.";
    done.undoBlocked = "Você mudou outra coisa depois.";
    Turn late{.id = "t2",
              .request = {chat::Words{"Alonga "}, chat::TransitionMention{"s1", "s2", "Maré → Lume"}},
              .state = Turn::State::Proposed};
    late.proposal = "p1";
    late.question = "A troca já começou. Vale para a próxima?";
    late.changes = {{"Passa para a próxima música", {}, {}}};
    now.turns = {done, late};

    const auto [name, event] = session.hear();
    CHECK(name == "chatChanged");
    CHECK(withoutRevision(event) == expected);
    const auto asked = session.read();
    CHECK(withoutRevision(asked) == expected);
    CHECK(encode(asked["revision"]) == encode(event["revision"]));
}

TEST_CASE("The Sala sees automatic rounds and why automatic mode waits or stops", "[chat]")
{
    FakeChat fake;
    Session session(&fake);
    CHECK_FALSE(session.read().has("autoMode"));
    auto &now = fake.current;
    now.autoMode.on = true;
    now.turns = {working("round")};
    now.turns.back().automatic = true;
    const auto running = session.hear().second;
    CHECK(running["autoMode"]["on"].boolean());
    CHECK(running["turns"].array().front()["automatic"].boolean());
    using Status = chat::AutoMode::Mashup::Status;
    now.autoMode.mashups = {{"a", "b", "Maré", "Brisa", Status::Preparing}, {"c", "d", "Lume", "Sol"}};
    const auto planned = session.hear().second;
    const auto &pairs = planned["autoMode"]["mashups"].array();
    REQUIRE(pairs.size() == 2);
    CHECK(pairs.front()["status"].str() == "preparing");
    CHECK(pairs.back()["status"].str() == "queued");
    CHECK(pairs.back()["voiceId"].str() == "c");
    CHECK(pairs.back()["baseId"].str() == "d");
    CHECK(pairs.back()["voice"].str() == "Lume");
    CHECK(pairs.back()["base"].str() == "Sol");
    now.autoMode.mashups[0].status = Status::Ready;
    CHECK(session.hear().second["autoMode"]["mashups"].array().front()["status"].str() == "ready");
    now.autoMode.mashups.clear();

    now.turns.back().state = Turn::State::Done;
    now.autoMode.waiting = "Limite de rodadas atingido.";
    CHECK(encode(session.hear().second["autoMode"]) == R"({"on":true,"waiting":"Limite de rodadas atingido."})");
    now.autoMode = {.problem = chat::Problem{"Sem cota.", {}, {}, {Action::SwitchAgent}}};
    CHECK(encode(session.read()["autoMode"]) ==
          R"({"on":false,"problem":{"actions":["switchAgent"],"text":"Sem cota."}})");
}

TEST_CASE("The page tells every state of a request and what to do about each problem", "[chat]")
{
    FakeChat fake;
    Session session(&fake);
    using State = Turn::State;
    for (const auto &[state, name] :
         {std::pair{State::Working, "working"}, std::pair{State::Proposed, "proposed"}, std::pair{State::Done, "done"},
          std::pair{State::Undone, "undone"}, std::pair{State::Stopped, "stopped"},
          std::pair{State::Declined, "declined"}, std::pair{State::Expired, "expired"},
          std::pair{State::Conflict, "conflict"}, std::pair{State::Failed, "failed"}})
    {
        auto turn = working("t");
        turn.state = state;
        fake.current.turns = {turn};
        CHECK(session.read()["turns"].array()[0]["state"].str() == name);
    }

    auto turn = working("t");
    turn.activity = "Conferindo a fila";
    turn.retrying = chat::Warning{"O Claude Code está tentando de novo sozinho.", {}};
    turn.problem =
        chat::Problem{"Não deu.",
                      {},
                      "2026-12-24T21:30:00Z",
                      {Action::SendAgain, Action::CheckAgents, Action::SwitchAgent, Action::NewConversation}};
    fake.current.turns = {turn};
    const auto sent = session.read()["turns"].array()[0];
    CHECK(sent["activity"].str() == "Conferindo a fila");
    CHECK(encode(sent["retrying"]) == R"({"text":"O Claude Code está tentando de novo sozinho."})");
    CHECK(
        encode(sent["problem"]) ==
        R"({"actions":["sendAgain","checkAgents","switchAgent","newConversation"],"resetsAt":"2026-12-24T21:30:00Z","text":"Não deu."})");
}

TEST_CASE("The page gets the models of each agent, the chosen one and why it no longer works", "[chat]")
{
    // The first agent is the one shown in contract/README.md.
    const std::string expected =
        R"([{"agent":"claude","effort":"high","model":{"id":"sonnet","name":"Sonnet 5.6"},"models":[)"
        R"({"efforts":["low","medium","high","xhigh","max"],"id":"opus","isDefault":true,"isOld":false,"name":"Opus 5.6"},)"
        R"({"efforts":["low","medium","high","xhigh","max"],"id":"sonnet","isDefault":false,"isOld":false,"name":"Sonnet 5.6"},)"
        R"({"efforts":[],"id":"claude-haiku-4-5-20251001","isDefault":false,"isOld":true,"name":"Haiku 4.5"}],"ready":true},)"
        R"({"agent":"codex","model":{"id":"gpt-5","name":"GPT-5"},)"
        R"("modelProblem":{"actions":["chooseModel"],"text":"O modelo GPT-5 não está mais disponível."},"ready":true}])";
    using enum chat::Effort;
    const std::vector all{Low, Medium, High, VeryHigh, Max};
    chat::AgentStatus claude{chat::Agent::Claude, true}, codex{chat::Agent::Codex, true};
    claude.models = {{"opus", "Opus 5.6", all, true, false},
                     {"sonnet", "Sonnet 5.6", all, false, false},
                     {"claude-haiku-4-5-20251001", "Haiku 4.5", {}, false, true}};
    claude.model = {"sonnet", "Sonnet 5.6"};
    claude.effort = High;
    codex.model = {"gpt-5", "GPT-5"};
    codex.modelProblem = chat::Problem{"O modelo GPT-5 não está mais disponível.", {}, {}, {Action::ChooseModel}};
    FakeChat fake;
    fake.current.agents = {claude, codex};
    Session session(&fake);
    CHECK(encode(session.hear().second["agents"]) == expected);
    CHECK(encode(session.read()["agents"]) == expected);
}

TEST_CASE("The text of the AI arrives in pieces, without the conversation again", "[chat]")
{
    FakeChat fake;
    Session session(&fake);
    for (int i = 0; i < 200; ++i)
    {
        auto old = working(generateId(), std::string(500, 'a'));
        old.state = Turn::State::Done;
        fake.current.turns.push_back(old);
    }
    fake.current.turns.push_back(working("t"));
    auto revision = session.hear().second["revision"].number();
    CHECK_FALSE(encodeChat(session.services));

    // An accented letter takes more than one byte, and it still arrives whole.
    for (const std::string piece : {"Maré ", "já ", "está ", "na fila."})
    {
        fake.current.turns.back().answer += piece;
        const auto [name, event] = session.hear();
        CHECK(name == "chatText");
        CHECK(event["turnId"].str() == "t");
        CHECK(event["text"].str() == piece);
        // Each piece only fits the state right before it, so the page notices when one is missing.
        CHECK(event["revision"].number() == ++revision);
        CHECK(encode(event).size() < 100);
        CHECK_FALSE(encodeChat(session.services));
    }
    // A page that opens in the middle gets all of it, and the next piece fits what it got.
    fake.current.turns.back().answer += " Vou";
    const auto opened = session.read();
    CHECK(opened["turns"].array().back()["answer"].str() == "Maré já está na fila. Vou");
    CHECK_FALSE(encodeChat(session.services));
    fake.current.turns.back().answer += " mudar.";
    const auto [name, event] = session.hear();
    CHECK(name == "chatText");
    CHECK(event["text"].str() == " mudar.");
    CHECK(event["revision"].number() == opened["revision"].number() + 1);

    // What is not only more text goes whole: another state with the last words, and an answer that was written again.
    fake.current.turns.back().answer += " Pronto.";
    fake.current.turns.back().state = Turn::State::Done;
    CHECK(session.hear().first == "chatChanged");
    fake.current.turns.back().answer = "Outra coisa.";
    CHECK(session.hear().first == "chatChanged");
    fake.current.turns.clear();
    CHECK(session.hear().first == "chatChanged");

    // The page stays open when another session starts.
    const auto last = session.read()["revision"].number();
    FakeChat other;
    Session next(&other);
    CHECK(next.read()["revision"].number() > last);
}

TEST_CASE("Each request reaches the chat once and brings the new state, or the reason of the refusal", "[chat]")
{
    FakeChat fake;
    Session session(&fake);
    const auto check = [&](const std::string &action, const std::string &call) {
        INFO(action);
        fake.calls.clear();
        const auto answer = session.ask(request(action));
        INFO(encode(answer));
        REQUIRE(answer["ok"].boolean());
        CHECK(fake.calls == std::vector{call});
        CHECK(answer["chat"]["blocked"].str() == call);
    };
    const std::vector<std::pair<std::string, std::string>> refusable{
        {R"({"kind":"setAutoMode","on":true})", "auto mode on"},
        {R"({"kind":"setAutoMode","on":false})", "auto mode off"},
        {R"({"kind":"chooseAgent","agent":"claude"})", "choose claude"},
        {R"({"kind":"chooseAgent","agent":"codex"})", "choose codex"},
        {R"({"kind":"chooseAgent","agent":"openrouter"})", "choose openrouter"},
        {R"({"kind":"chooseModel","agent":"openrouter","model":"deepseek/deepseek-chat-v3.1:free"})",
         "model openrouter deepseek/deepseek-chat-v3.1:free"},
        {R"({"kind":"send","request":[{"kind":"text","text":"Troca "},{"kind":"song","id":"s3","name":"Pulso"},)"
         R"({"kind":"text","text":" e\nalonga "},{"kind":"transition","fromId":"s1","toId":"s2","name":"Maré → Lume"}]})",
         "send [Troca ] song s3=Pulso [ e\nalonga ] transition s1>s2=Maré → Lume"},
        {R"({"kind":"sendAgain","turnId":"t"})", "again t"},
        {R"({"kind":"applyRest","turnId":"t"})", "rest t"},
        {R"({"kind":"chooseModel","agent":"claude","model":"sonnet","effort":"xhigh"})", "model claude sonnet 3"},
        {R"({"kind":"chooseModel","agent":"codex","model":"gpt-6.1-sol"})", "model codex gpt-6.1-sol"},
        {R"({"kind":"chooseModel","agent":"claude"})", "model claude default"},
        {R"({"kind":"stop","turnId":"t"})", "stop t"},
        {R"({"kind":"accept","proposalId":"p"})", "accept p"},
        {R"({"kind":"decline","turnId":"t"})", "decline t"},
        {R"({"kind":"undo","turnId":"t"})", "undo t"},
    };
    for (const auto &[action, call] : refusable)
        check(action, call);
    check(R"({"kind":"checkAgents"})", "check");
    check(R"({"kind":"setAskFirst","on":true})", "ask first");
    check(R"({"kind":"setAskFirst","on":false})", "apply at once");
    check(R"({"kind":"newConversation"})", "new");

    fake.refusal = CommandError{ErrorCode::NotFound, "Esta proposta já mudou. Confira a nova."};
    for (const auto &[action, call] : refusable)
    {
        INFO(action);
        const auto answer = session.ask(request(action));
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["code"].str() == "NotFound");
        CHECK(answer["error"]["message"].str() == fake.refusal->message);
    }

    // Without a good id, the rest of a request never reaches the chat.
    fake.calls.clear();
    for (const auto &[action, code] :
         {std::pair{R"({"kind":"applyRest"})", "MissingField"}, std::pair{R"({"kind":"setAutoMode"})", "MissingField"},
          std::pair{R"({"kind":"setAutoMode","on":1})", "WrongType"},
          std::pair{R"({"kind":"applyRest","turnId":7})", "WrongType"},
          std::pair{R"({"kind":"applyRest","turnId":"t","rest":[]})", "UnknownField"},
          std::pair{R"({"kind":"chooseModel","model":"sonnet"})", "MissingField"},
          std::pair{R"({"kind":"chooseModel","agent":"claude","effort":"ultra"})", "InvalidValue"}})
    {
        INFO(action);
        const auto answer = session.ask(request(action));
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["code"].str() == code);
    }

    // A mention without its id never leaves the page.
    const auto nameless = session.ask(request(R"({"kind":"send","request":[{"kind":"song","name":"Pulso"}]})"));
    REQUIRE_FALSE(nameless["ok"].boolean());
    CHECK(nameless["error"]["path"].str() == "action.request[0].id");
    CHECK(fake.calls.empty());
    CHECK(session.bus.revision() == 0);
}

TEST_CASE("A request in conflict comes with its problem and does not hold the next one", "[chat]")
{
    FakeChat fake;
    Session session(&fake);
    auto turn = working("t");
    turn.state = Turn::State::Conflict;
    turn.changes = {{"Pulso", "3º lugar", "2º lugar"}};
    turn.problem = chat::Problem{"Você mudou Pulso enquanto a IA trabalhava.", {}, {}, {Action::SendAgain}};
    fake.current.turns = {turn};
    const auto now = session.read();
    CHECK_FALSE(now.object().contains("blocked"));
    const auto sent = now["turns"].array()[0];
    CHECK(sent["changes"].array().size() == 1);
    CHECK(encode(sent["problem"]) ==
          R"({"actions":["sendAgain"],"text":"Você mudou Pulso enquanto a IA trabalhava."})");
    // The bridge does not judge: whoever implements the chat turns the old one into Declined.
    REQUIRE(
        session.ask(request(R"({"kind":"send","request":[{"kind":"text","text":"Outra coisa"}]})"))["ok"].boolean());
    CHECK(fake.calls == std::vector<std::string>{"send [Outra coisa]"});
}

TEST_CASE("The time left, the expired proposal and the songs that started reach the page", "[chat]")
{
    FakeChat fake;
    Session session(&fake);
    using State = Turn::State;
    auto turn = working("t");
    turn.state = State::Proposed;
    turn.proposal = "p";
    turn.timeLeft = 80;
    fake.current.turns = {turn};
    CHECK(session.hear().second["turns"].array()[0]["timeLeft"].number() == 80);
    // Each second is news, and it goes whole, because it is not text of the AI.
    fake.current.turns[0].timeLeft = 79;
    const auto [name, event] = session.hear();
    CHECK(name == "chatChanged");
    CHECK(event["turns"].array()[0]["timeLeft"].number() == 79);
    CHECK_FALSE(encodeChat(session.services));

    turn.state = State::Conflict;
    turn.timeLeft.reset();
    turn.started = {{"s2", "Lume"}, {"s7", "Lume"}};
    turn.problem = chat::Problem{"Nada foi aplicado.", {}, {}, {Action::ApplyRest, Action::SendAgain}};
    fake.current.turns = {turn};
    const auto conflict = session.hear().second["turns"].array()[0];
    // In the order they came, and two songs with the same name are still two.
    CHECK(encode(conflict["started"]) == R"([{"id":"s2","name":"Lume"},{"id":"s7","name":"Lume"}])");
    CHECK(encode(conflict["problem"]["actions"]) == R"(["applyRest","sendAgain"])");

    turn.started.clear();
    turn.problem.reset();
    turn.state = State::Expired;
    for (const bool moved : {true, false})
    {
        turn.movedOn = moved;
        fake.current.turns = {turn};
        const auto expired = session.hear().second["turns"].array()[0];
        CHECK(expired["state"].str() == "expired");
        CHECK(expired["movedOn"].boolean() == moved);
    }

    // Each one belongs to one state, even if the chat forgets to clean it.
    turn.timeLeft = 5;
    turn.started = {{"s2", "Lume"}};
    turn.movedOn = true;
    for (const auto state : {State::Working, State::Proposed, State::Done, State::Undone, State::Stopped,
                             State::Declined, State::Expired, State::Conflict, State::Failed})
    {
        turn.state = state;
        fake.current.turns = {turn};
        const auto sent = session.read()["turns"].array()[0];
        INFO(encode(sent));
        CHECK(sent.has("timeLeft") == (state == State::Proposed));
        CHECK(sent.has("started") == (state == State::Conflict));
        CHECK(sent.has("movedOn") == (state == State::Expired));
    }
}

TEST_CASE("The contract refuses a time or a started song that is wrong", "[chat]")
{
    const auto refusal = [](const std::string &field) -> std::string {
        const auto turn = parse(R"({"id":"t","request":[],"state":"proposed","answer":"","changes":[],)" + field + "}");
        try
        {
            validate(turn, definitions()["ChatTurn"]);
        }
        catch (const Error &error)
        {
            return error.code + " " + error.path;
        }
        return {};
    };
    CHECK(refusal(R"("timeLeft":1)").empty());
    CHECK(refusal(R"("timeLeft":120)").empty());
    CHECK(refusal(R"("timeLeft":0)") == "OutOfRange timeLeft");
    CHECK(refusal(R"("timeLeft":121)") == "OutOfRange timeLeft");
    CHECK(refusal(R"("timeLeft":9.5)") == "WrongType timeLeft");
    CHECK(refusal(R"("timeLeft":"9")") == "WrongType timeLeft");
    CHECK(refusal(R"("started":[{"id":"s2","name":"Lume"}])").empty());
    CHECK(refusal(R"("started":[{"name":"Lume"}])") == "MissingField started[0].id");
    CHECK(refusal(R"("started":[{"id":"s2"}])") == "MissingField started[0].name");
    CHECK(refusal(R"("started":["Lume"])") == "WrongType started[0]");
    // What is left to apply stays in the engine.
    CHECK(refusal(R"("rest":[])") == "UnknownField rest");
}

TEST_CASE("The app keeps the place and the size of the chat, and nothing else changes", "[chat]")
{
    FakeChat fake;
    Session session(&fake);
    const auto keep = [&](const std::string &layout) {
        return session.ask(request(R"({"kind":"setLayout","layout":)" + layout + "}"));
    };
    // An app that cannot keep it says so, and the page starts with the usual place.
    CHECK_FALSE(session.read().has("layout"));
    CHECK(keep(R"({"place":"side"})")["error"]["code"].str() == "Unavailable");

    ChatLayout kept;
    session.services.chatLayout = [&] { return kept; };
    session.services.keepChatLayout = [&](const ChatLayout &layout) { kept = layout; };
    const auto before = session.read();
    CHECK(encode(before["layout"]) == R"({"place":"bottom"})");
    for (const auto &[text, wanted] :
         {std::pair{R"({"height":250,"place":"side","width":480})", ChatLayout{true, 250, 480}},
          std::pair{R"({"place":"side","width":480})", ChatLayout{true, std::nullopt, 480}},
          std::pair{R"({"place":"bottom"})", ChatLayout{}}})
    {
        INFO(text);
        const auto answer = keep(text);
        REQUIRE(answer["ok"].boolean());
        CHECK(kept == wanted);
        CHECK(encode(answer["chat"]["layout"]) == text);
        CHECK(answer["chat"]["revision"].number() == before["revision"].number());
    }
    CHECK_FALSE(encodeChat(session.services));
    CHECK(fake.calls.empty());
    for (const auto *wrong : {R"({"place":"top"})", R"({"width":480})", R"({"place":"side","width":0})",
                              R"({"place":"side","width":10001})", R"({"place":"side","height":2.5})"})
    {
        INFO(wrong);
        CHECK_FALSE(keep(wrong)["ok"].boolean());
        CHECK(kept == ChatLayout{});
    }
}

TEST_CASE("A chat that did not open says why and takes no request", "[chat]")
{
    FakeChat fake;
    fake.current.failed = "O chat não abriu.";
    Session session(&fake);
    CHECK(withoutRevision(session.read()) ==
          R"({"agents":[],"askFirst":false,"failed":"O chat não abriu.","turns":[]})");
    const auto answer = session.ask(request(R"({"kind":"newConversation"})"));
    REQUIRE_FALSE(answer["ok"].boolean());
    CHECK(answer["error"]["code"].str() == "Unavailable");
    CHECK(fake.calls.empty());

    fake.current.failed.reset();
    CHECK_FALSE(session.hear().second.object().contains("failed"));
    CHECK(session.ask(request(R"({"kind":"newConversation"})"))["ok"].boolean());
}

TEST_CASE("Without a chat, the page hears that there is none and the rest works", "[chat]")
{
    Session session(nullptr);
    for (const std::string text : {std::string(R"({"op":"readChat"})"), request(R"({"kind":"newConversation"})")})
    {
        const auto answer = session.ask(text);
        REQUIRE_FALSE(answer["ok"].boolean());
        CHECK(answer["error"]["code"].str() == "Unavailable");
    }
    CHECK(session.ask(R"({"op":"readProject"})")["ok"].boolean());
}

TEST_CASE("A problem carries its cause code and the chat carries the system, without guessing from text",
          "[chat][setup]")
{
    FakeChat fake;
    Session session(&fake);
    using Code = chat::Problem::Code;
    const std::vector<std::pair<Code, std::string>> codes{
        {Code::AgentNotInstalled, "agent_not_installed"},
        {Code::AgentNotReleased, "agent_not_released"},
        {Code::AgentOutdated, "agent_outdated"},
        {Code::AgentNotResponding, "agent_not_responding"},
        {Code::WindowsCmdUnsupported, "windows_cmd_unsupported"},
        {Code::WindowsShellMissing, "windows_shell_missing"},
        {Code::NotLoggedIn, "not_logged_in"},
        {Code::AccountBlocked, "account_blocked"},
        {Code::UsageLimitReached, "usage_limit_reached"},
        {Code::OutOfCredit, "out_of_credit"},
        {Code::NoConnection, "no_connection"},
        {Code::ServiceUnavailable, "service_unavailable"},
        {Code::ConversationTooLong, "conversation_too_long"},
        {Code::IsolationRejected, "isolation_rejected"},
        {Code::IsolationBlocked, "isolation_blocked"},
        {Code::BridgeCrashed, "bridge_crashed"},
        {Code::BridgeNotContained, "bridge_not_contained"},
        {Code::BridgeNotOpened, "bridge_not_opened"},
        {Code::BridgeMissing, "bridge_missing"},
        {Code::ModelRefused, "model_refused"},
        {Code::AgentError, "agent_error"},
    };
    for (const auto &[code, name] : codes)
    {
        INFO(name);
        fake.current.agents = {
            {chat::Agent::Claude, false, chat::Problem{"Algo falhou.", "Dica.", {}, {Action::CheckAgents}, code}}};
        auto turn = working("t");
        turn.state = Turn::State::Failed;
        turn.problem = chat::Problem{"Algo falhou.", {}, {}, {Action::SendAgain}, code};
        fake.current.turns = {turn};

        const auto sent = session.read();
        const auto agentProblem = sent["agents"].array()[0]["problem"];
        REQUIRE(agentProblem.has("code"));
        CHECK(agentProblem["code"].str() == name);
        const auto turnProblem = sent["turns"].array()[0]["problem"];
        REQUIRE(turnProblem.has("code"));
        CHECK(turnProblem["code"].str() == name);
    }

    // Absent for conflicts and other problems that did not come from an agent or the bridge.
    fake.current.agents.clear();
    auto conflict = working("t");
    conflict.state = Turn::State::Conflict;
    conflict.problem = chat::Problem{"Você mudou a fila.", {}, {}, {Action::SendAgain}};
    fake.current.turns = {conflict};
    CHECK_FALSE(session.read()["turns"].array()[0]["problem"].has("code"));

    // Operating system of the computer, absent when the host did not say.
    CHECK_FALSE(session.read().has("system"));
    for (const auto &[system, name] :
         {std::pair{chat::System::Windows, "windows"}, std::pair{chat::System::Linux, "linux"}})
    {
        fake.current.system = system;
        const auto sent = session.read();
        REQUIRE(sent.has("system"));
        CHECK(sent["system"].str() == name);
    }

    // The schema rejects unknown codes and unknown systems.
    const auto invalidProblem = parse(R"({"code":"made_up","text":"Erro","actions":[]})");
    CHECK_THROWS_AS(validate(invalidProblem, definitions()["ChatProblem"]), Error);
    const auto invalidSystem = parse(R"({"revision":1,"system":"macos","agents":[],"askFirst":false,"turns":[]})");
    CHECK_THROWS_AS(validate(invalidSystem, definitions()["ChatStatus"]), Error);
}

TEST_CASE("Account operations and status validate against the schema and keep backward compatibility",
          "[chat][accounts]")
{
    FakeChat fake;
    Session session(&fake);
    fake.current.activeAccountId = "11111111-1111-4111-8111-111111111111";
    fake.current.accounts = {
        {chat::kDefaultClaudeAccountId, chat::Agent::Claude, "Claude Code", chat::kDefaultClaudeAccountColor, "", true,
         true, chat::AccountState::Connected},
        {"11111111-1111-4111-8111-111111111111",
         chat::Agent::Claude,
         "Trabalho",
         "#3b82f6",
         "C:\\fake-accounts\\work",
         true,
         false,
         chat::AccountState::FolderMissing,
         chat::Problem{"A pasta não existe.",
                       "Confira o caminho.",
                       "",
                       {Action::CheckAgents},
                       chat::Problem::Code::AccountFolderMissing},
         {},
         {},
         {},
         {},
         true,
         "2026-12-26T21:30:00Z"},
    };

    fake.current.accounts.push_back({chat::kDefaultOpenRouterAccountId, chat::Agent::OpenRouter, "OpenRouter",
                                     chat::kDefaultOpenRouterAccountColor, "", true, true,
                                     chat::AccountState::Connected});

    const auto sent = session.read();
    validate(sent, definitions()["ChatStatus"]);
    CHECK(sent["accounts"].array().back()["agent"].str() == "openrouter");
    CHECK(sent["activeAccountId"].str() == "11111111-1111-4111-8111-111111111111");
    REQUIRE(sent["accounts"].array().size() == 3);
    CHECK(sent["accounts"].array()[1]["state"].str() == "folder_missing");
    CHECK(sent["accounts"].array()[1]["problem"]["code"].str() == "account_folder_missing");
    CHECK(sent["accounts"].array()[1]["quotaExhausted"].boolean());
    CHECK(sent["accounts"].array()[1]["quotaResetsAt"].str() == "2026-12-26T21:30:00Z");

    const std::vector<std::pair<std::string, std::string>> ops{
        {R"({"kind":"addAccount","agent":"claude","name":"Trabalho","color":"#3b82f6","folder":"C:\\work"})",
         "add account claude Trabalho #3b82f6 C:\\work on"},
        {R"({"kind":"updateAccount","id":"acc-1","name":"Estúdio","enabled":false})",
         "update account acc-1 Estúdio - - off"},
        {R"({"kind":"removeAccount","id":"acc-1"})", "remove account acc-1"},
        {R"({"kind":"chooseAccount","id":"acc-1"})", "choose account acc-1"},
        {R"({"kind":"chooseAccount","id":"acc-1","resumeAutoMode":true})", "choose account acc-1 resume"},
    };
    for (const auto &[action, expected] : ops)
    {
        fake.calls.clear();
        const auto answer = session.ask(request(action));
        INFO(encode(answer));
        REQUIRE(answer["ok"].boolean());
        CHECK(fake.calls == std::vector{expected});
    }
}
} // namespace
