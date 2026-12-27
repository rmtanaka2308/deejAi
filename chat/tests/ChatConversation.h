#pragma once

#include "Chat.h"
#include "ChatFakes.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <memory>
#include <string>
#include <utility>
#include <variant>
#include <vector>

namespace deejai::chat::test
{
const agent::McpTarget firstProject{"http://127.0.0.1:1111/mcp", "first"};
const agent::McpTarget otherProject{"http://127.0.0.1:2222/mcp", "other"};

// The chat of an open project with four songs, one of them ready to play, and an agent that the test controls.
struct Conversation
{
    CommandBus bus;
    JobManager jobs{bus, {}};
    Playhead playhead;
    NoAnalyses analyses;
    test::Agent agent;
    int orders = 0, assemblies = 0;
    bool refuse = false;
    std::shared_ptr<const media::AudioAnalysis> beat;
    room::Room room{bus,
                    jobs,
                    playhead,
                    analyses,
                    [] {},
                    [] {},
                    {[this](const Id &) { return beat; }, [](const Id &, double) { return true; }},
                    {[this](auto work) {
                         ++orders;
                         work();
                     },
                     42}};
    DraftSession drafts{
        bus,
        [this](const auto &commands, const auto &after) -> std::variant<std::vector<Command>, CommandError> {
            ++assemblies;
            if (refuse)
                return CommandError{ErrorCode::InvalidTarget, "A fila está cheia."};
            return room.assemble(commands, after);
        },
        [this](const auto &commands, const auto &now) { return room::refit(commands, now, room.held()); }};
    mcp::RoomTools tools{{drafts, room, analyses}};
    std::chrono::steady_clock::time_point now{};
    std::vector<Preferences> saved;
    Chat client;
    const Id a = generateId(), b = generateId(), c = generateId(), d = generateId();

    // As when the app opens: the person already chose Claude, both agents are ready and the project is open.
    explicit Conversation(Preferences preferences = {chat::Agent::Claude})
        : client{[this] { return now; }, preferences, [this](const Preferences &changed) { saved.push_back(changed); }}
    {
        agent.onEvent([this](const agent::Event &event) { client.agentSaid(event); });
        for (const auto &[id, name] : {std::pair{a, "Sol"}, {b, "Lua"}, {c, "Mar"}, {d, "Céu"}})
        {
            const auto media = generateId();
            REQUIRE(bus.executeGroup(
                           "Import",
                           {ImportMediaCommand{media, "media/" + media + ".wav", "hash-" + media, 200 * rate, name},
                            AddToQueueCommand{id, std::string(name) + ".wav"}, LinkQueueEntryCommand{id, media}})
                        .ok);
        }
        room.update();
        REQUIRE(room.state().playback);
        REQUIRE(room.state().queue.size() == 3);
        open(firstProject);
    }

    // The same project stands for any other, because only the address of the tools tells them apart.
    void open(const agent::McpTarget &target)
    {
        client.attach({drafts, tools, room, agent, [] {}, [] {}}, bus, playhead, target);
        agent.settle();
    }

    Turn turn() const
    {
        const auto state = client.state();
        REQUIRE(state.turns.size() == 1);
        return state.turns.front();
    }
    void begin(bool ask = true)
    {
        client.setAskFirst(ask);
        const auto error = client.send({Words{"Ajusta a fila"}});
        INFO((error ? error->message : ""));
        REQUIRE_FALSE(error);
        agent.settle();
        REQUIRE(turn().state == Turn::State::Working);
        REQUIRE(agent.accepting.size() == 1);
        agent.accepting.front()({});
    }
    void use(const std::string &name, const Id &song = {})
    {
        for (const auto &tool : tools.tools())
            if (tool.name == name)
            {
                const auto result = tool.run(song.empty() ? wire::Object{} : wire::Object{{"songId", song}});
                INFO(result.text);
                REQUIRE_FALSE(result.isError);
                return;
            }
        FAIL("No such tool: " << name);
    }
    void finish()
    {
        client.agentSaid(agent::TurnCompleted{"Pronto."});
    }
    void advance(std::chrono::milliseconds elapsed)
    {
        now += elapsed;
        client.tick();
    }
    void nextSong()
    {
        playhead.now.sample = room.state().playback->endSample + rate;
        room.update();
    }
    void checkFree()
    {
        CHECK(drafts.canOpen() == DraftSession::Opening::Free);
        CHECK(tools.pending().empty());
        CHECK_FALSE(turn().timeLeft);
    }
};
} // namespace deejai::chat::test
