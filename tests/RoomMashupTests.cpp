// Acceptance tests of the place of a new mashup in the queue and of the end that the person chooses for it (RF-07,
// RF-30, RF-31, RF-40, ADR 0016). It always plays between its two songs, as the owner of the project decided on
// 31/12/2026. The same through the AI is in mcp/tests/MashupToolsTests.cpp, and the sound of it is in SessionTests.cpp.
#include "MashupDesk.h"
#include "QueueEdits.h"
#include "Timeline.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <limits>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::mashup;
using room::MashupLimits;
using Tone = room::Notice::Tone;

std::string mashupOf(const std::string &voice, const std::string &base)
{
    return "Voz de " + voice + " com a base de " + base;
}
std::string addedBetween(const std::string &voice, const std::string &base)
{
    return "Mashup adicionado entre “" + voice + "” e “" + base + "”.";
}
// What the person reads when the app says no.
std::string refusal(Desk &desk, const std::string &voice, const std::string &base, const MashupLimits &limits = {})
{
    const auto before = desk.bus.snapshot();
    const auto revision = desk.bus.revision();
    const auto jobs = desk.jobs->list().size();
    const auto error = desk.room->makeMashup(desk.id(voice), desk.id(base), limits);
    REQUIRE(error);
    CHECK(error->code == ErrorCode::InvalidTarget);
    // Nothing started, and the queue keeps its order.
    CHECK_FALSE(desk.room->state().mashup);
    CHECK(desk.jobs->list().size() == jobs);
    CHECK(desk.bus.revision() == revision);
    CHECK((desk.bus.snapshot() == before));
    return error->message;
}
bool redo(Desk &desk)
{
    const auto done = desk.bus.redo([&](const auto &now, const auto &then) { return desk.room->review(now, then); }).ok;
    desk.turns();
    return done;
}
room::PlacedSong inMix(const Desk &desk, const std::string &name)
{
    const auto mix = room::readTimeline(desk.bus.snapshot());
    const auto song = std::ranges::find(mix.songs, desk.id(name), &room::PlacedSong::entryId);
    REQUIRE(song != mix.songs.end());
    return *song;
}
// So many seconds after the song starts.
void playIn(Desk &desk, const std::string &name, double seconds)
{
    desk.playAt(double(inMix(desk, name).start) / rate + seconds);
    REQUIRE(desk.room->state().playback->song.name == name);
}
MashupRecipe recipeOf(const Desk &desk, const std::string &name)
{
    const auto project = desk.bus.snapshot();
    return std::ranges::find(project.media, desk.media(name), &MediaItem::id)->mashup.value();
}
double seconds(const MashupExcerpt &part)
{
    return double(part.endSample - part.startSample) / rate;
}
} // namespace

TEST_CASE("A mashup of two songs that are apart takes the base to right after the voice, and goes between the two",
          "[mashupPlace]")
{
    const Names songs{"Cais", "Maré", "Lume", "Farol", "Vento"};
    const auto [voice, base, inARow] = GENERATE(
        table<std::string, std::string, Names>({{"Maré", "Vento", {"Cais", "Maré", "Vento", "Lume", "Farol"}},
                                                {"Farol", "Maré", {"Cais", "Lume", "Farol", "Maré", "Vento"}},
                                                // Nobody heard the first song yet, so it may move too.
                                                {"Lume", "Cais", {"Maré", "Lume", "Cais", "Farol", "Vento"}}}));
    CAPTURE(voice, base);
    Desk desk;
    for (const auto &name : songs)
        desk.add(name);
    const auto before = desk.bus.snapshot();
    desk.holdSeparating = true;
    REQUIRE_FALSE(desk.room->makeMashup(desk.id(voice), desk.id(base)));
    // At once, so that the person sees where it will play.
    CHECK(desk.names() == inARow);
    desk.waitStep(Mashup::Step::Separating);
    CHECK(desk.names() == inARow);
    desk.holdSeparating = false;
    const auto notice = desk.waitEnd();
    CHECK(notice.tone == Tone::Success);
    CHECK(notice.text == addedBetween(voice, base));
    CHECK(notice.canUndo);
    desk.finishJobs();

    const auto made = mashupOf(voice, base);
    auto between = inARow;
    between.insert(std::ranges::find(between, base), made);
    CHECK(desk.names() == between);
    CHECK(recipeOf(desk, made).bridge);
    // The sound goes on from one to the other.
    CHECK(room::goesOn(inMix(desk, voice), inMix(desk, made)));
    CHECK(room::goesOn(inMix(desk, made), inMix(desk, base)));

    // The mashup is one step, and the order that it asked for is another.
    const auto after = desk.bus.snapshot();
    REQUIRE(desk.undo());
    CHECK(desk.names() == inARow);
    REQUIRE(desk.undo());
    CHECK((desk.bus.snapshot() == before));
    REQUIRE(redo(desk));
    CHECK(desk.names() == inARow);
    REQUIRE(redo(desk));
    CHECK((desk.bus.snapshot() == after));
}

TEST_CASE("While its first song plays, the base of a mashup becomes the next song", "[mashupPlace]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol", "Vento"})
        desk.add(name);
    desk.playAt(2);
    const auto playing = inMix(desk, "Maré");
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Vento")));
    CHECK(desk.waitEnd().text == addedBetween("Maré", "Vento"));
    CHECK(desk.names() == Names{"Maré", mashupOf("Maré", "Vento"), "Vento", "Lume", "Farol"});
    // What is heard stays where it is.
    const auto now = inMix(desk, "Maré");
    CHECK(now.start == playing.start);
    CHECK(now.clip.sourceOffsetSamples == playing.clip.sourceOffsetSamples);
    CHECK(desk.room->state().playback->song.name == "Maré");
}

TEST_CASE("Two songs in a row do not move for their mashup, which is one step to undo", "[mashupPlace]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol"})
        desk.add(name);
    const auto before = desk.bus.snapshot();
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    CHECK((desk.bus.snapshot() == before));
    CHECK(desk.waitEnd().text == addedBetween("Maré", "Lume"));
    CHECK(desk.names() == Names{"Maré", mashupOf("Maré", "Lume"), "Lume", "Farol"});
    REQUIRE(desk.undo());
    CHECK((desk.bus.snapshot() == before));
}

// It used to go to the end of the queue.
TEST_CASE("A mashup whose voice is over, or whose base already started, is refused, and nothing changes",
          "[mashupPlace]")
{
    Desk desk;
    for (const auto *name : {"Cais", "Maré", "Lume", "Farol", "Vento"})
        desk.add(name);
    playIn(desk, "Lume", 12);
    CHECK(refusal(desk, "Maré", "Farol") == "“Maré” já passou do ponto em que o mashup entraria. Para usar a voz dela, "
                                            "coloque-a de novo na fila.");
    CHECK(refusal(desk, "Farol", "Maré") == "“Maré” já tocou. Para usar a base dela, coloque-a de novo na fila.");
    CHECK(refusal(desk, "Farol", "Lume") ==
          "“Lume” já começou a tocar, então não pode mais ir para depois de “Farol”.");
    // None of them is offered either.
    desk.room->chooseMashup();
    desk.turns();
    const auto offered = desk.room->state().mashup;
    REQUIRE(offered);
    CHECK_FALSE(offered->pairs.empty());
    for (const auto &pair : offered->pairs)
    {
        CHECK(pair.voice != desk.id("Cais"));
        CHECK(pair.voice != desk.id("Maré"));
        for (const auto *name : {"Cais", "Maré", "Lume"})
            CHECK(pair.base != desk.id(name));
    }
    desk.room->cancelMashup();

    // With too little left of the song that plays, it is late for any base.
    playIn(desk, "Lume", 31);
    const std::string late = "“Lume” já passou do ponto em que o mashup entraria.";
    CHECK(refusal(desk, "Lume", "Farol") == late);
    CHECK(refusal(desk, "Lume", "Vento") == late);
    // When the two do not go together, another place would not help.
    desk.add("Lento", {.bpm = 90});
    CHECK(refusal(desk, "Lento", "Lume") == "As velocidades são distantes, e as batidas brigariam.");

    // Back in the queue, the same song gives its voice again.
    const auto old = desk.id("Maré");
    REQUIRE_FALSE(desk.room->requeueSong(old, std::nullopt));
    desk.turns();
    const auto queue = desk.bus.snapshot().queue;
    const auto again = std::ranges::find(queue, old, &QueueEntry::replacesEntryId)->id;
    REQUIRE_FALSE(desk.room->makeMashup(again, desk.id("Farol")));
    CHECK(desk.waitEnd().text == addedBetween("Maré", "Farol"));
}

TEST_CASE("The songs that another mashup joins move together, and no mashup goes in between them", "[mashupPlace]")
{
    Desk desk;
    // Long enough for two mashups, one at each end.
    for (const auto *name : {"Cais", "Maré", "Lume", "Farol", "Vento"})
        desk.add(name, {.beats = 240});
    desk.make("Maré", "Lume");
    const auto first = mashupOf("Maré", "Lume");
    REQUIRE(desk.names() == Names{"Cais", "Maré", first, "Lume", "Farol", "Vento"});
    CHECK(refusal(desk, "Maré", "Vento") == "“Maré” já continua em outro mashup. Tire esse mashup no × primeiro.");
    CHECK(refusal(desk, "Vento", "Lume") == "“Lume” já vem de outro mashup. Tire esse mashup no × primeiro.");
    CHECK(refusal(desk, "Lume", "Maré") ==
          "“Lume” e “Maré” já tocam juntas em um mashup. Tire esse mashup no × primeiro.");

    desk.make("Vento", "Maré");
    const auto second = mashupOf("Vento", "Maré");
    CHECK(desk.names() == Names{"Cais", "Farol", "Vento", second, "Maré", first, "Lume"});
    desk.make("Lume", "Cais");
    CHECK(desk.names() == Names{"Farol", "Vento", second, "Maré", first, "Lume", mashupOf("Lume", "Cais"), "Cais"});
    // Each song still plays alone between the two mashups that it is part of.
    CHECK(recipeOf(desk, first).voice.startSample - recipeOf(desk, second).base.endSample >= 8 * rate);
    CHECK(recipeOf(desk, mashupOf("Lume", "Cais")).voice.startSample - recipeOf(desk, first).base.endSample >=
          8 * rate);
}

TEST_CASE("What another mashup already took of a song counts in the new order, before anything is separated",
          "[mashupPlace]")
{
    const bool isLong = GENERATE(false, true);
    CAPTURE(isLong);
    Desk desk;
    desk.add("Maré", {.beats = isLong ? 240 : 96});
    desk.add("Lume");
    desk.make("Maré", "Lume");
    // Out of its place, the mashup is right after "Maré" again once "Lume" goes before it.
    const auto first = mashupOf("Maré", "Lume");
    REQUIRE(desk.bus.execute(MoveInQueueCommand{desk.id(first), desk.id("Lume"), true}).ok);
    desk.turns();
    REQUIRE(desk.names() == Names{"Maré", "Lume", first});
    if (isLong)
    {
        desk.make("Lume", "Maré");
        CHECK(desk.names() == Names{"Lume", mashupOf("Lume", "Maré"), "Maré", first});
    }
    else
        CHECK(refusal(desk, "Lume", "Maré") == "“Maré” não tem um trecho que sirva para ligar as duas músicas.");
}

TEST_CASE("After a mashup stops halfway, its two songs stay in a row, and another try works", "[mashupPlace]")
{
    const bool fails = GENERATE(false, true);
    CAPTURE(fails);
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol", "Vento"})
        desk.add(name);
    const auto before = desk.bus.snapshot();
    const Names inARow{"Maré", "Vento", "Lume", "Farol"};
    desk.failBuilding = fails;
    desk.holdSeparating = !fails;
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Vento")));
    if (!fails)
    {
        desk.waitStep(Mashup::Step::Separating);
        desk.room->cancelMashup();
    }
    const auto notice = desk.waitEnd();
    CHECK(notice.tone == (fails ? Tone::Error : Tone::Info));
    REQUIRE(notice.canRetry);
    CHECK_FALSE(notice.canUndo);
    desk.failBuilding = desk.holdSeparating = false;
    desk.finishJobs();
    CHECK(desk.names() == inARow);

    SECTION("The order is one step to undo")
    {
        REQUIRE(desk.undo());
        CHECK((desk.bus.snapshot() == before));
        // The same mashup asks for it again.
        desk.room->retryNotice(notice.id);
        CHECK(desk.names() == inARow);
        CHECK(desk.waitEnd().text == addedBetween("Maré", "Vento"));
    }
    SECTION("Another try does not change it")
    {
        desk.room->retryNotice(notice.id);
        CHECK(desk.waitEnd().text == addedBetween("Maré", "Vento"));
        REQUIRE(desk.undo());
        CHECK(desk.names() == inARow);
        REQUIRE(desk.undo());
        CHECK((desk.bus.snapshot() == before));
    }
}

TEST_CASE("Undoing the order while the mashup is made keeps it out of the queue", "[mashupPlace]")
{
    const auto step = GENERATE(Mashup::Step::Separating, Mashup::Step::Building);
    CAPTURE(static_cast<int>(step));
    Desk desk;
    for (const auto *name : {"Maré", "Lume", "Farol"})
        desk.add(name);
    const auto before = desk.bus.snapshot();
    (step == Mashup::Step::Separating ? desk.holdSeparating : desk.holdBuilding) = true;
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Farol")));
    desk.waitStep(step);
    REQUIRE(desk.undo());
    desk.holdSeparating = desk.holdBuilding = false;
    const auto notice = desk.waitEnd();
    CHECK(notice.tone == Tone::Error);
    CHECK(notice.text == "“Maré” e “Farol” não estão mais em seguida. O mashup ficou fora da fila.");
    CHECK((desk.bus.snapshot() == before));
}

TEST_CASE("While a mashup is made, neither shuffle nor the automatic order parts the songs that it put in a row",
          "[mashupPlace]")
{
    const bool shuffles = GENERATE(true, false);
    CAPTURE(shuffles);
    std::vector<std::function<void()>> orders;
    room::Ordering ordering;
    ordering.randomSeed = 7;
    if (!shuffles)
        ordering.inBackground = [&](std::function<void()> work) { orders.push_back(std::move(work)); };
    Desk desk(std::move(ordering));
    const auto answer = [&] {
        for (int i = 0; i < 4; ++i)
        {
            for (const auto &work : std::exchange(orders, {}))
                work();
            desk.turns();
        }
    };
    desk.add("Maré");
    desk.playAt(1);
    // "Lume" is the furthest from the song that plays, so the app would leave it for the end.
    for (const auto *name : {"Farol", "Vento"})
        desk.add(name);
    desk.add("Lume", {.bpm = 126, .key = "3A"});
    answer();
    REQUIRE(desk.names() == Names{"Maré", "Farol", "Vento", "Lume"});
    desk.holdSeparating = true;
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    CHECK(desk.names() == Names{"Maré", "Lume", "Farol", "Vento"});
    for (const auto *name : {"Brisa", "Areia"})
        desk.add(name);
    answer();
    for (int i = 0; shuffles && i < 6; ++i)
    {
        REQUIRE_FALSE(desk.room->setShuffle(i % 2 == 0));
        desk.turns();
    }
    const auto now = desk.names();
    REQUIRE(now.size() == 6);
    CHECK(Names{now[0], now[1]} == Names{"Maré", "Lume"});
    desk.holdSeparating = false;
    CHECK(desk.waitEnd().text == addedBetween("Maré", "Lume"));
    const auto then = desk.names();
    CHECK(Names{then[0], then[1], then[2]} == Names{"Maré", mashupOf("Maré", "Lume"), "Lume"});
}

TEST_CASE("A mashup ends where the person chose in the lyrics, and is short when they ask for it", "[mashupPlace]")
{
    // Each song has 48 s, and in the usual mashup the voice takes the last 24 s.
    const auto [limits, end, length] = GENERATE(table<MashupLimits, double, double>({{{}, 48.24, 24},
                                                                                     {{36.5, false}, 36.24, 24},
                                                                                     {{36.24, false}, 36.24, 24},
                                                                                     // Shorter, but closer to it.
                                                                                     {{31.0, false}, 30.24, 22},
                                                                                     {{{}, true}, 48.24, 20},
                                                                                     {{36.5, true}, 36.24, 20},
                                                                                     {{28.5, false}, 28.24, 20}}));
    const bool isApart = GENERATE(false, true);
    CAPTURE(limits.voiceEndSeconds.value_or(0), limits.isShort, isApart);
    Desk desk;
    for (const auto *name : {"Maré", isApart ? "Farol" : "Lume", isApart ? "Lume" : "Farol"})
        desk.add(name);
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume"), limits));
    CHECK(desk.waitEnd().text == addedBetween("Maré", "Lume"));
    const auto made = mashupOf("Maré", "Lume");
    CHECK(desk.names() == Names{"Maré", made, "Lume", "Farol"});
    const auto recipe = recipeOf(desk, made);
    CHECK(recipe.voice.endSample == std::llround(end * rate));
    CHECK(seconds(recipe.voice) == length);
    CHECK(seconds(recipe.base) == length);
}

TEST_CASE("An end of the voice that leaves no time for a mashup is refused, and the base does not move",
          "[mashupPlace]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Farol", "Lume"})
        desk.add(name);
    const std::string tooSoon = "Até o ponto escolhido de “Maré” não há 20 segundos que sirvam para um mashup. Escolha "
                                "um ponto mais adiante.",
                      outside = "O ponto escolhido para terminar o mashup fica fora de “Maré”. Escolha outro.";
    for (const bool isShort : {false, true})
    {
        CHECK(refusal(desk, "Maré", "Lume", {20, isShort}) == tooSoon);
        // The song also plays alone for a while.
        CHECK(refusal(desk, "Maré", "Lume", {27, isShort}) == tooSoon);
        for (const double end :
             {0.0, -1.0, 49.0, std::numeric_limits<double>::infinity(), std::numeric_limits<double>::quiet_NaN()})
            CHECK(refusal(desk, "Maré", "Lume", {end, isShort}) == outside);
    }
    // The playback may be past every place before that point, but not past the ones after it.
    playIn(desk, "Maré", 20);
    CHECK(refusal(desk, "Maré", "Lume", {36.5, false}) == "“Maré” já passou do ponto em que o mashup entraria.");
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    CHECK(desk.waitEnd().text == addedBetween("Maré", "Lume"));
}

TEST_CASE("Another try keeps the end that the person chose", "[mashupPlace]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Lume"})
        desk.add(name);
    desk.failBuilding = true;
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume"), {36.5, true}));
    const auto notice = desk.waitEnd();
    REQUIRE(notice.canRetry);
    desk.failBuilding = false;
    desk.room->retryNotice(notice.id);
    CHECK(desk.waitEnd().text == addedBetween("Maré", "Lume"));
    const auto recipe = recipeOf(desk, mashupOf("Maré", "Lume"));
    CHECK(recipe.voice.endSample == std::llround(36.24 * rate));
    CHECK(seconds(recipe.voice) == 20);
}

// The app made them when the two songs were not in a row, until 31/12/2026.
TEST_CASE("An older mashup that is not between its songs still plays as a song like any other", "[mashupPlace]")
{
    Desk desk;
    for (const auto *name : {"Maré", "Farol", "Lume"})
        desk.add(name);
    const std::string old = mashupOf("Maré", "Lume");
    desk.addOldMashup("Maré", "Lume");
    desk.add("Vento");
    REQUIRE(desk.names() == Names{"Maré", "Farol", "Lume", old, "Vento"});

    // It enters and leaves with a transition, and all of it plays.
    const auto rows = desk.room->state().queue;
    const auto row = std::ranges::find(rows, desk.id(old), [](const auto &queued) { return queued.song.id; });
    REQUIRE(row != rows.end());
    CHECK_FALSE(row->bridge);
    CHECK(row->transition);
    CHECK_FALSE(row->transitionBlocked);
    const auto lume = inMix(desk, "Lume"), placed = inMix(desk, old), vento = inMix(desk, "Vento");
    CHECK(placed.start < lume.end);
    CHECK(vento.start < placed.end);
    CHECK(vento.start > placed.start + 8 * rate);
    playIn(desk, old, 12);
    CHECK(desk.room->state().playback->state == Transport::State::playing);
    CHECK_FALSE(desk.room->state().playback->bridge);

    // It is no part of another mashup, but the songs around it still make theirs, and none of it moves with them.
    desk.clock.now = {};
    desk.turns();
    CHECK(refusal(desk, old, "Vento") == "“" + old + "” já é um mashup. Escolha uma música que não seja um.");
    desk.make("Lume", "Vento");
    CHECK(desk.names() == Names{"Maré", "Farol", "Lume", mashupOf("Lume", "Vento"), "Vento", old});
}
