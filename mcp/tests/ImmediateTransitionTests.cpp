// Acceptance tests for choosing the transition type (and optional beats) on `play_next` and `play_song`
// (RF-10, RF-30, RF-39, #465). Audio rendering of each type is in tests/RoomImmediateTests.cpp.
#include "ChoiceDesk.h"
#include "DraftSession.h"
#include "QueueChanges.h"
#include "QueueEdits.h"
#include "RoomTools.h"
#include "Server.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <map>
#include <optional>
#include <regex>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;
using room::SongChange;
using wire::Json;
using wire::Object;
using enum TransitionType;
using Outcome = DraftSession::Outcome;

const std::map<TransitionType, std::string> kNames{
    {Cut, "cut"}, {Fade, "fade"}, {Crossfade, "crossfade"}, {BassSwap, "bassSwap"}};

struct Ai
{
    Desk &desk;
    DraftSession drafts;
    mcp::RoomTools tools;
    std::map<std::string, mcp::Tool> byName;
    room::OrderHold hold;
    Id request;

    explicit Ai(Desk &d, mcp::RoomTools::Restrictions restrictions = {})
        : desk(d),
          drafts(
              d.bus, [&d](const auto &commands, const auto &after) { return d.room->assemble(commands, after); },
              [&d](const auto &commands, const auto &now) { return room::refit(commands, now, d.room->held()); }),
          tools({drafts, *d.room, d.analyses}), hold(d.room->holdOrder()), request(drafts.open("Pedido").value())
    {
        for (auto &tool : tools.tools())
            byName.emplace(tool.name, tool);
        tools.begin(request, std::move(restrictions));
    }

    mcp::ToolResult call(const std::string &tool, const Object &arguments = {})
    {
        const auto found = byName.find(tool);
        REQUIRE(found != byName.end());
        return found->second.run(arguments);
    }
    Json use(const std::string &tool, const Object &arguments = {})
    {
        const auto result = call(tool, arguments);
        INFO(tool << ": " << result.text);
        REQUIRE_FALSE(result.isError);
        return wire::parse(result.text);
    }
    std::string refusal(const std::string &tool, const Object &arguments = {})
    {
        const auto before = drafts.find(request)->commands().size();
        const auto result = call(tool, arguments);
        INFO(tool << ": " << result.text);
        REQUIRE(result.isError);
        CHECK(drafts.find(request)->commands().size() == before);
        return result.text;
    }

    struct Applied
    {
        DraftSession::Answer answer;
        mcp::RoomTools::Ending ending;
    };
    Applied apply()
    {
        Applied done;
        drafts.apply(request, [&](const auto &given) { done.answer = given; });
        done.ending = tools.end(done.answer.outcome);
        hold = {};
        return done;
    }
};

ProjectSnapshot projectOf(const Desk &desk)
{
    auto project = desk.bus.snapshot();
    std::ranges::sort(project.transitions, {}, &Transition::id);
    return project;
}

bool offers(const std::string &text, TransitionType type)
{
    return std::regex_search(text, std::regex("\\b" + kNames.at(type) + "\\b"));
}

std::vector<double> numbersIn(const std::string &text)
{
    static const std::regex number(R"(\d+(\.\d+)?)");
    std::vector<double> numbers;
    for (std::sregex_iterator it(text.begin(), text.end(), number), end; it != end; ++it)
        numbers.push_back(std::stod(it->str()));
    return numbers;
}

TEST_CASE("play_next and play_song accept a transition type and optional beats while keeping change",
          "[immediate_transition]")
{
    SECTION("Without type, play_next and play_song behave exactly as today")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 124);
        desk.add("c", 120);
        desk.playAt(5 * rate);

        Ai ai(desk);
        ai.use("play_next");
        const auto done = ai.apply();
        REQUIRE_FALSE(done.ending.error);
        CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 8}));
        const auto songs = desk.songs();
        REQUIRE(songs.size() >= 2);
        // Next bar after earliest exit (5 s + 2 s = 7 s). At 120 BPM one bar is 2 s.
        CHECK(songs[1].start >= 7 * rate);
        CHECK(songs[1].start < 9 * rate + rate / 10);

        Desk cutDesk;
        cutDesk.add("a", 120);
        cutDesk.add("b", 124);
        cutDesk.playAt(5 * rate);
        Ai cutAi(cutDesk);
        cutAi.use("play_next", {{"change", "cut"}});
        REQUIRE_FALSE(cutAi.apply().ending.error);
        const auto cutSongs = cutDesk.songs();
        REQUIRE(cutSongs.size() >= 2);
        CHECK(cutSongs[1].start < 5 * rate + rate / 2);
        CHECK(cutSongs[1].clip.speed == 1.0);
    }

    SECTION("play_next with bassSwap and explicit beats")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 124);
        desk.playAt(5 * rate);

        Ai ai(desk);
        ai.use("play_next", {{"type", "bassSwap"}, {"beats", 16}});
        const auto done = ai.apply();
        REQUIRE_FALSE(done.ending.error);
        CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 16}));
        CHECK(desk.songs()[1].start >= 7 * rate);
        // play_next adds no undo step of its own: one undo reverts adding "b", not just play_next.
        CHECK_FALSE(done.ending.madeStep);
        REQUIRE_FALSE(desk.room->pause());
        REQUIRE(desk.undo());
        CHECK(desk.order() == "a");
    }

    SECTION("play_next with crossfade and no beats picks the usual duration")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 124);
        desk.playAt(5 * rate);

        Ai ai(desk);
        ai.use("play_next", {{"type", "crossfade"}});
        const auto done = ai.apply();
        REQUIRE_FALSE(done.ending.error);
        CHECK(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
    }

    SECTION("play_next with fade and explicit beats between distant tempos")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 90);
        desk.playAt(5 * rate);

        Ai ai(desk);
        ai.use("play_next", {{"type", "fade"}, {"beats", 2}});
        const auto done = ai.apply();
        REQUIRE_FALSE(done.ending.error);
        CHECK(changeInto(desk, "b") == std::optional(Record{Fade, 2}));
    }

    SECTION("play_next with cut cuts immediately")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 90);
        desk.playAt(5 * rate);

        Ai ai(desk);
        ai.use("play_next", {{"type", "cut"}});
        const auto done = ai.apply();
        REQUIRE_FALSE(done.ending.error);
        const auto songs = desk.songs();
        REQUIRE(songs.size() >= 2);
        CHECK(songs[1].start < 5 * rate + rate / 2);
        CHECK(songs[1].clip.speed == 1.0);
        CHECK_FALSE(songs[0].transition.has_value());
    }

    SECTION("play_song with crossfade and beats moves the song and undoes in one step")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 122);
        desk.add("c", 124);
        desk.add("d", 118);
        desk.playAt(5 * rate);
        const auto before = projectOf(desk);

        Ai ai(desk);
        ai.use("play_song", {{"songId", desk.entry("c").id}, {"type", "crossfade"}, {"beats", 8}});
        const auto done = ai.apply();
        REQUIRE(done.answer.outcome == Outcome::Applied);
        REQUIRE_FALSE(done.ending.error);
        CHECK(desk.order() == "a c b d");
        CHECK(changeInto(desk, "c") == std::optional(Record{Crossfade, 8}));

        // Pause so undo is allowed (ADR 0009): a single undo reverts the whole request.
        REQUIRE_FALSE(desk.room->pause());
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.order() == "a b c d");
        CHECK(projectOf(desk) == before);

        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.order() == "a c b d");
    }
}

TEST_CASE("An immediate transition that does not fit now changes nothing and says what fits",
          "[immediate_transition]")
{
    SECTION("play_next refuses a type that does not fit distant tempos")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 90);
        desk.playAt(5 * rate);
        const auto before = projectOf(desk);
        const auto revision = desk.bus.revision();

        Ai ai(desk);
        const auto text = ai.refusal("play_next", {{"type", "bassSwap"}});
        INFO(text);
        CHECK(offers(text, Fade));
        CHECK(offers(text, Cut));
        CHECK_FALSE(offers(text, BassSwap));
        CHECK_FALSE(offers(text, Crossfade));

        CHECK(ai.apply().answer.outcome == Outcome::NothingChanged);
        CHECK(projectOf(desk) == before);
        CHECK(desk.bus.revision() == revision);
        CHECK(desk.clock.now.state == Transport::State::playing);
    }

    SECTION("play_next refuses fade between close tempos")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 124);
        desk.playAt(5 * rate);

        Ai ai(desk);
        const auto text = ai.refusal("play_next", {{"type", "fade"}});
        INFO(text);
        CHECK(offers(text, Crossfade));
        CHECK(offers(text, BassSwap));
        CHECK(offers(text, Cut));
        CHECK_FALSE(offers(text, Fade));
    }

    SECTION("play_next refuses an invalid duration and lists the ones that fit")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 124);
        desk.playAt(5 * rate);

        Ai ai(desk);
        const auto text = ai.refusal("play_next", {{"type", "crossfade"}, {"beats", 12}});
        INFO(text);
        auto numbers = numbersIn(text);
        std::erase(numbers, 12.0);
        for (const auto fits : {8.0, 16.0, 32.0})
            CHECK(std::ranges::find(numbers, fits) != numbers.end());
    }

    SECTION("play_next refuses non-zero beats for cut")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 124);
        desk.playAt(5 * rate);

        Ai ai(desk);
        const auto text = ai.refusal("play_next", {{"type", "cut"}, {"beats", 8}});
        INFO(text);
        CHECK(offers(text, Cut));
    }

    SECTION("play_song refuses a type that does not fit the target song")
    {
        Desk desk;
        desk.add("a", 120);
        desk.add("b", 124);
        desk.add("far", 90);
        desk.playAt(5 * rate);
        const auto before = projectOf(desk);
        const auto revision = desk.bus.revision();

        Ai ai(desk);
        const auto text = ai.refusal("play_song", {{"songId", desk.entry("far").id}, {"type", "bassSwap"}});
        INFO(text);
        CHECK(offers(text, Fade));
        CHECK(offers(text, Cut));
        CHECK_FALSE(offers(text, BassSwap));

        CHECK(ai.apply().answer.outcome == Outcome::NothingChanged);
        CHECK(desk.order() == "a b far");
        CHECK(projectOf(desk) == before);
        CHECK(desk.bus.revision() == revision);
        CHECK(desk.clock.now.state == Transport::State::playing);
    }
}

TEST_CASE("If the song advances before apply and the chosen transition no longer fits, nothing changes",
          "[immediate_transition]")
{
    SECTION("play_next")
    {
        Desk desk;
        desk.add("a", 120); // 96 beats = 48 s
        desk.add("b", 124);
        desk.playAt(5 * rate);

        Ai ai(desk);
        ai.use("play_next", {{"type", "bassSwap"}, {"beats", 32}});

        // Advance to 35 s: earliest exit is 37 s, leaving 11 s (22 beats) so 32 beats no longer fits.
        desk.playAt(35 * rate);
        const auto before = projectOf(desk);
        const auto revision = desk.bus.revision();

        const auto done = ai.apply();
        REQUIRE(done.ending.error.has_value());
        const auto &text = done.ending.error->message;
        INFO(text);
        auto numbers = numbersIn(text);
        std::erase(numbers, 32.0);
        for (const auto fits : {8.0, 16.0})
            CHECK(std::ranges::find(numbers, fits) != numbers.end());

        CHECK(projectOf(desk) == before);
        CHECK(desk.bus.revision() == revision);
        CHECK(desk.clock.now.state == Transport::State::playing);
    }

    SECTION("play_song leaves queue, sound and undo untouched")
    {
        Desk desk;
        desk.add("a", 120); // 96 beats = 48 s
        desk.add("b", 122);
        desk.add("c", 124);
        desk.playAt(5 * rate);

        Ai ai(desk);
        ai.use("play_song", {{"songId", desk.entry("c").id}, {"type", "crossfade"}, {"beats", 32}});

        // Advance to 35 s before the request is applied.
        desk.playAt(35 * rate);
        const auto before = projectOf(desk);
        const auto revision = desk.bus.revision();

        const auto done = ai.apply();
        CHECK((done.answer.outcome == Outcome::Refused || done.ending.error.has_value()));
        const auto text = done.ending.error ? done.ending.error->message
                          : done.answer.error ? done.answer.error->message
                                              : std::string{};
        INFO(text);
        auto numbers = numbersIn(text);
        std::erase(numbers, 32.0);
        for (const auto fits : {8.0, 16.0})
            CHECK(std::ranges::find(numbers, fits) != numbers.end());

        CHECK(desk.order() == "a b c");
        CHECK(projectOf(desk) == before);
        CHECK(desk.bus.revision() == revision);
        CHECK(desk.clock.now.state == Transport::State::playing);
    }
}

TEST_CASE("Automatic mode still refuses play_next and play_song with a transition type", "[immediate_transition]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.playAt(5 * rate);

    mcp::RoomTools::Restrictions restrictions;
    restrictions.automatic = true;
    Ai ai(desk, restrictions);
    CHECK(ai.refusal("play_next", {{"type", "crossfade"}, {"beats", 8}}).find("automático") != std::string::npos);
    CHECK(ai.refusal("play_song", {{"songId", desk.entry("b").id}, {"type", "cut"}}).find("automático") !=
          std::string::npos);
}

TEST_CASE("beats without type and change contradicting type are refused, while agreeing change is accepted",
          "[immediate_transition]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.playAt(5 * rate);
    const auto before = projectOf(desk);
    const auto revision = desk.bus.revision();

    Ai ai(desk);
    CHECK_FALSE(ai.refusal("play_next", {{"beats", 8}}).empty());
    CHECK_FALSE(ai.refusal("play_next", {{"change", "cut"}, {"type", "fade"}}).empty());
    CHECK_FALSE(ai.refusal("play_next", {{"change", "transition"}, {"type", "cut"}}).empty());
    CHECK_FALSE(ai.refusal("play_song", {{"songId", desk.entry("b").id}, {"beats", 8}}).empty());
    CHECK_FALSE(
        ai.refusal("play_song", {{"songId", desk.entry("b").id}, {"change", "cut"}, {"type", "crossfade"}}).empty());
    CHECK(ai.apply().answer.outcome == Outcome::NothingChanged);
    CHECK(projectOf(desk) == before);
    CHECK(desk.bus.revision() == revision);

    Ai ok(desk);
    ok.use("play_next", {{"change", "transition"}, {"type", "crossfade"}, {"beats", 8}});
    REQUIRE_FALSE(ok.apply().ending.error);
    CHECK(changeInto(desk, "b") == std::optional(Record{Crossfade, 8}));
}

TEST_CASE("Choosing a transition type across a mashup bridge is refused without changing anything",
          "[immediate_transition]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 120);
    const auto mediaA = desk.entry("a").mediaId.value();
    const auto mediaB = desk.entry("b").mediaId.value();

    // Insert a bridge mashup right between "a" and "b".
    desk.tunes["bridge"] = {120, analysisOf("bridge", 120, 48, Beat::Steady)};
    const auto bridgeMedia = generateId(), bridgeEntry = generateId();
    desk.names[bridgeMedia] = "bridge";
    const auto length = desk.tunes["bridge"].analysis->durationSamples;
    MashupRecipe recipe{{mediaA, 24 * rate, 36 * rate}, {mediaB, 0, 12 * rate}, 1.0, 0, 0.0, 0.0, true};
    REQUIRE(desk.bus
                .executeGroup("Bridge",
                              {ImportMediaCommand{bridgeMedia, "media/bridge.wav", {}, length, "bridge", {}, recipe},
                               AddToQueueCommand{bridgeEntry, "bridge.wav"},
                               MoveInQueueCommand{bridgeEntry, desk.entry("a").id},
                               LinkQueueEntryCommand{bridgeEntry, bridgeMedia}})
                .ok);
    desk.turns();
    desk.playAt(5 * rate);
    const auto before = projectOf(desk);
    const auto revision = desk.bus.revision();

    Ai ai(desk);
    const auto nextRefusal = ai.refusal("play_next", {{"type", "crossfade"}, {"beats", 8}});
    CHECK(nextRefusal.find("mashup") != std::string::npos);
    const auto songRefusal = ai.refusal("play_song", {{"songId", bridgeEntry}, {"type", "cut"}});
    CHECK(songRefusal.find("mashup") != std::string::npos);
    CHECK(ai.apply().answer.outcome == Outcome::NothingChanged);
    CHECK(projectOf(desk) == before);
    CHECK(desk.bus.revision() == revision);
}

TEST_CASE("If the song advances before apply and the chosen transition still fits, it applies",
          "[immediate_transition]")
{
    Desk desk;
    desk.add("a", 120); // 96 beats = 48 s
    desk.add("b", 124);
    desk.playAt(5 * rate);

    Ai ai(desk);
    ai.use("play_next", {{"type", "crossfade"}, {"beats", 32}});
    // At 20 s, earliest exit is 22 s; 32 beats (16 s) still ends at 38 s < 48 s.
    desk.playAt(20 * rate);
    const auto done = ai.apply();
    REQUIRE_FALSE(done.ending.error);
    CHECK(changeInto(desk, "b") == std::optional(Record{Crossfade, 32}));
    CHECK(desk.songs()[1].start >= 22 * rate);
}
} // namespace
