// Acceptance tests for the tools of the Sala and for what the person reads about them (RF-07, RF-10, RF-12, RF-30,
// RNF-05, RNF-06): the calls come through the real server, and act on the real Sala. Only the clock of the music, the
// files and their analyses are simulated.
#include "JobManager.h"
#include "QueueChanges.h"
#include "RoomTools.h"
#include "TestClient.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <future>
#include <map>
#include <set>

namespace
{
using namespace deejai;
using namespace mcp::test;
using wire::Json;
using wire::Object;
using Names = std::vector<std::string>;
using Outcome = DraftSession::Outcome;
using State = Transport::State;

constexpr int rate = 48000;
constexpr auto kIsNear = "A troca para esta música já vai começar.", kHasStarted = "Esta música já começou a tocar.",
               kNotInQueue = "Esta música não está mais na fila.";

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
        if (now.state == State::playing)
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

struct Analyses final : SongAnalyses
{
    std::map<Id, Status> known;

    Status read(const Id &mediaId, const std::optional<Range> &) const override
    {
        const auto found = known.find(mediaId);
        return found == known.end() ? Status{} : found->second;
    }
};

struct Sala
{
    // Where the person keeps the music. The AI never hears of it (RNF-06).
    static constexpr auto kFolder = "C:/Users/someone/private/";

    CommandBus bus;
    Playhead playhead;
    Analyses analyses;
    // While true, no file finishes being read.
    std::atomic<bool> hold = false;
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;
    std::unique_ptr<DraftSession> drafts;
    std::unique_ptr<mcp::RoomTools> tools;
    MessageThread messages;
    std::unique_ptr<mcp::Server> server;
    Id request;
    // Of the last call, from sending it to having the whole answer.
    double milliseconds = 0;

    // Songs of 10 s. Each change takes the last 3 s of a song.
    explicit Sala(const Names &names)
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &asked, const CommandBus &) -> JobManager::Preparation {
            const auto path = std::get<ImportJob>(asked).path;
            JobDefinition job;
            job.kind = JobKind::ImportMedia;
            job.editsProject = true;
            job.run = [this, path](JobContext &context) -> JobOutcome {
                while (hold)
                {
                    if (context.cancelRequested())
                        return JobCancelled{};
                    std::this_thread::sleep_for(1ms);
                }
                if (!context.enterFinalStage())
                    return JobCancelled{};
                const auto id = generateId();
                const auto name = path.substr(path.rfind('/') + 1);
                // Only this one says its title and artist inside the file.
                const bool tagged = name == "tagged.wav";
                return JobSuccess{ImportResult{id},
                                  "Import",
                                  {ImportMediaCommand{id, "media/" + id + ".wav", "hash-" + id, 10 * rate,
                                                      tagged ? "Título" : "", tagged ? "Artista" : ""}}};
            };
            return job;
        };
        options.onChange = [this](const JobStatus &status) {
            if (room)
                room->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(bus, std::move(options));
        room = std::make_unique<room::Room>(bus, *jobs, playhead, analyses, [] {});
        drafts = std::make_unique<DraftSession>(
            bus, [this](const auto &commands, const auto &after) { return room->assemble(commands, after); });
        tools = std::make_unique<mcp::RoomTools>(mcp::RoomTools::Services{*drafts, *room, analyses});
        mcp::Server::Options serving;
        serving.tools = tools->tools();
        serving.post = [this](std::function<void()> job) { messages.post(std::move(job)); };
        serving.toolWait = serving.transfer = kPatience * 2;
        server = mcp::Server::start(std::move(serving));
        REQUIRE(server);
        add(names);
        REQUIRE(waitUntil([&] { return std::ranges::all_of(room->state().queue, &room::QueuedSong::ready); }));
        REQUIRE(order() == names);
    }
    ~Sala()
    {
        server.reset();
        room.reset();
        jobs.reset();
    }

    void add(const Names &names)
    {
        std::vector<std::string> paths;
        for (const auto &name : names)
            paths.push_back(kFolder + name + ".wav");
        room->add(paths);
    }
    template <class Condition> bool waitUntil(Condition condition)
    {
        for (const auto until = Clock::now() + kPatience; Clock::now() < until; std::this_thread::sleep_for(1ms))
        {
            jobs->pump();
            room->update();
            if (condition())
                return true;
        }
        return false;
    }

    // One request to the AI, as the app will do it.

    void ask()
    {
        request = drafts->open("Pedido").value();
        tools->begin(request);
        server->openRequest();
    }
    struct Ending
    {
        DraftSession::Answer answer;
        // From what had to happen at once.
        std::optional<CommandError> error;
        // The last undo step of the person, from right after the edits of the request entered.
        std::optional<Id> step;
    };
    Ending apply()
    {
        server->closeRequest();
        Ending ending;
        drafts->apply(request, [&](const auto &answer) {
            ending.answer = answer;
            ending.step = bus.lastEdit();
            ending.error = tools->end(answer.outcome).error;
        });
        return ending;
    }

    // The agent.

    Json rpc(const std::string &method, Object params)
    {
        const auto body =
            wire::encode(Object{{"jsonrpc", "2.0"}, {"id", 1}, {"method", method}, {"params", std::move(params)}});
        const std::string host = "http://127.0.0.1:";
        const auto from = Clock::now();
        Wire wire(std::stoi(server->url().substr(host.size())));
        REQUIRE(wire.connected());
        REQUIRE(wire.send("POST /mcp HTTP/1.1\r\nHost: 127.0.0.1\r\nAuthorization: Bearer " + server->token() +
                          "\r\nContent-Length: " + std::to_string(body.size()) + "\r\n\r\n" + body));
        auto reading = std::async(std::launch::async, [&] { return wire.read(); });
        while (reading.wait_for(1ms) != std::future_status::ready)
            messages.turn();
        const auto answer = reading.get();
        milliseconds = std::chrono::duration<double, std::milli>(Clock::now() - from).count();
        INFO(method << " " << body << " -> " << answer.status << " " << answer.body);
        REQUIRE(answer.status == 200);
        // A mistake of the agent is for the agent to read, never an error of the protocol.
        REQUIRE(answer.json().has("result"));
        // Neither the folder of the person, nor where the project keeps its files.
        CHECK(answer.body.find("private") == std::string::npos);
        CHECK(answer.body.find("media/") == std::string::npos);
        CHECK(answer.body.find("hash-") == std::string::npos);
        return answer.json()["result"];
    }
    std::vector<Json> list()
    {
        return rpc("tools/list", {})["tools"].array();
    }
    Json call(const std::string &tool, Object arguments, bool fails)
    {
        const auto result = rpc("tools/call", {{"name", tool}, {"arguments", std::move(arguments)}});
        const auto text = result["content"].array().at(0)["text"].str();
        INFO(tool << ": " << text);
        REQUIRE(result["isError"].boolean() == fails);
        return fails ? Json(text) : wire::parse(text);
    }
    Json use(const std::string &tool, Object arguments = {})
    {
        return call(tool, std::move(arguments), false);
    }
    std::string refusal(const std::string &tool, Object arguments = {})
    {
        return call(tool, std::move(arguments), true).str();
    }

    // What the person reads about the request.

    std::vector<chat::Change> changes() const
    {
        const auto &draft = *drafts->find(request);
        return room::queueChanges(draft.origin(), draft.snapshot(), draft.commands(), room->held());
    }
    std::string heard() const
    {
        const auto &draft = *drafts->find(request);
        return room::whenHeard(draft.origin(), draft.snapshot(), room->held());
    }

    // The project of the person.

    Names order() const
    {
        Names names;
        for (const auto &entry : bus.snapshot().queue)
            names.push_back(entry.fileName.substr(0, entry.fileName.rfind('.')));
        return names;
    }
    QueueEntry entry(const std::string &name) const
    {
        for (const auto &entry : bus.snapshot().queue)
            if (entry.fileName == name + ".wav")
                return entry;
        FAIL("Not in the queue: " << name);
        return {};
    }
    Id id(const std::string &name) const
    {
        return entry(name).id;
    }
    Id media(const std::string &name) const
    {
        return entry(name).mediaId.value();
    }
    std::string now() const
    {
        return room->state().playback.value().song.name;
    }
    void playAt(double seconds)
    {
        REQUIRE_FALSE(room->play());
        playhead.now.sample = std::int64_t(seconds * rate);
        room->update();
    }
    CommandResult undo()
    {
        return bus.undo([&](const auto &current, const auto &proposed) { return room->review(current, proposed); });
    }
};

Names names(const Json &songs)
{
    Names result;
    for (const auto &song : songs.array())
        result.push_back(song["name"].str());
    return result;
}
const std::set<std::string> kTools{
    "get_queue", "list_media",  "get_analysis",   "add_to_queue",    "move_in_queue", "remove_from_queue",
    "undo",      "redo",        "play",           "pause",           "play_next",     "play_previous",
    "play_song", "set_shuffle", "set_transition", "suggest_mashups", "make_mashup",   "cancel_mashup"};
} // namespace

TEST_CASE("Everything that the person can do in the Sala has a tool, or a reason not to have one", "[tools][list]")
{
    struct Choice
    {
        std::string tool;
        // Only without a tool.
        std::string reason;
        // The definitions of the contract with what the tool takes, when they are not the one of the action.
        std::vector<std::string> takes{};
    };
    const std::map<std::string, Choice> choices{
        {"play", {"play", ""}},
        {"pause", {"pause", ""}},
        {"next", {"play_next", ""}},
        {"previous", {"play_previous", ""}},
        {"playSong", {"play_song", ""}},
        {"moveSong", {"move_in_queue", ""}},
        {"requeueSong", {"", "add_to_queue does it with songId, and also takes a song of the project."}},
        {"removeSong", {"remove_from_queue", ""}},
        {"editSongInfo", {"", "The person corrects the names on the screen. The AI has no tool for it yet."}},
        {"setShuffle", {"set_shuffle", ""}},
        {"addSongs", {"", "Opens a window where the person chooses files. The AI only uses songs of the project."}},
        {"addFolder", {"", "Opens a window where the person chooses a folder."}},
        {"addDragged", {"", "Needs files that the person is dragging."}},
        {"retryNotice", {"", "Needs the path of the file, which only the Sala knows."}},
        {"dismissNotice", {"", "Does not change the queue, and the notice is for the person to read."}},
        {"acceptSuggestion", {"", "The suggestion is for who arranges the queue by hand. The AI has move_in_queue."}},
        {"dismissSuggestion", {"", "The suggestion is for the person to answer."}},
        {"setSuggestions", {"", "Only the person chooses whether to see suggestions."}},
        {"editTransition", {"", "Opens the editor on the screen of the person."}},
        {"cancelTransition", {"", "Closes the editor of the person."}},
        // Without an editor, the tool says the song instead.
        {"applyTransition", {"set_transition", "", {"RoomEditTransition", "RoomChosenTransition"}}},
        {"setOrderWaits", {"", "Only the person chooses whether the queue waits for the editor."}},
        {"chooseMashup", {"", "Opens the choice of songs on the screen of the person. The AI has suggest_mashups."}},
        {"makeMashup", {"make_mashup", ""}},
        {"cancelMashup", {"cancel_mashup", ""}},
    };
    Sala sala({});
    std::map<std::string, Json> tools;
    for (const auto &tool : sala.list())
    {
        const auto &name = tool["name"].str();
        INFO(name);
        CHECK(kTools.contains(name));
        CHECK_FALSE(tool["description"].str().empty());
        // The next song that the app suggests is for the person to answer.
        CHECK((name == "suggest_mashups" || name.find("suggest") == std::string::npos));
        // The agent does not have the contract, so a reference to it would mean nothing.
        CHECK(wire::encode(tool).find("$ref") == std::string::npos);
        tools[name] = tool["inputSchema"];
    }
    CHECK(tools.size() == kTools.size());

    std::set<std::string> actions;
    for (const auto &branch : wire::definitions()["RoomOperation"]["oneOf"].array())
    {
        const auto &action = wire::definitions()[branch["$ref"].str().substr(std::string("#/$defs/").size())];
        const auto &kind = action["properties"]["kind"]["const"].str();
        actions.insert(kind);
        INFO("The action " << kind << " needs a tool, or a reason here not to have one");
        const auto choice = choices.find(kind);
        CHECK(choice != choices.end());
        if (choice == choices.end())
            continue;
        const auto &[name, reason, takes] = choice->second;
        CHECK(name.empty() != reason.empty());
        if (name.empty())
            continue;
        CHECK(tools.contains(name));
        if (!tools.contains(name))
            continue;
        // It takes what the action takes.
        Object expected;
        for (const auto &definition : takes)
            expected.merge(Object(wire::definitions()[definition]["properties"].object()));
        if (takes.empty())
            expected = action["properties"].object();
        expected.erase("kind");
        const auto &taken = tools[name]["properties"].object();
        CHECK(taken.size() == expected.size());
        for (const auto &[field, schema] : expected)
        {
            INFO(field);
            CHECK(taken.contains(field));
            if (!taken.contains(field) || !schema.has("$ref"))
                continue;
            const auto &type = wire::definitions()[schema["$ref"].str().substr(std::string("#/$defs/").size())];
            CHECK(wire::encode(taken.at(field)["enum"]) == wire::encode(type["enum"]));
        }
    }
    for (const auto &[kind, choice] : choices)
    {
        INFO(kind);
        CHECK(actions.contains(kind));
    }
}

TEST_CASE("The AI reads the queue of the request, the songs of the project and what is known about them",
          "[tools][read]")
{
    Sala sala({"a", "b", "tagged", "d"});
    // "b" plays alone, and the change to the next one is still far.
    sala.playAt(10.5);
    sala.hold = true;
    sala.add({"late"});
    SongAnalyses::Status ready;
    ready.state = SongAnalyses::State::Ready;
    ready.summary = SongAnalyses::Summary{rate, 10 * rate, 124.5, 4, "steady", 0.9, {}};
    ready.summary->key = SongAnalyses::Key{"A", "minor", "8A", {"8A", "7A"}, 0.8};
    sala.analyses.known[sala.media("tagged")] = ready;
    sala.ask();

    const auto queue = sala.use("get_queue");
    CHECK(names(queue["played"]) == Names{"a"});
    CHECK(queue["current"]["name"].str() == "b");
    // The name of the song when the file says it, as on the screen.
    CHECK(names(queue["next"]) == Names{"Título", "d", "late"});
    const auto &song = queue["next"].array().at(0);
    CHECK(song["id"].str() == sala.id("tagged"));
    CHECK(song["mediaId"].str() == sala.media("tagged"));
    CHECK(song["artist"].str() == "Artista");
    CHECK(song["seconds"].number() == 10);
    CHECK(song["bpm"].number() == 124.5);
    CHECK(song["ready"].boolean());
    CHECK_FALSE(song.has("blocked"));
    const auto &late = queue["next"].array().at(2);
    CHECK_FALSE(late["ready"].boolean());
    CHECK_FALSE(late.has("mediaId"));
    CHECK_FALSE(late.has("seconds"));

    // Also the songs that are not in the queue any more.
    sala.use("remove_from_queue", {{"songId", sala.id("tagged")}});
    CHECK(names(sala.use("get_queue")["next"]) == Names{"d", "late"});
    const auto media = sala.use("list_media")["media"].array();
    REQUIRE(media.size() == 4);
    const auto tagged =
        std::ranges::find_if(media, [&](const Json &item) { return item["mediaId"].str() == sala.media("tagged"); });
    REQUIRE(tagged != media.end());
    CHECK((*tagged)["name"].str() == "Título");
    CHECK((*tagged)["artist"].str() == "Artista");
    CHECK((*tagged)["seconds"].number() == 10);

    const auto analysis = sala.use("get_analysis", {{"mediaId", sala.media("tagged")}});
    CHECK(analysis["state"].str() == "ready");
    CHECK(analysis["summary"]["bpm"].number() == 124.5);
    CHECK(analysis["summary"]["beatPattern"].str() == "steady");
    CHECK(analysis["summary"]["key"]["camelot"].str() == "8A");
    // Not known yet is an answer, and not a mistake of the AI.
    const auto unknown = sala.use("get_analysis", {{"mediaId", sala.media("d")}});
    CHECK(unknown["state"].str() == "none");
    CHECK_FALSE(unknown.has("summary"));
}

TEST_CASE("What the AI does to the queue enters in one step, and one undo takes all of it back", "[tools][apply]")
{
    Sala sala({"a", "b", "c", "d", "e"});
    sala.playAt(1);
    const auto before = sala.bus.snapshot();
    const auto revision = sala.bus.revision();
    sala.ask();

    // Without a place, it becomes the next one, as when the person drags it to the top.
    const auto moved = sala.use("move_in_queue", {{"songId", sala.id("d")}});
    CHECK(moved["songId"].str() == sala.id("d"));
    CHECK(names(moved["next"]) == Names{"d", "b", "c", "e"});
    CHECK(names(sala.use("move_in_queue", {{"songId", sala.id("b")}, {"afterId", sala.id("c")}})["next"]) ==
          Names{"d", "c", "b", "e"});
    CHECK(names(sala.use("remove_from_queue", {{"songId", sala.id("e")}})["next"]) == Names{"d", "c", "b"});
    // Once more a song that already is there, at the end and after another one.
    CHECK(names(sala.use("add_to_queue", {{"mediaId", sala.media("a")}})["next"]) == Names{"d", "c", "b", "a"});
    const auto added = sala.use("add_to_queue", {{"mediaId", sala.media("e")}, {"afterId", sala.id("d")}});
    const Names after{"d", "e", "c", "b", "a"};
    CHECK(names(added["next"]) == after);
    // With this id the AI can go on with the song.
    CHECK(added["next"].array().at(1)["id"].str() == added["songId"].str());
    CHECK(names(sala.use("get_queue")["next"]) == after);
    CHECK(sala.bus.snapshot() == before);
    CHECK(sala.bus.revision() == revision);

    const auto ending = sala.apply();
    REQUIRE(ending.answer.outcome == Outcome::Applied);
    CHECK_FALSE(ending.error);
    CHECK(sala.order() == Names{"a", "d", "e", "c", "b", "a"});
    CHECK(sala.now() == "a");
    // A place that the AI chose stays, like the ones that the person chooses.
    CHECK(sala.entry("d").fixed);
    CHECK(sala.entry("b").fixed);
    CHECK_FALSE(sala.entry("c").fixed);
    REQUIRE(sala.undo().ok);
    CHECK(sala.bus.snapshot() == before);
}

TEST_CASE("The song leaving a transition is only available to requeue once it ends", "[tools][requeue]")
{
    Sala sala({"a", "b", "c"});
    sala.playAt(8);
    sala.ask();
    const auto a = sala.id("a");
    const auto during = sala.use("get_queue");
    CHECK(names(during["played"]).empty());
    CHECK(during["leaving"]["id"].str() == a);
    CHECK(during["current"]["name"].str() == "b");
    CHECK(names(during["next"]) == Names{"c"});
    CHECK(sala.refusal("add_to_queue", {{"songId", a}}) ==
          "Só dá para colocar de novo na fila uma música que já terminou de tocar.");
    sala.playAt(10.5);
    const auto after = sala.use("get_queue");
    CHECK_FALSE(after.has("leaving"));
    CHECK(names(after["played"]) == Names{"a"});
    CHECK(names(sala.use("add_to_queue", {{"songId", a}})["next"]) == Names{"c", "a"});
}

TEST_CASE("The AI puts a song that already played back in the queue, as the person does", "[tools][requeue]")
{
    Sala sala({"a", "b", "c", "d"});
    // "b" plays alone.
    sala.playAt(10.5);
    const auto before = sala.bus.snapshot();
    const auto a = sala.id("a");
    const auto played = [&] {
        Names shown;
        for (const auto &song : sala.room->state().played)
            shown.push_back(song.name);
        return shown;
    };
    const bool atEnd = GENERATE(true, false);
    INFO((atEnd ? "at the end" : "after c"));
    const Names after = atEnd ? Names{"c", "d", "a"} : Names{"c", "a", "d"};
    sala.ask();
    CHECK(names(sala.use("get_queue")["played"]) == Names{"a"});
    const auto added =
        sala.use("add_to_queue", atEnd ? Object{{"songId", a}} : Object{{"songId", a}, {"afterId", sala.id("c")}});
    CHECK(added["songId"].str() != a);
    CHECK(names(added["played"]) == Names{});
    CHECK(added["current"]["name"].str() == "b");
    CHECK(names(added["next"]) == after);
    CHECK(sala.changes() == std::vector<chat::Change>{{"a", "nova na fila", atEnd ? "3º lugar" : "2º lugar"}});
    // One thing for the AI to take back.
    CHECK(names(sala.use("undo")["played"]) == Names{"a"});
    CHECK(sala.refusal("undo") == "Nada para desfazer.");
    CHECK(names(sala.use("redo")["played"]) == Names{});
    CHECK(sala.bus.snapshot() == before);

    REQUIRE(sala.apply().answer.outcome == Outcome::Applied);
    CHECK(played() == Names{});
    const auto byAi = sala.order();
    CHECK(byAi == (atEnd ? Names{"a", "b", "c", "d", "a"} : Names{"a", "b", "c", "a", "d"}));
    REQUIRE(sala.undo().ok);
    CHECK(sala.bus.snapshot() == before);
    CHECK(played() == Names{"a"});

    REQUIRE_FALSE(sala.room->requeueSong(a, atEnd ? std::nullopt : std::optional(sala.id("c"))));
    CHECK(sala.order() == byAi);
    CHECK(played() == Names{});
}

TEST_CASE("When the person puts the same song back during the request, it is a conflict", "[tools][requeue]")
{
    Sala sala({"a", "b", "c"});
    sala.playAt(10.5);
    const auto a = sala.id("a");
    sala.ask();
    sala.use("add_to_queue", {{"songId", a}});
    REQUIRE_FALSE(sala.room->requeueSong(a));
    const auto before = sala.bus.snapshot();
    const auto answer = sala.apply().answer;
    REQUIRE(answer.outcome == Outcome::Conflict);
    REQUIRE(answer.conflicts.size() == 1);
    CHECK(answer.conflicts[0].kind == ConflictKind::QueueEntry);
    CHECK(answer.conflicts[0].name == "a.wav");
    CHECK(sala.bus.snapshot() == before);
}

TEST_CASE("Adding to the queue takes a song that played or one of the project, and never both", "[tools][requeue]")
{
    Sala sala({"a", "b", "c"});
    sala.playAt(10.5);
    const auto before = sala.bus.snapshot();
    const auto a = sala.id("a");
    constexpr auto kOne = "Informe só um: songId, de uma música que já tocou, ou mediaId, de uma música do projeto.";
    constexpr auto kNotOver = "Só dá para colocar de novo na fila uma música que já terminou de tocar.";
    sala.ask();
    CHECK(sala.refusal("add_to_queue", {{"songId", a}, {"mediaId", sala.media("a")}}) == kOne);
    CHECK(sala.refusal("add_to_queue") == kOne);
    CHECK(sala.refusal("add_to_queue", {{"afterId", sala.id("c")}}) == kOne);
    // The one that plays, one that is still to come, and an id of the other kind.
    CHECK(sala.refusal("add_to_queue", {{"songId", sala.id("b")}}) == kNotOver);
    CHECK(sala.refusal("add_to_queue", {{"songId", sala.id("c")}}) == kNotOver);
    CHECK(sala.refusal("add_to_queue", {{"songId", sala.media("a")}}) == kNotInQueue);
    CHECK(sala.refusal("undo") == "Nada para desfazer.");
    // Once is enough, also inside the request.
    sala.use("add_to_queue", {{"songId", a}});
    CHECK(sala.refusal("add_to_queue", {{"songId", a}}) == "Esta música já voltou para a fila.");
    // The same song may still enter once more by its media.
    CHECK(names(sala.use("add_to_queue", {{"mediaId", sala.media("a")}})["next"]) == Names{"c", "a", "a"});
    CHECK(sala.bus.snapshot() == before);
}

TEST_CASE("The AI and the person who clicks in the Sala lead to the same project", "[tools][apply]")
{
    Sala sala({"a", "b", "c", "d", "e"});
    sala.playAt(1);
    sala.ask();
    sala.use("move_in_queue", {{"songId", sala.id("e")}});
    sala.use("move_in_queue", {{"songId", sala.id("b")}, {"afterId", sala.id("c")}});
    sala.use("remove_from_queue", {{"songId", sala.id("d")}});
    REQUIRE(sala.apply().answer.outcome == Outcome::Applied);
    const auto byAi = sala.bus.snapshot();
    REQUIRE(sala.undo().ok);

    REQUIRE_FALSE(sala.room->move(sala.id("e"), std::nullopt));
    REQUIRE_FALSE(sala.room->move(sala.id("b"), sala.id("c")));
    REQUIRE_FALSE(sala.room->remove(sala.id("d")));
    CHECK(sala.bus.snapshot() == byAi);
}

TEST_CASE("Undo and redo of the AI stay inside its request", "[tools][undo]")
{
    Sala sala({"a", "b", "c"});
    // The last thing that the person did, which is not for the AI to undo.
    REQUIRE_FALSE(sala.room->move(sala.id("c"), std::nullopt));
    const auto before = sala.bus.snapshot();
    const auto b = sala.id("b"), c = sala.id("c");
    sala.ask();
    CHECK(sala.refusal("undo") == "Nada para desfazer.");
    CHECK(sala.refusal("redo") == "Nada para refazer.");

    sala.use("remove_from_queue", {{"songId", b}});
    // Two commands for the project, but one thing that the AI did.
    sala.use("add_to_queue", {{"mediaId", sala.media("b")}, {"afterId", sala.id("a")}});
    CHECK(names(sala.use("undo")["next"]) == Names{"c"});
    CHECK(names(sala.use("undo")["next"]) == Names{"c", "b"});
    CHECK(sala.refusal("undo") == "Nada para desfazer.");
    CHECK(names(sala.use("redo")["next"]) == Names{"c"});
    CHECK(names(sala.use("redo")["next"]) == Names{"b", "c"});
    CHECK(sala.refusal("redo") == "Nada para refazer.");
    CHECK(names(sala.use("undo")["next"]) == Names{"c"});
    CHECK(sala.bus.snapshot() == before);

    // What the AI took back does not enter.
    REQUIRE(sala.apply().answer.outcome == Outcome::Applied);
    CHECK(sala.order() == Names{"a", "c"});
    REQUIRE(sala.undo().ok);
    CHECK(sala.bus.snapshot() == before);
}

TEST_CASE("What happens at once waits for the request to enter, and goes in the order of the AI", "[tools][now]")
{
    Sala sala({"a", "b", "c", "d"});
    const auto before = sala.bus.snapshot();
    sala.ask();

    SECTION("Playing, and then the next one")
    {
        sala.use("move_in_queue", {{"songId", sala.id("c")}});
        sala.use("play");
        sala.use("play_next", {{"change", "cut"}});
        CHECK(sala.playhead.now.state == State::stopped);
        CHECK(sala.bus.snapshot() == before);
        const auto ending = sala.apply();
        REQUIRE(ending.answer.outcome == Outcome::Applied);
        CHECK_FALSE(ending.error);
        CHECK(sala.playhead.now.state == State::playing);
        CHECK(sala.now() == "c");
    }
    SECTION("Without a kind of change, the two songs play together for a while")
    {
        sala.use("play");
        sala.use("play_next");
        CHECK_FALSE(sala.apply().error);
        CHECK(sala.now() == "a");
        CHECK(sala.room->state().blocked.next == "A troca começa em instantes.");
    }
    SECTION("Going back to the song before, only when the request enters")
    {
        // The second song enters at 7 s, and the first one still sounds until 10 s.
        sala.playAt(8);
        sala.use("play_previous");
        CHECK(sala.playhead.now.sample == 8 * rate);
        const auto ending = sala.apply();
        CHECK(ending.answer.outcome == Outcome::NothingChanged);
        CHECK_FALSE(ending.error);
        CHECK(sala.playhead.now.sample == 0);
        CHECK(sala.playhead.now.state == State::playing);
        CHECK(sala.bus.snapshot() == before);
    }
    SECTION("Also when the AI chooses the song")
    {
        sala.use("play");
        sala.use("play_song", {{"songId", sala.id("c")}});
        CHECK_FALSE(sala.apply().error);
        CHECK(sala.now() == "a");
        CHECK(sala.room->state().queue.front().song.name == "c");
        CHECK(sala.room->state().blocked.next == "A troca começa em instantes.");
    }
    SECTION("A song that this request put in the queue")
    {
        const auto added = sala.use("add_to_queue", {{"mediaId", sala.media("b")}})["songId"].str();
        sala.use("play");
        sala.use("play_song", {{"songId", added}, {"change", "cut"}});
        CHECK(sala.playhead.now.state == State::stopped);
        const auto ending = sala.apply();
        REQUIRE(ending.answer.outcome == Outcome::Applied);
        CHECK_FALSE(ending.error);
        CHECK(sala.playhead.now.state == State::playing);
        CHECK(sala.room->state().playback.value().song.id == added);
    }
    SECTION("The last one wins, because it comes last")
    {
        sala.use("play");
        sala.use("pause");
        const auto ending = sala.apply();
        CHECK(ending.answer.outcome == Outcome::NothingChanged);
        CHECK_FALSE(ending.error);
        CHECK(sala.playhead.now.state == State::paused);
        CHECK(sala.bus.snapshot() == before);
    }
    SECTION("The first one that cannot happen ends it")
    {
        // Nothing plays yet, so there is nothing to leave.
        sala.use("play_next");
        sala.use("play");
        const auto ending = sala.apply();
        REQUIRE(ending.error);
        CHECK(ending.error->message == "Toque a música para poder ir para a próxima.");
        CHECK(sala.playhead.now.state == State::stopped);
    }
}

TEST_CASE("What happens at once is nothing to undo, in the request or in the project", "[tools][now]")
{
    Sala sala({"a", "b", "c", "d"});
    sala.playAt(1);
    sala.ask();
    sala.use("play");
    CHECK(sala.refusal("undo") == "Nada para desfazer.");
    sala.use("remove_from_queue", {{"songId", sala.id("d")}});
    sala.use("pause");
    // It takes back the song, and not the pause.
    CHECK(names(sala.use("undo")["next"]) == Names{"b", "c", "d"});
    sala.use("remove_from_queue", {{"songId", sala.id("c")}});
    CHECK(sala.playhead.now.state == State::playing);
    const auto before = sala.bus.snapshot();
    const auto ending = sala.apply();
    REQUIRE(ending.answer.outcome == Outcome::Applied);
    CHECK_FALSE(ending.error);
    CHECK(sala.playhead.now.state == State::paused);
    CHECK(sala.order() == Names{"a", "b", "d"});
    // The first undo of the person is already the one of the queue.
    REQUIRE(sala.undo().ok);
    CHECK(sala.bus.snapshot() == before);
    CHECK(sala.playhead.now.state == State::paused);
}

TEST_CASE("Of a request that did not enter, nothing happens at once", "[tools][now]")
{
    Sala sala({"a", "b", "c"});
    sala.playAt(1);
    sala.ask();
    sala.use("remove_from_queue", {{"songId", sala.id("b")}});
    sala.use("pause");
    // Now "b" plays, so it cannot leave.
    sala.playhead.now.sample = 21 * rate / 2;
    REQUIRE(sala.now() == "b");
    const auto before = sala.bus.snapshot();
    const auto refused = sala.apply();
    REQUIRE(refused.answer.outcome == Outcome::Refused);
    CHECK_FALSE(refused.error);
    CHECK(sala.playhead.now.state == State::playing);
    CHECK(sala.bus.snapshot() == before);

    SECTION("The person applies it later, when it fits")
    {
        sala.playhead.now.sample = 1 * rate;
        REQUIRE(sala.apply().answer.outcome == Outcome::Applied);
        CHECK(sala.playhead.now.state == State::paused);
        CHECK(sala.order() == Names{"a", "c"});
    }
    SECTION("The person gives up, and the next request does not inherit it")
    {
        REQUIRE(sala.drafts->discard(sala.request));
        sala.ask();
        sala.use("remove_from_queue", {{"songId", sala.id("c")}});
        REQUIRE(sala.apply().answer.outcome == Outcome::Applied);
        CHECK(sala.playhead.now.state == State::playing);
    }
}

TEST_CASE("A call that is wrong, or that the Sala does not allow, says why and changes nothing", "[tools][refusal]")
{
    Sala sala({"a", "b", "c", "d"});
    // The change to "b" starts at 7 s.
    sala.playAt(5.5);
    const auto a = sala.id("a"), b = sala.id("b"), c = sala.id("c");
    const auto before = sala.bus.snapshot();
    sala.ask();
    CHECK(sala.use("get_queue")["next"].array().at(0)["blocked"].str() == kIsNear);

    // The words of the Sala for the person.
    CHECK(sala.refusal("move_in_queue", {{"songId", a}}) == kHasStarted);
    CHECK(sala.refusal("remove_from_queue", {{"songId", a}}) == kHasStarted);
    CHECK(sala.refusal("play_song", {{"songId", a}}) == kHasStarted);
    CHECK(sala.refusal("move_in_queue", {{"songId", b}, {"afterId", c}}) == kIsNear);
    CHECK(sala.refusal("remove_from_queue", {{"songId", b}}) == kIsNear);
    CHECK(sala.refusal("move_in_queue", {{"songId", c}}) == kIsNear);
    CHECK(sala.refusal("add_to_queue", {{"mediaId", sala.media("a")}, {"afterId", a}}) == kIsNear);
    // What does not exist, also an id of the other kind.
    const auto nothing = generateId();
    CHECK(sala.refusal("move_in_queue", {{"songId", nothing}}) == kNotInQueue);
    CHECK(sala.refusal("move_in_queue", {{"songId", c}, {"afterId", nothing}}) == kNotInQueue);
    CHECK(sala.refusal("remove_from_queue", {{"songId", sala.media("c")}}) == kNotInQueue);
    CHECK(sala.refusal("play_song", {{"songId", nothing}}) == kNotInQueue);
    CHECK(sala.refusal("add_to_queue", {{"mediaId", c}}) == "Esta música não está no projeto.");
    CHECK(sala.refusal("get_analysis", {{"mediaId", nothing}}) == "Esta música não está no projeto.");

    // Against the schema. The answer says which field, so that the agent can correct itself.
    const auto says = [&](const std::string &tool, Object arguments, const std::string &field) {
        const auto text = sala.refusal(tool, std::move(arguments));
        INFO(tool << ": " << text);
        CHECK(text.find(field) != std::string::npos);
    };
    for (const auto *tool : {"move_in_queue", "remove_from_queue", "play_song", "set_transition"})
        says(tool, {}, "songId");
    says("set_transition", {{"songId", c}, {"type", "swirl"}}, "type");
    for (const auto *tool : {"add_to_queue", "get_analysis"})
        says(tool, {}, "mediaId");
    says("add_to_queue", {{"mediaId", sala.media("a")}, {"path", "C:/song.wav"}}, "path");
    says("move_in_queue", {{"songId", c}, {"afterId", 2}}, "afterId");
    says("play_next", {{"change", "fade"}}, "change");
    says("play_song", {{"songId", c}, {"change", "fade"}}, "change");
    says("make_mashup", {{"baseId", c}}, "voiceId");
    says("make_mashup", {{"voiceId", c}}, "baseId");
    for (const auto *tool :
         {"get_queue", "list_media", "undo", "redo", "play", "pause", "suggest_mashups", "cancel_mashup"})
        says(tool, {{"other", true}}, "other");

    CHECK(sala.refusal("undo") == "Nada para desfazer.");
    CHECK(sala.apply().answer.outcome == Outcome::NothingChanged);
    CHECK(sala.bus.snapshot() == before);
    CHECK(sala.playhead.now.state == State::playing);
}

TEST_CASE("The person reads what the request does to the queue, with names and places", "[tools][words]")
{
    using Changes = std::vector<chat::Change>;
    Sala sala({"a", "b", "tagged", "d", "e"});
    // "b" plays, so the next song is "tagged", in the first place, as on the screen.
    sala.playAt(10.5);
    sala.hold = true;
    sala.add({"late"});
    sala.ask();
    CHECK(sala.changes().empty());
    CHECK(sala.heard().empty());

    SECTION("Moving, taking out and adding, in the order of the AI")
    {
        sala.use("move_in_queue", {{"songId", sala.id("e")}});
        sala.use("remove_from_queue", {{"songId", sala.id("d")}});
        sala.use("add_to_queue", {{"mediaId", sala.media("a")}, {"afterId", sala.id("tagged")}});
        // Also a song that is still being read.
        sala.use("move_in_queue", {{"songId", sala.id("late")}, {"afterId", sala.id("e")}});
        const auto queue = sala.use("get_queue")["next"];
        REQUIRE(names(queue) == Names{"e", "late", "Título", "a"});
        sala.use("move_in_queue", {{"songId", sala.id("tagged")}, {"afterId", queue.array().at(3)["id"].str()}});

        // The whole texts, so there is no room in them for an id or for a folder.
        const auto changes = sala.changes();
        CHECK(changes == Changes{{"e", "3º lugar", "1º lugar"},
                                 {"d", "2º lugar", "fora da fila"},
                                 {"a", "nova na fila", "3º lugar"},
                                 {"late", "4º lugar", "2º lugar"},
                                 {"Título", "1º lugar", "4º lugar"}});
        CHECK(sala.heard() == "Você vai ouvir na próxima troca.");
    }
    SECTION("Not the songs that only gave way")
    {
        sala.use("move_in_queue", {{"songId", sala.id("e")}, {"afterId", sala.id("tagged")}});
        CHECK(sala.changes() == Changes{{"e", "3º lugar", "2º lugar"}});
        CHECK(sala.heard() == "Você vai ouvir daqui a 2 trocas.");
    }
    SECTION("Twice the same song is one change, from where it was to where it ends")
    {
        sala.use("move_in_queue", {{"songId", sala.id("e")}, {"afterId", sala.id("tagged")}});
        sala.use("move_in_queue", {{"songId", sala.id("e")}});
        CHECK(sala.changes() == Changes{{"e", "3º lugar", "1º lugar"}});
    }
    SECTION("Nothing about what the AI took back")
    {
        sala.use("move_in_queue", {{"songId", sala.id("e")}});
        sala.use("move_in_queue", {{"songId", sala.id("e")}, {"afterId", sala.id("d")}});
        sala.use("remove_from_queue", {{"songId", sala.id("d")}});
        sala.use("undo");
        const auto added = sala.use("add_to_queue", {{"mediaId", sala.media("a")}})["songId"].str();
        sala.use("remove_from_queue", {{"songId", added}});
        CHECK(sala.changes().empty());
        CHECK(sala.heard().empty());
    }
}

TEST_CASE("The person reads what will happen at once, in the order of the AI", "[tools][now][words]")
{
    Sala sala({"a", "b", "tagged", "d"});
    sala.playAt(1);
    sala.ask();
    CHECK(sala.tools->pending().empty());
    sala.use("pause");
    // Neither what only changes the queue, nor what was refused.
    sala.use("remove_from_queue", {{"songId", sala.id("b")}});
    sala.refusal("play_song", {{"songId", sala.id("a")}});
    sala.use("play");
    sala.use("play_song", {{"songId", sala.id("tagged")}});
    sala.use("play_next");
    const Names asked{"Pausar", "Tocar", "Tocar “Título”", "Ir para a próxima"};
    CHECK(sala.tools->pending() == asked);

    SECTION("A request that did not enter still has it, and discarding it takes it away")
    {
        CHECK_FALSE(sala.tools->end(Outcome::Refused).error);
        CHECK_FALSE(sala.tools->end(Outcome::Conflict).error);
        CHECK(sala.tools->pending() == asked);
        REQUIRE(sala.drafts->discard(sala.request));
        CHECK_FALSE(sala.tools->end(Outcome::Gone).error);
        CHECK(sala.tools->pending().empty());
    }
    SECTION("The next request starts without it")
    {
        REQUIRE(sala.drafts->discard(sala.request));
        sala.ask();
        CHECK(sala.tools->pending().empty());
        sala.use("play");
        CHECK(sala.tools->pending() == Names{"Tocar"});
        // After it happens there is nothing left to happen.
        CHECK_FALSE(sala.apply().error);
        CHECK(sala.tools->pending().empty());
    }
}

TEST_CASE("Playing a song is part of the only step of the request", "[tools][now][step]")
{
    const Names before{"a", "b", "c", "d", "e"};
    Sala sala(before);
    const auto isTheOnlyStep = [&](const Sala::Ending &ending) {
        // The button that undoes the request only works while this is the last step (ADR 0012).
        CHECK(sala.bus.lastEdit() == ending.step);
        // Because the Sala does not take back what is heard, the music stops first.
        REQUIRE_FALSE(sala.room->pause());
        REQUIRE(sala.undo().ok);
        CHECK(sala.order() == before);
    };

    SECTION("While another one plays")
    {
        sala.playAt(1);
        sala.ask();
        sala.use("remove_from_queue", {{"songId", sala.id("d")}});
        sala.use("play_song", {{"songId", sala.id("e")}, {"change", "cut"}});
        // The rest of the request already counts on it.
        CHECK(names(sala.use("get_queue")["next"]) == Names{"e", "b", "c"});
        const auto ending = sala.apply();
        REQUIRE(ending.answer.outcome == Outcome::Applied);
        CHECK_FALSE(ending.error);
        CHECK(sala.now() == "e");
        CHECK(sala.order() == Names{"a", "e", "b", "c"});
        isTheOnlyStep(ending);
    }
    SECTION("Also when the AI changes the queue after it")
    {
        sala.playAt(1);
        sala.ask();
        sala.use("play_song", {{"songId", sala.id("c")}, {"change", "cut"}});
        // It becomes the next one after the song that will play.
        sala.use("move_in_queue", {{"songId", sala.id("e")}});
        const auto ending = sala.apply();
        REQUIRE(ending.answer.outcome == Outcome::Applied);
        CHECK_FALSE(ending.error);
        CHECK(sala.now() == "c");
        CHECK(sala.order() == Names{"a", "c", "e", "b", "d"});
        isTheOnlyStep(ending);
    }
    SECTION("With the first song stopped, before anyone heard it")
    {
        sala.ask();
        sala.use("remove_from_queue", {{"songId", sala.id("d")}});
        sala.use("play_song", {{"songId", sala.id("c")}});
        const auto ending = sala.apply();
        REQUIRE(ending.answer.outcome == Outcome::Applied);
        CHECK_FALSE(ending.error);
        CHECK(sala.playhead.now.state == State::playing);
        CHECK(sala.now() == "c");
        // Nobody heard the first one, so it is still to come.
        CHECK(sala.order() == Names{"c", "a", "b", "e"});
        isTheOnlyStep(ending);
        // And one redo brings all of it.
        REQUIRE(
            sala.bus
                .redo([&](const auto &current, const auto &proposed) { return sala.room->review(current, proposed); })
                .ok);
        CHECK(sala.order() == Names{"c", "a", "b", "e"});
    }
    SECTION("The AI takes it back whole, and does it again")
    {
        sala.playAt(1);
        sala.ask();
        sala.use("remove_from_queue", {{"songId", sala.id("d")}});
        sala.use("play_song", {{"songId", sala.id("c")}, {"change", "cut"}});
        CHECK(names(sala.use("undo")["next"]) == Names{"b", "c", "e"});
        CHECK(sala.tools->pending().empty());
        CHECK(names(sala.use("redo")["next"]) == Names{"c", "b", "e"});
        CHECK(sala.tools->pending() == Names{"Tocar “c”"});
        sala.use("undo");
        const auto ending = sala.apply();
        REQUIRE(ending.answer.outcome == Outcome::Applied);
        CHECK_FALSE(ending.error);
        CHECK(sala.now() == "a");
        isTheOnlyStep(ending);
    }
}

TEST_CASE("Without an open request no tool does anything", "[tools][refusal]")
{
    Sala sala({"a", "b"});
    const auto before = sala.bus.snapshot();
    const std::map<std::string, Object> calls{
        {"get_queue", {}},
        {"list_media", {}},
        {"get_analysis", {{"mediaId", sala.media("a")}}},
        {"add_to_queue", {{"mediaId", sala.media("a")}}},
        {"move_in_queue", {{"songId", sala.id("b")}}},
        {"remove_from_queue", {{"songId", sala.id("b")}}},
        {"undo", {}},
        {"redo", {}},
        {"play", {}},
        {"pause", {}},
        {"play_next", {}},
        {"play_previous", {}},
        {"play_song", {{"songId", sala.id("b")}}},
        {"set_shuffle", {{"on", true}}},
        {"set_transition", {{"songId", sala.id("b")}, {"type", "cut"}}},
        {"suggest_mashups", {}},
        {"make_mashup", {{"voiceId", sala.id("a")}, {"baseId", sala.id("b")}}},
        {"cancel_mashup", {}},
    };
    REQUIRE(calls.size() == kTools.size());
    const auto allRefuse = [&](const std::string &why) {
        for (const auto &[tool, arguments] : calls)
        {
            INFO(tool);
            CHECK(sala.refusal(tool, arguments) == why);
        }
    };
    allRefuse("Nenhum pedido está aberto. Só dá para usar as ferramentas durante um pedido.");
    // The server still has it open, but its draft is gone.
    sala.ask();
    sala.use("play");
    REQUIRE(sala.drafts->discard(sala.request));
    allRefuse("O pedido já terminou, e nada foi feito.");
    CHECK_FALSE(sala.tools->end(Outcome::Gone).error);
    CHECK(sala.bus.snapshot() == before);
    CHECK(sala.playhead.now.state == State::stopped);
}

// The one that does is tested in MashupToolsTests.cpp.
TEST_CASE("No tool but make_mashup starts long work", "[tools][long]")
{
    Sala sala({"a", "b", "c"});
    const auto jobs = sala.jobs->revision();
    const auto media = sala.bus.snapshot().media;
    sala.ask();
    sala.use("get_queue");
    sala.use("list_media");
    // Nobody analyzed it, and the AI does not make the app do it.
    sala.use("get_analysis", {{"mediaId", sala.media("a")}});
    // Nor to find pairs.
    sala.use("suggest_mashups");
    sala.use("add_to_queue", {{"mediaId", sala.media("a")}});
    sala.use("move_in_queue", {{"songId", sala.id("c")}});
    sala.use("remove_from_queue", {{"songId", sala.id("b")}});
    sala.use("undo");
    sala.use("redo");
    REQUIRE(sala.apply().answer.outcome == Outcome::Applied);
    sala.room->update();
    CHECK(sala.jobs->revision() == jobs);
    // The song that the AI put again uses the file that the project has.
    CHECK(sala.bus.snapshot().media == media);
}

TEST_CASE("With 100 songs, each tool answers in far less than 100 ms", "[tools][time]")
{
    Names many;
    for (int i = 0; i < 100; ++i)
        many.push_back("song" + std::to_string(i));
    Sala sala(many);
    sala.playAt(1);
    const auto last = sala.id("song99"), middle = sala.id("song50");
    sala.ask();

    std::map<std::string, std::vector<double>> times;
    const auto time = [&](const std::string &tool, Object arguments = {}) {
        sala.use(tool, std::move(arguments));
        times[tool].push_back(sala.milliseconds);
    };
    for (int round = 0; round < 5; ++round)
    {
        time("get_queue");
        time("list_media");
        time("get_analysis", {{"mediaId", sala.media("song99")}});
        // From one end of the queue to the other, and back.
        time("move_in_queue", {{"songId", last}});
        time("undo");
        time("redo");
        time("move_in_queue", {{"songId", last}, {"afterId", sala.id("song98")}});
        time("remove_from_queue", {{"songId", middle}});
        sala.use("undo");
        time("add_to_queue", {{"mediaId", sala.media("song0")}, {"afterId", sala.id("song1")}});
        sala.use("undo");
        time("play");
        time("pause");
        time("play_next");
        time("play_previous");
        time("play_song", {{"songId", middle}});
        time("set_shuffle", {{"on", true}});
        sala.use("undo");
    }
    // The ones of set_transition and of the mashups are in SetTransitionTests.cpp and MashupToolsTests.cpp, because
    // these songs have no analysis.
    REQUIRE(times.size() == kTools.size() - 4);
    for (auto &[tool, taken] : times)
    {
        std::ranges::sort(taken);
        INFO(tool << ": from " << taken.front() << " to " << taken.back() << " ms");
        // RNF-05 gives 100 ms, from the call to its answer. Half of it leaves room for the message thread, which in the
        // app may be busy. The fastest of 5 is what the tool costs: a computer of the CI that stops for a moment slows
        // one of them, and a tool that became slow slows them all. It also holds in debug, which is several times
        // slower than what the person uses.
        CHECK(taken.front() < 50);
    }
}
