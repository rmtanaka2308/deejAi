// Acceptance tests for one request to the AI, from the text to the project (RF-10, RF-12, ADR 0012). The project, the
// Sala, the draft and the tools are the real ones. The agent, the clock of the music and the files are simulated, and
// nothing here opens a connection or a process.
#include "AiRequest.h"
#include "JobManager.h"
#include "TestMusic.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <map>
#include <thread>
#include <utility>

namespace
{
using namespace deejai;
using Names = std::vector<std::string>;
using Phase = chat::AiRequest::Phase;
using How = chat::AiRequest::Ending::How;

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

struct Desk
{
    CommandBus bus, otherProject;
    Playhead playhead;
    NoAnalyses analyses;
    // By media. The Sala only hears of them while `knowsBeat`.
    std::map<Id, std::shared_ptr<const media::AudioAnalysis>> tunes;
    bool knowsBeat = false;
    // How many times the Sala asked for the order of the queue.
    int ordersAsked = 0;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;
    std::unique_ptr<DraftSession> drafts;
    std::unique_ptr<mcp::RoomTools> tools;
    Agent agent;
    std::unique_ptr<chat::AiRequest> request;
    bool toolsAreOpen = false, asksFirst = false;
    int proposals = 0;
    std::vector<chat::AiRequest::Ending> endings;

    Desk()
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &asked, const CommandBus &) -> JobManager::Preparation {
            const auto id = generateId();
            const auto tune = std::make_shared<const media::AudioAnalysis>(mix::test::music(id, 120));
            tunes[id] = tune;
            JobDefinition job;
            job.kind = JobKind::ImportMedia;
            job.editsProject = true;
            job.run = [id, length = tune->durationSamples](JobContext &context) -> JobOutcome {
                if (!context.enterFinalStage())
                    return JobCancelled{};
                return JobSuccess{ImportResult{id},
                                  "Import",
                                  {ImportMediaCommand{id, "media/" + id + ".wav", "hash-" + id, length, "", ""}}};
            };
            REQUIRE(std::holds_alternative<ImportJob>(asked));
            return job;
        };
        options.onChange = [this](const JobStatus &status) {
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        room = std::make_unique<room::Room>(
            bus, *jobs, playhead, analyses, [] {}, [] {},
            room::Rhythm{[this](const Id &media) { return knowsBeat ? tunes.at(media) : nullptr; },
                         [](const Id &, double) { return true; }},
            room::Ordering{[this](std::function<void()> work) {
                ++ordersAsked;
                work();
            }});
        drafts = std::make_unique<DraftSession>(
            bus, [this](const auto &commands, const auto &after) { return room->assemble(commands, after); },
            [this](const auto &commands, const auto &current) { return room::refit(commands, current, room->held()); });
        tools = std::make_unique<mcp::RoomTools>(mcp::RoomTools::Services{*drafts, *room, analyses});
        request = std::make_unique<chat::AiRequest>(
            chat::AiRequest::Services{*drafts, *tools, *room, agent, [this] { toolsAreOpen = true; },
                                      [this] { toolsAreOpen = false; }},
            chat::AiRequest::Callbacks{[this] {
                                           ++proposals;
                                           if (!asksFirst)
                                               CHECK_FALSE(request->accept());
                                       },
                                       [this](const auto &ending) { endings.push_back(ending); }});
        room->add({"/a.wav", "/b.wav", "/c.wav"});
        const auto until = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        const auto isReady = [this] {
            const auto state = room->state();
            return state.playback && state.queue.size() == 2 &&
                   std::ranges::all_of(state.queue, &room::QueuedSong::ready);
        };
        while (!isReady() && std::chrono::steady_clock::now() < until)
        {
            jobs->pump();
            room->update();
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        REQUIRE(isReady());
        REQUIRE(order() == Names{"a", "b", "c"});
    }
    ~Desk()
    {
        request.reset();
        room.reset();
        jobs.reset();
    }

    void turn()
    {
        jobs->pump();
        room->update();
        if (request)
            request->update();
    }
    Names order() const
    {
        Names names;
        for (const auto &entry : bus.snapshot().queue)
            names.push_back(entry.fileName.substr(0, entry.fileName.find('.')));
        return names;
    }
    Id id(const std::string &name) const
    {
        for (const auto &entry : bus.snapshot().queue)
            if (entry.fileName == name + ".wav")
                return entry.id;
        FAIL("Not in the queue: " << name);
        return {};
    }
    // The analyses of all the songs end, so the app wants to order the queue.
    void learn()
    {
        knowsBeat = true;
        JobStatus done;
        done.kind = JobKind::AnalyzeMedia;
        done.state = JobState::Done;
        room->jobChanged(done);
    }

    mcp::ToolResult use(const std::string &name, wire::Object arguments = {})
    {
        for (const auto &tool : tools->tools())
            if (tool.name == name)
                return tool.run(arguments);
        FAIL("No such tool: " << name);
        return {};
    }
    void remove(const std::string &name)
    {
        const auto result = use("remove_from_queue", {{"songId", id(name)}});
        INFO(result.text);
        REQUIRE_FALSE(result.isError);
    }
    void begin(const std::string &text = "Tira a última")
    {
        REQUIRE_FALSE(request->start("Pedido", text));
        REQUIRE(request->phase() == Phase::Working);
        REQUIRE(agent.texts.back() == text);
        agent.accepting.back()({});
    }
    bool endTurn(bool interrupted = false)
    {
        return request->agentSaid(agent::TurnCompleted{"Pronto.", interrupted});
    }
    // Nothing is left of the request.
    void checkIdle()
    {
        CHECK(request->phase() == Phase::Idle);
        CHECK(request->draft() == nullptr);
        CHECK(drafts->canOpen() == DraftSession::Opening::Free);
        CHECK_FALSE(toolsAreOpen);
        CHECK(tools->pending().empty());
    }
};
} // namespace

TEST_CASE("All that a request does enters in one step, and one undo takes all of it back", "[ai_request]")
{
    Desk desk;
    desk.asksFirst = GENERATE(false, true);
    INFO((desk.asksFirst ? "asks first" : "enters at once"));
    const auto before = desk.bus.snapshot();
    desk.begin();
    REQUIRE(desk.toolsAreOpen);
    REQUIRE(desk.request->agentSaid(agent::ToolCall{"1", "remove_from_queue"}));
    desk.remove("c");
    REQUIRE_FALSE(desk.use("move_in_queue", {{"songId", desk.id("b")}}).isError);
    REQUIRE_FALSE(desk.use("play").isError);
    desk.turn();
    REQUIRE(desk.bus.snapshot() == before);
    REQUIRE(desk.request->draft() != nullptr);
    REQUIRE(desk.request->draft()->snapshot().queue.size() == 2);

    REQUIRE(desk.endTurn());
    REQUIRE(desk.proposals == 1);
    // From here on the agent changes nothing.
    REQUIRE_FALSE(desk.toolsAreOpen);
    if (desk.asksFirst)
    {
        REQUIRE(desk.request->phase() == Phase::Proposed);
        desk.turn();
        REQUIRE(desk.bus.snapshot() == before);
        REQUIRE(desk.endings.empty());
        REQUIRE_FALSE(desk.request->accept());
    }
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == How::Applied);
    REQUIRE_FALSE(desk.endings[0].error);
    REQUIRE(desk.order().size() == 2);
    // What happens at once comes after the edits.
    REQUIRE(desk.playhead.now.state == Transport::State::playing);
    desk.checkIdle();

    REQUIRE_FALSE(desk.room->pause());
    REQUIRE(desk.bus.undo().ok);
    REQUIRE(desk.bus.snapshot().queue == before.queue);
}

TEST_CASE("When something cannot happen at once, the edits stay and the reason is told", "[ai_request]")
{
    Desk desk;
    desk.begin();
    desk.remove("c");
    // Nothing played yet.
    REQUIRE_FALSE(desk.use("play_next").isError);
    REQUIRE(desk.endTurn());
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == How::Applied);
    REQUIRE(desk.endings[0].error);
    REQUIRE(desk.order() == Names{"a", "b"});
    desk.checkIdle();
}

TEST_CASE("Playing a song that already is the next one does not undo what the person did with it", "[ai_request]")
{
    Desk desk;
    desk.asksFirst = true;
    desk.begin();
    // The draft has nothing to move.
    REQUIRE_FALSE(desk.use("play_song", {{"songId", desk.id("b")}}).isError);
    const bool hasEdit = GENERATE(false, true);
    INFO((hasEdit ? "with an edit" : "alone"));
    if (hasEdit)
    {
        const auto media = desk.bus.snapshot().queue.front().mediaId.value();
        REQUIRE_FALSE(desk.use("add_to_queue", {{"mediaId", media}}).isError);
    }
    REQUIRE(desk.endTurn());
    const bool isRemoved = GENERATE(false, true);
    INFO((isRemoved ? "removed" : "moved"));
    if (isRemoved)
        REQUIRE_FALSE(desk.room->remove(desk.id("b")));
    else
        REQUIRE_FALSE(desk.room->move(desk.id("b"), desk.id("c")));
    const auto before = desk.bus.snapshot();
    const auto step = desk.bus.lastEdit();

    REQUIRE_FALSE(desk.request->accept());
    REQUIRE(desk.endings.size() == 1);
    CHECK(desk.endings[0].how == How::Conflict);
    REQUIRE(desk.endings[0].answer.conflicts.size() == 1);
    CHECK(desk.endings[0].answer.conflicts[0].kind ==
          (isRemoved ? ConflictKind::QueueEntry : ConflictKind::QueueOrder));
    CHECK(desk.bus.snapshot() == before);
    CHECK(desk.bus.lastEdit() == step);
    CHECK(desk.playhead.now.state == Transport::State::stopped);
    desk.checkIdle();
}

TEST_CASE("When only playing a song changes the queue, the request says so and has one step", "[ai_request]")
{
    Desk desk;
    desk.asksFirst = true;
    const bool playsTwo = GENERATE(false, true);
    INFO((playsTwo ? "two songs, moved by the person as the AI did" : "the first one, that nobody heard"));
    desk.begin();
    if (playsTwo)
        REQUIRE_FALSE(desk.use("play_song", {{"songId", desk.id("c")}, {"change", "cut"}}).isError);
    REQUIRE_FALSE(desk.use("play_song", {{"songId", desk.id("b")}, {"change", "cut"}}).isError);
    REQUIRE(desk.endTurn());
    if (playsTwo)
    {
        REQUIRE_FALSE(desk.room->move(desk.id("c"), desk.id("a")));
        REQUIRE_FALSE(desk.room->move(desk.id("b"), desk.id("a")));
    }
    const auto before = desk.bus.snapshot().queue;
    const auto step = desk.bus.lastEdit();

    REQUIRE_FALSE(desk.request->accept());
    REQUIRE(desk.endings.size() == 1);
    CHECK_FALSE(desk.endings[0].error);
    CHECK(desk.endings[0].how == How::Applied);
    CHECK(desk.playhead.now.state == Transport::State::playing);
    CHECK(desk.order() == (playsTwo ? Names{"c", "b", "a"} : Names{"b", "a", "c"}));
    CHECK(desk.bus.lastEdit() != step);
    desk.checkIdle();

    REQUIRE_FALSE(desk.room->pause());
    REQUIRE(desk.bus.undo().ok);
    CHECK(desk.bus.lastEdit() == step);
    CHECK(desk.bus.snapshot().queue == before);
}

TEST_CASE("Going to the next song by its name is no step when nothing moves", "[ai_request]")
{
    Desk desk;
    REQUIRE_FALSE(desk.room->play());
    desk.playhead.now.sample = rate;
    desk.turn();
    const auto step = desk.bus.lastEdit();
    desk.begin();
    REQUIRE_FALSE(desk.use("play_song", {{"songId", desk.id("b")}, {"change", "cut"}}).isError);
    REQUIRE(desk.endTurn());
    REQUIRE(desk.endings.size() == 1);
    CHECK(desk.endings[0].how == How::NothingChanged);
    CHECK_FALSE(desk.endings[0].error);
    CHECK(desk.room->state().playback->song.id == desk.id("b"));
    CHECK(desk.order() == Names{"a", "b", "c"});
    CHECK(desk.bus.lastEdit() == step);
}

TEST_CASE("The end tells what happened at once, in order, and what could not", "[ai_request]")
{
    Desk desk;
    const bool hasNext = GENERATE(false, true);
    INFO((hasNext ? "all of it happens" : "the second one cannot"));
    desk.begin();
    if (!hasNext)
    {
        desk.remove("b");
        desk.remove("c");
    }
    for (const auto *tool : {"play", "play_next", "pause"})
        REQUIRE_FALSE(desk.use(tool).isError);
    const auto asked = desk.tools->pending();
    REQUIRE(asked.size() == 3);
    REQUIRE(desk.endTurn());
    REQUIRE(desk.endings.size() == 1);
    const auto &ending = desk.endings[0];
    CHECK(ending.how == (hasNext ? How::NothingChanged : How::Applied));
    CHECK(ending.error.has_value() == !hasNext);
    CHECK(ending.happened == (hasNext ? asked : Names{asked[0]}));
    CHECK(ending.couldNot == (hasNext ? std::nullopt : std::optional(asked[1])));
    CHECK(desk.playhead.now.state == (hasNext ? Transport::State::paused : Transport::State::playing));
}

TEST_CASE("A request waits for the end of a drag, both to open and to enter", "[ai_request]")
{
    Desk desk;
    REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
    REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
    for (int i = 0; i < 3; ++i)
        desk.turn();
    REQUIRE(desk.request->phase() == Phase::Waiting);
    // The agent only hears of it after the draft opens.
    REQUIRE(desk.agent.texts.empty());
    REQUIRE_FALSE(desk.toolsAreOpen);
    REQUIRE(desk.bus.commitTransaction().ok);
    desk.turn();
    REQUIRE(desk.request->phase() == Phase::Working);
    REQUIRE(desk.agent.texts == Names{"Tira a última"});
    desk.agent.accepting.back()({});
    desk.remove("c");

    REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
    REQUIRE(desk.endTurn());
    desk.turn();
    REQUIRE(desk.request->phase() == Phase::Entering);
    REQUIRE(desk.order().size() == 3);
    REQUIRE(desk.bus.commitTransaction().ok);
    desk.turn();
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == How::Applied);
    REQUIRE(desk.order() == Names{"a", "b"});
}

TEST_CASE("Another request is refused while there is one, which goes on", "[ai_request]")
{
    Desk desk;
    const bool isWaiting = GENERATE(false, true);
    if (isWaiting)
    {
        REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
        REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
        REQUIRE(desk.request->start("Outro", "Toca"));
        REQUIRE(desk.bus.commitTransaction().ok);
        desk.turn();
    }
    else
    {
        REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
        REQUIRE(desk.request->start("Outro", "Toca"));
    }
    REQUIRE(desk.request->phase() == Phase::Working);
    REQUIRE(desk.agent.texts == Names{"Tira a última"});
    REQUIRE(desk.endings.empty());
    desk.remove("c");
    REQUIRE(desk.endTurn());
    REQUIRE(desk.order() == Names{"a", "b"});
    REQUIRE(desk.endings.size() == 1);
}

TEST_CASE("Stopping at any point leaves the project as it was", "[ai_request]")
{
    Desk desk;
    desk.asksFirst = true;
    const auto before = desk.bus.snapshot();
    const std::string when = GENERATE("before it opens", "before the agent accepts", "during the tools",
                                      "during the answer", "while it waits for the person", "while it waits to enter");
    INFO(when);
    const bool isWaiting = when == "before it opens";
    if (isWaiting)
    {
        REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
        REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
        REQUIRE(desk.request->phase() == Phase::Waiting);
    }
    else if (when == "before the agent accepts")
    {
        REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
        REQUIRE(desk.request->phase() == Phase::Working);
    }
    else
    {
        desk.begin();
        REQUIRE(desk.request->agentSaid(agent::ToolCall{"1", "remove_from_queue"}));
        desk.remove("c");
        REQUIRE_FALSE(desk.use("play").isError);
        if (when != "during the tools")
        {
            REQUIRE(desk.request->agentSaid(agent::ToolResult{"1", "remove_from_queue"}));
            REQUIRE(desk.request->agentSaid(agent::TextDelta{"Tirei"}));
        }
        if (when.starts_with("while"))
            REQUIRE(desk.endTurn());
        if (when == "while it waits to enter")
        {
            REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
            REQUIRE_FALSE(desk.request->accept());
            REQUIRE(desk.request->phase() == Phase::Entering);
        }
    }

    REQUIRE(desk.request->stop());
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == How::Stopped);
    // Only an agent that is still answering has something to stop.
    REQUIRE(desk.agent.interrupting.size() == (isWaiting || when.starts_with("while") ? 0 : 1));
    if (desk.bus.hasActiveTransaction())
        REQUIRE(desk.bus.commitTransaction().ok);
    desk.checkIdle();
    for (int i = 0; i < 3; ++i)
        desk.turn();
    REQUIRE(desk.agent.texts.size() == (isWaiting ? 0 : 1));
    REQUIRE(desk.bus.snapshot() == before);
    REQUIRE(desk.playhead.now.state == Transport::State::stopped);
    REQUIRE_FALSE(desk.request->stop());
    REQUIRE(desk.endings.size() == 1);
}

TEST_CASE("What comes late from a request that was stopped reaches neither the project nor the next one",
          "[ai_request]")
{
    Desk desk;
    const auto before = desk.bus.snapshot();
    const bool wasAccepted = GENERATE(true, false);
    INFO((wasAccepted ? "the agent had the text" : "the agent refuses the text late"));
    REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
    REQUIRE(desk.request->phase() == Phase::Working);
    if (wasAccepted)
        desk.agent.accepting[0]({});
    REQUIRE(desk.request->stop());
    REQUIRE_FALSE(desk.request->agentSaid(agent::TextDelta{"Tirei"}));
    REQUIRE(desk.use("remove_from_queue", {{"songId", desk.id("c")}}).isError);

    // The events do not say which turn they are of, so the next text waits until the agent ends the one before.
    REQUIRE_FALSE(desk.request->start("Outro", "Tira a do meio"));
    desk.turn();
    REQUIRE(desk.request->phase() == Phase::Waiting);
    REQUIRE_FALSE(desk.request->agentSaid(agent::TextDelta{"Tirei"}));
    REQUIRE_FALSE(desk.request->agentSaid(agent::ToolCall{"1", "remove_from_queue"}));
    REQUIRE(desk.agent.texts.size() == 1);
    if (wasAccepted)
        REQUIRE_FALSE(desk.endTurn(true));
    else
        desk.agent.accepting[0](noConnection);
    desk.turn();
    REQUIRE(desk.request->phase() == Phase::Working);
    REQUIRE(desk.agent.texts.back() == "Tira a do meio");
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.bus.snapshot() == before);

    desk.agent.accepting[1]({});
    // Of the one that was stopped.
    desk.agent.interrupting[0](noConnection);
    REQUIRE(desk.request->phase() == Phase::Working);
    desk.remove("b");
    REQUIRE(desk.endTurn());
    REQUIRE(desk.order() == Names{"a", "c"});
    REQUIRE(desk.endings.size() == 2);
    REQUIRE(desk.endings[1].how == How::Applied);
    // The turn already ended.
    REQUIRE_FALSE(desk.endTurn());
    REQUIRE(desk.endings.size() == 2);
}

TEST_CASE("A request that waits for the turn that was stopped goes on when that turn cannot say more", "[ai_request]")
{
    Desk desk;
    const auto before = desk.bus.snapshot();
    const std::string how = GENERATE("stopped too", "session ended", "another conversation");
    INFO(how);
    // Without an answer the agent may still have the text, so this turn also has to end.
    const bool isSilent = GENERATE(false, true);
    INFO((isSilent ? "no answer to the text" : "stopped"));
    REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
    if (isSilent)
        desk.agent.accepting[0](agent::Error{agent::ErrorCode::AgentNotResponding, "A IA demorou demais.", "", ""});
    else
        REQUIRE(desk.request->stop());
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == (isSilent ? How::Failed : How::Stopped));
    REQUIRE(desk.agent.interrupting.size() == 1);
    desk.checkIdle();
    REQUIRE_FALSE(desk.request->start("Outro", "Tira a do meio"));
    desk.turn();
    REQUIRE(desk.request->phase() == Phase::Waiting);

    if (how == "stopped too")
    {
        REQUIRE(desk.request->stop());
        REQUIRE(desk.endings.size() == 2);
        REQUIRE(desk.endings[1].how == How::Stopped);
        desk.checkIdle();
        REQUIRE_FALSE(desk.endTurn(true));
        desk.turn();
        REQUIRE(desk.agent.texts.size() == 1);
        REQUIRE(desk.agent.interrupting.size() == 1);
        REQUIRE(desk.bus.snapshot() == before);
        return;
    }
    if (how == "session ended")
        REQUIRE_FALSE(desk.request->agentSaid(agent::SessionEnded{agent::SessionEnded::Reason::Exited}));
    else
        desk.request->conversationOpened();
    REQUIRE(desk.agent.texts.size() == 1);
    // Late, but before the text of the new request.
    REQUIRE_FALSE(desk.request->agentSaid(agent::Failed{noConnection}));
    desk.turn();
    REQUIRE(desk.request->phase() == Phase::Working);
    REQUIRE(desk.agent.texts.back() == "Tira a do meio");
    // The answers of before are of another turn.
    desk.agent.accepting[0](noConnection);
    desk.agent.interrupting[0](noConnection);
    REQUIRE(desk.request->phase() == Phase::Working);
    desk.remove("b");
    REQUIRE(desk.endTurn());
    REQUIRE(desk.order() == Names{"a", "c"});
}

TEST_CASE("When the agent does not stop, no request waits for it forever, and the reason is told", "[ai_request]")
{
    Desk desk;
    const agent::Error silent{agent::ErrorCode::AgentNotResponding, "A IA demorou demais.", "Tente de novo.", ""};
    const bool isWaiting = GENERATE(true, false);
    INFO((isWaiting ? "a request waits" : "asked after it"));
    desk.begin();
    REQUIRE(desk.request->stop());
    CHECK_FALSE(desk.request->stopFailure());
    if (isWaiting)
    {
        REQUIRE_FALSE(desk.request->start("Outro", "Tira a do meio"));
        desk.learn();
        desk.turn();
        REQUIRE(desk.request->phase() == Phase::Waiting);
        REQUIRE(desk.ordersAsked == 0);
    }
    desk.agent.interrupting[0](silent);
    desk.turn();
    CHECK(desk.request->stopFailure() == silent);
    if (isWaiting)
    {
        REQUIRE(desk.endings.size() == 2);
        CHECK(desk.endings[1].how == How::Failed);
        CHECK(desk.endings[1].agentError == silent);
        // The queue is free again.
        CHECK(desk.ordersAsked == 1);
    }
    desk.checkIdle();

    // The turn may still go on, so the agent gets no other text.
    const auto endings = desk.endings.size();
    REQUIRE_FALSE(desk.request->agentSaid(agent::TextDelta{"Tirei"}));
    const auto refused = desk.request->start("Outro", "Tira a do meio");
    REQUIRE(refused);
    CHECK(refused->message == silent.message);
    desk.turn();
    desk.checkIdle();
    CHECK(desk.agent.texts.size() == 1);
    CHECK(desk.endings.size() == endings);

    const std::string end =
        GENERATE("the turn ends late", "the text is refused late", "the session ends", "another conversation");
    INFO(end);
    if (end == "the turn ends late")
        REQUIRE_FALSE(desk.endTurn(true));
    else if (end == "the text is refused late")
        desk.agent.accepting[0](noConnection);
    else if (end == "the session ends")
        REQUIRE_FALSE(desk.request->agentSaid(agent::SessionEnded{agent::SessionEnded::Reason::Exited}));
    else
        desk.request->conversationOpened();
    CHECK_FALSE(desk.request->stopFailure());
    desk.begin("De novo");
    desk.remove("c");
    REQUIRE(desk.endTurn());
    CHECK(desk.endings.back().how == How::Applied);
}

TEST_CASE("Another conversation ends the request that the agent was working on", "[ai_request]")
{
    Desk desk;
    const auto before = desk.bus.snapshot();
    desk.begin();
    desk.remove("c");
    desk.request->conversationOpened();
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == How::Failed);
    REQUIRE(desk.endings[0].agentError);
    // There is nobody left to stop.
    REQUIRE(desk.agent.interrupting.empty());
    REQUIRE(desk.bus.snapshot() == before);
    desk.checkIdle();
    desk.begin("De novo");
}

TEST_CASE("When the agent fails, nothing enters, the reason stays and the person can ask again", "[ai_request]")
{
    Desk desk;
    const auto before = desk.bus.snapshot();
    const std::string how = GENERATE("refuses the text", "fails in the middle", "leaves", "stops by itself");
    INFO(how);
    REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
    REQUIRE(desk.request->phase() == Phase::Working);
    desk.remove("c");
    if (how == "refuses the text")
        desk.agent.accepting[0](noConnection);
    else
    {
        desk.agent.accepting[0]({});
        // It tries again by itself, so this is not the end.
        REQUIRE(desk.request->agentSaid(agent::Retrying{agent::ErrorCode::NoConnection, "Tentando de novo.", ""}));
        REQUIRE(desk.endings.empty());
        if (how == "fails in the middle")
            REQUIRE(desk.request->agentSaid(agent::Failed{noConnection}));
        else if (how == "leaves")
            REQUIRE(desk.request->agentSaid(agent::SessionEnded{agent::SessionEnded::Reason::Crashed}));
        else
            REQUIRE(desk.endTurn(true));
    }
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == How::Failed);
    REQUIRE(desk.endings[0].agentError);
    REQUIRE_FALSE(desk.endings[0].agentError->message.empty());
    if (how == "refuses the text" || how == "fails in the middle")
        REQUIRE(desk.endings[0].agentError == noConnection);
    REQUIRE(desk.proposals == 0);
    REQUIRE(desk.bus.snapshot() == before);
    desk.checkIdle();

    desk.begin("De novo");
    desk.remove("c");
    REQUIRE(desk.endTurn());
    REQUIRE(desk.order() == Names{"a", "b"});
}

TEST_CASE("When the draft cannot open, or its project is replaced, the request ends with a reason", "[ai_request]")
{
    Desk desk;
    const auto before = desk.bus.snapshot();
    const bool isReplaced = GENERATE(false, true);
    INFO((isReplaced ? "replaced" : "taken"));
    if (isReplaced)
    {
        desk.begin();
        desk.remove("c");
        desk.drafts->projectReplaced(desk.otherProject);
        desk.request->update();
        REQUIRE_FALSE(desk.endTurn());
    }
    else
    {
        REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
        REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
        REQUIRE(desk.request->phase() == Phase::Waiting);
        REQUIRE(desk.bus.commitTransaction().ok);
        // Somebody else was faster.
        const auto other = desk.drafts->open("Outro");
        REQUIRE(other);
        desk.request->update();
        REQUIRE(desk.agent.texts.empty());
        // Its draft is not of this request.
        REQUIRE(desk.drafts->find(*other) != nullptr);
        REQUIRE(desk.drafts->discard(*other));
    }
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == How::Failed);
    REQUIRE(desk.endings[0].error);
    REQUIRE_FALSE(desk.endings[0].error->message.empty());
    REQUIRE(desk.proposals == 0);
    REQUIRE(desk.bus.snapshot() == before);
    REQUIRE(desk.otherProject.snapshot().queue.empty());
    desk.checkIdle();
    if (!isReplaced)
        desk.begin("De novo");
}

TEST_CASE("After a conflict nothing enters, the draft is gone and the reason is told", "[ai_request]")
{
    Desk desk;
    desk.asksFirst = true;
    desk.begin();
    REQUIRE_FALSE(desk.use("move_in_queue", {{"songId", desk.id("c")}}).isError);
    REQUIRE(desk.endTurn());
    REQUIRE_FALSE(desk.room->remove(desk.id("c")));
    const auto before = desk.bus.snapshot();
    REQUIRE_FALSE(desk.request->accept());
    REQUIRE(desk.endings.size() == 1);
    REQUIRE(desk.endings[0].how == How::Conflict);
    REQUIRE_FALSE(desk.endings[0].answer.conflicts.empty());
    REQUIRE(desk.bus.snapshot() == before);
    desk.checkIdle();
}

TEST_CASE("The app orders the queue only after the request ends, whatever the end, and once", "[ai_request]")
{
    Desk desk;
    desk.asksFirst = true;
    const std::string end = GENERATE("applied", "stopped", "failed", "destroyed");
    INFO(end);
    desk.begin();
    desk.learn();
    for (int i = 0; i < 5; ++i)
        desk.turn();
    REQUIRE(desk.ordersAsked == 0);
    if (end == "applied")
        desk.remove("c");
    if (end != "failed")
    {
        REQUIRE(desk.endTurn());
        REQUIRE(desk.request->phase() == Phase::Proposed);
        for (int i = 0; i < 5; ++i)
            desk.turn();
        REQUIRE(desk.ordersAsked == 0);
    }
    if (end == "applied")
        REQUIRE_FALSE(desk.request->accept());
    else if (end == "stopped")
        REQUIRE(desk.request->stop());
    else if (end == "failed")
        REQUIRE(desk.request->agentSaid(agent::Failed{noConnection}));
    else
        desk.request.reset();
    for (int i = 0; i < 5; ++i)
        desk.turn();
    REQUIRE(desk.ordersAsked == 1);
}

TEST_CASE("Destroying it with a request drops the draft, and what comes later finds nobody", "[ai_request]")
{
    Desk desk;
    desk.asksFirst = true;
    const auto before = desk.bus.snapshot();
    const std::string when = GENERATE("opening", "working", "proposed", "entering");
    INFO(when);
    if (when == "opening")
    {
        REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
        REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
        REQUIRE(desk.request->phase() == Phase::Waiting);
    }
    else
    {
        REQUIRE_FALSE(desk.request->start("Pedido", "Tira a última"));
        REQUIRE(desk.request->phase() == Phase::Working);
        desk.remove("c");
        if (when != "working")
            REQUIRE(desk.endTurn());
        if (when == "entering")
        {
            REQUIRE(desk.bus.beginTransaction("Arrastar").ok);
            REQUIRE_FALSE(desk.request->accept());
        }
    }
    desk.request.reset();
    REQUIRE_FALSE(desk.toolsAreOpen);
    REQUIRE(desk.agent.interrupting.size() == (when == "working" ? 1 : 0));
    for (const auto &answers : {desk.agent.accepting, desk.agent.interrupting})
        for (const auto &done : answers)
        {
            done({});
            done(noConnection);
        }
    if (desk.bus.hasActiveTransaction())
        REQUIRE(desk.bus.commitTransaction().ok);
    desk.drafts->update();
    REQUIRE(desk.endings.empty());
    REQUIRE(desk.drafts->canOpen() == DraftSession::Opening::Free);
    REQUIRE(desk.bus.snapshot() == before);
}
