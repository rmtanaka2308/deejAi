// Acceptance tests of changing the transition between two songs of the queue by hand (RF-39, RF-20, ADR 0013): what the
// editor offers, what applying it does to the project and what is refused. RoomChoiceTests.cpp is about how the mix
// follows a choice that the project already has.
#include "ChoiceDesk.h"
#include "QueueEdits.h"
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <map>
#include <optional>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;
using room::SongChange;
using enum TransitionType;
using Error = std::optional<CommandError>;

// What the person reads.
constexpr auto closed = "A fila mudou enquanto você escolhia. Abra a transição de novo.";
constexpr auto isBeingRead = "Esta música ainda está sendo lida.";
constexpr auto beforeIsBeingRead = "A música antes desta ainda está sendo lida.";
constexpr auto isBeingAnalyzed = "Esta música ainda está sendo analisada.";
constexpr auto beforeIsBeingAnalyzed = "A música antes desta ainda está sendo analisada.";
constexpr auto wasNotAnalyzed = "Não conseguimos analisar esta música, então não dá para mudar a transição para ela.";
constexpr auto beforeWasNotAnalyzed =
    "Não conseguimos analisar a música antes desta, então não dá para mudar esta transição.";
constexpr auto tooLateForLonger = "Já não dá tempo para uma troca mais longa.";
constexpr auto isStarting = "A troca começa em instantes.";
constexpr auto apart = "As velocidades são distantes, e as batidas brigariam.";

std::string textOf(const Error &error)
{
    return error ? error->message : "accepted";
}

std::vector<double> beatsOf(const room::TransitionEditor &editor, TransitionType type)
{
    std::vector<double> beats;
    for (const auto &duration : editor.choices.at(type).durations)
        beats.push_back(duration.beats);
    return beats;
}

// The editor that is on the screen, after checking what the page takes for granted.
room::TransitionEditor shown(const Desk &desk, const std::string &from, const std::string &to)
{
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);
    CHECK_FALSE(editor->id.empty());
    CHECK(editor->song == desk.entry(to).id);
    CHECK(editor->from == from);
    REQUIRE(editor->choices.size() == 4);
    for (const auto &[type, choice] : editor->choices)
    {
        INFO("type " << int(type));
        CHECK(choice.durations.empty() == (type == Cut || choice.blocked.has_value()));
        CHECK(choice.usual.has_value() == !choice.durations.empty());
    }
    // The page compares the beats to know whether the person changed anything, so they are not rounded.
    if (editor->transition.type == Cut)
        CHECK(editor->transition.beats == 0);
    else
    {
        const auto beats = beatsOf(*editor, editor->transition.type);
        CHECK(std::ranges::find(beats, editor->transition.beats) != beats.end());
    }
    return *editor;
}
room::TransitionEditor open(Desk &desk, const std::string &from, const std::string &to)
{
    CHECK(textOf(desk.room->editTransition(desk.entry(to).id)) == "accepted");
    return shown(desk, from, to);
}

// The row of a song in the queue of the screen.
room::QueuedSong rowOf(const Desk &desk, const std::string &name)
{
    const auto queue = desk.room->state().queue;
    const auto row = std::ranges::find(queue, name, [](const auto &queued) { return queued.song.name; });
    REQUIRE(row != queue.end());
    return *row;
}

// Asks for it, and checks that the refusal changes nothing.
void refuse(Desk &desk, const std::string &reason, const room::TransitionEditor &editor, TransitionType type,
            double beats)
{
    const auto revision = desk.bus.revision();
    CHECK(textOf(desk.room->applyTransition(editor.id, type, beats)) == reason);
    CHECK(desk.bus.revision() == revision);
}

TEST_CASE("The editor offers what fits between the two songs, and applying each one is one step of undo", "[editor]")
{
    struct Case
    {
        double to;
        Beat beat;
        std::map<TransitionType, std::vector<double>> offered;
    };
    // By ADR 0009: on the beat, a rise between distant speeds, and 3 s when there is no beat. 16 beats of 128 BPM are
    // 7.5 s, so whoever rounds them in two ways shows two numbers.
    const auto [to, beat, offered] =
        GENERATE(Case{132, Beat::Steady, {{Crossfade, {8, 16, 32}}, {BassSwap, {8, 16, 32}}, {Fade, {}}, {Cut, {}}}},
                 Case{96, Beat::Steady, {{Crossfade, {}}, {BassSwap, {}}, {Fade, {2, 4, 8}}, {Cut, {}}}},
                 Case{128, Beat::None, {{Crossfade, {6.4}}, {BassSwap, {}}, {Fade, {}}, {Cut, {}}}});
    INFO("into " << to << " BPM");
    Desk desk;
    desk.add("a", 128);
    desk.add("b", to, 96, beat);
    const auto queue = desk.queue();
    const auto mix = desk.songs();
    const auto first = open(desk, "a", "b");
    CHECK(rowOf(desk, "b").transition == first.transition);

    std::vector<std::pair<Record, double>> all{{Record{Cut, 0}, 0}};
    for (const auto &[type, beats] : offered)
    {
        INFO("type " << int(type));
        const auto &choice = first.choices.at(type);
        REQUIRE(choice.durations.size() == beats.size());
        CHECK(choice.blocked.has_value() == (type != Cut && beats.empty()));
        for (std::size_t i = 0; i < beats.size(); ++i)
        {
            CHECK(std::abs(choice.durations[i].beats - beats[i]) < 0.001);
            all.push_back({{type, choice.durations[i].beats}, choice.durations[i].seconds});
        }
        if (choice.blocked)
            refuse(desk, *choice.blocked, first, type, 8);
    }
    for (const auto &[asked, seconds] : all)
    {
        if (asked == Record{first.transition.type, first.transition.beats})
            continue;
        INFO("asked for type " << int(asked.type) << ", " << asked.beats << " beats");
        const auto editor = open(desk, "a", "b");
        REQUIRE(textOf(desk.room->applyTransition(editor.id, asked.type, asked.beats)) == "accepted");
        // At once, without waiting for the next look of the app.
        CHECK_FALSE(desk.room->state().editor);
        REQUIRE(changeInto(desk, "b") == std::optional(asked));
        CHECK(desk.entry("b").chosenTransition == ChosenTransition{asked.type, asked.beats, desk.entry("a").id});
        CHECK(rowOf(desk, "b").transition == room::ShownTransition{asked.type, asked.beats, seconds});
        const auto after = room::readTimeline(desk.bus.snapshot());
        const auto heard = double(after.songs[0].end - room::changeStart(after, 1)) / rate;
        // A rise goes on after the first song ends, until the bass of the other one is whole.
        if (asked.type != Fade)
            CHECK(std::abs(heard - seconds) <= 0.51);
        desk.turns();
        const auto applied = desk.queue();
        const auto appliedMix = desk.songs();

        REQUIRE(desk.undo());
        desk.turns();
        CHECK(desk.queue() == queue);
        CHECK(desk.songs() == mix);
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(desk.queue() == applied);
        CHECK(desk.songs() == appliedMix);
        REQUIRE(desk.undo());
        desk.turns();
    }
}

TEST_CASE("Applying what is already there, or giving up, closes the editor and leaves nothing to undo", "[editor]")
{
    struct Case
    {
        Beat beat;
        std::optional<Record> chosen;
        Record there;
    };
    // The last choice does not fit between these songs, so the one of the app plays. 3 s of 123 BPM are 6.15 beats.
    const auto [beat, chosen, there] =
        GENERATE(Case{Beat::Steady, {}, {BassSwap, 16}}, Case{Beat::Steady, Record{Cut, 0}, {Cut, 0}},
                 Case{Beat::None, {}, {Crossfade, 6.15}}, Case{Beat::None, Record{Crossfade, 6.15}, {Crossfade, 6.15}},
                 Case{Beat::Steady, Record{Fade, 4}, {BassSwap, 16}});
    const bool apply = GENERATE(true, false);
    INFO((apply ? "apply, " : "cancel, ") << (chosen ? "chosen before" : "automatic"));
    Desk desk;
    desk.add("a", 123);
    desk.add("b", 124, 96, beat);
    if (chosen)
        desk.choose("b", chosen->type, chosen->beats);
    desk.turns();
    const auto revision = desk.bus.revision();
    const auto editor = open(desk, "a", "b");
    CHECK(editor.transition.type == there.type);
    CHECK(std::abs(editor.transition.beats - there.beats) < 0.001);
    if (apply)
        CHECK(textOf(desk.room->applyTransition(editor.id, editor.transition.type, editor.transition.beats)) ==
              "accepted");
    else
        desk.room->cancelTransition();
    CHECK_FALSE(desk.room->state().editor);
    desk.turns();
    CHECK(desk.bus.revision() == revision);
}

TEST_CASE("In a project that is opened again, the queue shows the same transitions", "[editor]")
{
    const auto [to, type, beats] =
        GENERATE(std::tuple{96.0, Fade, 8.0}, std::tuple{132.0, BassSwap, 16.0}, std::tuple{132.0, Cut, 0.0});
    INFO("into " << to << " BPM");
    Desk desk;
    desk.add("a", 128);
    desk.add("b", to);
    desk.choose("b", type, beats);
    desk.turns();
    const auto before = rowOf(desk, "b").transition;
    REQUIRE(before);
    REQUIRE(before->type == type);
    desk.openRoom();
    desk.turns();
    CHECK(rowOf(desk, "b").transition == before);
    CHECK(open(desk, "a", "b").transition == before);
}

TEST_CASE("The editor closes when its two songs are no longer one after the other", "[editor]")
{
    Desk desk;
    for (const auto &[name, bpm] : {std::pair{"a", 120.0}, std::pair{"b", 124.0}, std::pair{"c", 118.0},
                                    std::pair{"d", 122.0}, std::pair{"e", 121.0}})
        desk.add(name, bpm);
    const auto id = [&](const std::string &name) { return desk.entry(name).id; };
    // The two songs go to another place together, and it is still the same change.
    const auto old = open(desk, "b", "c");
    REQUIRE_FALSE(desk.room->move(id("d"), id("a")));
    REQUIRE(desk.order() == "a d b c e");
    CHECK(shown(desk, "b", "c").id == old.id);

    SECTION("Another song comes between them")
    {
        REQUIRE_FALSE(desk.room->move(id("e"), id("b")));
    }
    SECTION("The one that enters is moved away")
    {
        REQUIRE_FALSE(desk.room->move(id("c"), id("a")));
    }
    SECTION("The one that leaves is taken out")
    {
        REQUIRE_FALSE(desk.room->remove(id("b")));
    }
    SECTION("The one that enters is taken out")
    {
        REQUIRE_FALSE(desk.room->remove(id("c")));
    }
    SECTION("An undo takes one of them out")
    {
        // The files entered one by one, and "d" was moved after all of them.
        for (int i = 0; i < 4; ++i)
            REQUIRE(desk.undo());
        REQUIRE(desk.order() == "a b");
    }
    SECTION("Another project is open")
    {
        desk.openRoom();
    }
    // Before the next look of the app, because the page may answer to what it had on the screen.
    refuse(desk, closed, old, Crossfade, 8);
    CHECK_FALSE(desk.room->state().editor);
    desk.turns();
    refuse(desk, closed, old, Crossfade, 8);
    for (const auto &entry : desk.queue())
        CHECK_FALSE(entry.chosenTransition);
}

TEST_CASE("What stopped fitting is refused with the reason, and the open editor shows what fits now", "[editor]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.playAt(5 * rate);
    const auto old = open(desk, "a", "b");
    REQUIRE(beatsOf(old, BassSwap) == std::vector<double>{8, 16, 32});

    SECTION("There is no more time for the longest one")
    {
        // "a" ends at 48 s, so the change with 32 beats would start at 32 s and the one with 16 starts at 40 s.
        desk.playAt(35 * rate);
        const auto now = shown(desk, "a", "b");
        CHECK(now.id == old.id);
        CHECK(now.transition == old.transition);
        for (const auto type : {Crossfade, BassSwap})
        {
            CHECK(beatsOf(now, type) == std::vector<double>{8, 16});
            CHECK(now.choices.at(type).reason == std::optional<std::string>(tooLateForLonger));
            refuse(desk, tooLateForLonger, old, type, 32);
        }
        CHECK(desk.room->state().editor);
        REQUIRE(textOf(desk.room->applyTransition(old.id, BassSwap, 8)) == "accepted");
        CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 8}));
    }
    SECTION("The app learned that the speeds are far apart")
    {
        desk.tunes.at("b") = {90, analysisOf("b", 90, 72, Beat::Steady)};
        desk.learn();
        const auto now = shown(desk, "a", "b");
        CHECK(now.id == old.id);
        CHECK(now.transition.type == Fade);
        CHECK(now.choices.at(BassSwap).blocked == std::optional<std::string>(apart));
        refuse(desk, apart, old, BassSwap, 8);
        CHECK(desk.room->state().editor);
        REQUIRE(textOf(desk.room->applyTransition(old.id, Fade, 2)) == "accepted");
        CHECK(changeInto(desk, "b") == std::optional(Record{Fade, 2}));
    }
}

TEST_CASE("Right before the change it is too late, and the editor closes when the next song enters", "[editor]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    desk.playAt(5 * rate);
    const auto editor = open(desk, "a", "b");
    const auto songs = desk.songs();
    desk.playAt(songs[1].start - rate);
    // The screen explains it in the open editor, with the reason of the row.
    CHECK(shown(desk, "a", "b").id == editor.id);
    CHECK(rowOf(desk, "b").blocked == std::optional<std::string>(room::kChangeIsNear));
    refuse(desk, room::kChangeIsNear, editor, Crossfade, 8);
    desk.room->cancelTransition();
    CHECK(textOf(desk.room->editTransition(desk.entry("b").id)) == room::kChangeIsNear);
    CHECK_FALSE(desk.room->state().editor);
    // The next one still can.
    const auto next = open(desk, "b", "c");

    desk.playAt(songs[1].start + rate);
    CHECK(textOf(desk.room->editTransition(desk.entry("b").id)) == room::kAlreadyPlayed);
    CHECK(shown(desk, "b", "c").id == next.id);
    desk.playAt(songs[2].start + rate);
    CHECK_FALSE(desk.room->state().editor);
    refuse(desk, closed, next, Crossfade, 8);
    CHECK(desk.songs() == songs);
}

TEST_CASE("The transition of a song that the app does not know yet cannot be changed", "[editor]")
{
    Desk desk;
    const auto why = [&](const std::string &name) { return textOf(desk.room->editTransition(desk.entry(name).id)); };
    SECTION("It was not read")
    {
        desk.add("a", 120);
        desk.add("b", 124);
        desk.holdFiles = true;
        desk.tunes["x"] = {122, analysisOf("x", 122, 96, Beat::Steady)};
        desk.room->add({"x"});
        CHECK(why("x") == isBeingRead);
        REQUIRE_FALSE(desk.room->move(desk.entry("x").id, desk.entry("a").id));
        CHECK(why("b") == beforeIsBeingRead);
        CHECK_FALSE(desk.room->state().editor);
        // What the mix has is the change from "a", which is not the song right before it.
        CHECK_FALSE(rowOf(desk, "b").transition);

        desk.holdFiles = false;
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
        while (desk.songs().size() < 3 && std::chrono::steady_clock::now() < deadline)
        {
            desk.jobs->pump();
            desk.turns(1);
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        desk.turns();
        open(desk, "a", "x");
        open(desk, "x", "b");
    }
    SECTION("It was not analyzed")
    {
        desk.add("a", 120);
        desk.add("b", 124, 96, Beat::Steady, false);
        desk.add("c", 118);
        CHECK(why("b") == isBeingAnalyzed);
        CHECK(why("c") == beforeIsBeingAnalyzed);
        CHECK_FALSE(desk.room->state().editor);
        desk.learn({"b"});
        open(desk, "a", "b");
        open(desk, "b", "c");
    }
    SECTION("Its analysis failed")
    {
        desk.add("a", 120);
        desk.add("b", 124, 96, Beat::Steady, false);
        desk.add("c", 118);
        desk.tunes.at("b").failed = true;
        desk.learn();
        CHECK(why("b") == wasNotAnalyzed);
        CHECK(why("c") == beforeWasNotAnalyzed);
        CHECK_FALSE(desk.room->state().editor);
    }
    SECTION("It is not in the queue")
    {
        desk.add("a", 120);
        CHECK(textOf(desk.room->editTransition(generateId())) == room::kNotInQueue);
    }
}

TEST_CASE("Next with two clicks makes its short change, whatever was chosen in the editor", "[editor]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 118);
    desk.playAt(5 * rate);
    REQUIRE(textOf(desk.room->applyTransition(open(desk, "a", "b").id, Crossfade, 32)) == "accepted");
    const auto choice = desk.entry("b").chosenTransition;
    desk.playAt(11 * rate);
    const auto editor = open(desk, "a", "b");
    CHECK(editor.transition.type == Crossfade);
    CHECK(editor.transition.beats == 32);
    REQUIRE_FALSE(desk.room->next(SongChange::Transition));
    // Until the next bar the first song still plays alone, but the change is no longer the one of the editor.
    refuse(desk, isStarting, editor, Crossfade, 8);
    CHECK(textOf(desk.room->editTransition(desk.entry("b").id)) == isStarting);
    desk.turns();
    CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 8}));
    CHECK(desk.songs()[0].end < 20 * rate);
    CHECK(desk.entry("b").chosenTransition == choice);
}

TEST_CASE("Going back with the editor open, it offers again what has time now", "[editor]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.playAt(5 * rate);
    const auto editor = open(desk, "a", "b");
    const auto isWhole = [&] {
        const auto now = shown(desk, "a", "b");
        CHECK(now.id == editor.id);
        CHECK(now.choices == editor.choices);
        CHECK(now.transition == editor.transition);
    };
    SECTION("After there was no time for the longest one")
    {
        desk.playAt(35 * rate);
        REQUIRE(beatsOf(shown(desk, "a", "b"), BassSwap) == std::vector<double>{8, 16});
        // At once, without waiting for the next look of the app.
        REQUIRE_FALSE(desk.room->previous());
        REQUIRE(desk.clock.now.sample == 0);
        isWhole();
    }
    SECTION("After Next was asked for")
    {
        desk.playAt(11 * rate);
        REQUIRE_FALSE(desk.room->next(SongChange::Transition));
        refuse(desk, isStarting, editor, BassSwap, 32);
        REQUIRE_FALSE(desk.room->previous());
        REQUIRE(desk.clock.now.sample == 0);
        isWhole();
    }
    REQUIRE(textOf(desk.room->applyTransition(editor.id, BassSwap, 32)) == "accepted");
    CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 32}));
    desk.turns();
    CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 32}));
}

TEST_CASE("The app does not order the queue while the editor is open, nor comes between the two after it", "[editor]")
{
    const bool apply = GENERATE(true, false);
    INFO((apply ? "apply" : "cancel"));
    Desk desk(true);
    desk.add("a", 120, 160);
    desk.add("far", 90);
    const auto editor = open(desk, "a", "far");
    // It has the speed of the first one, so the place that the app gives it is right after that one.
    desk.add("near", 121);
    CHECK(desk.order() == "a far near");
    CHECK(shown(desk, "a", "far").id == editor.id);
    if (apply)
        REQUIRE(textOf(desk.room->applyTransition(editor.id, Fade, 2)) == "accepted");
    else
        desk.room->cancelTransition();
    desk.turns();
    CHECK(desk.order() == (apply ? "a far near" : "a near far"));
}

TEST_CASE("The person can let the app order the queue while the editor is open", "[editor]")
{
    Desk desk(true);
    desk.add("a", 120, 160);
    desk.add("far", 90);
    const auto turn = [&](bool on) {
        const auto revision = desk.bus.revision();
        desk.room->setOrderWaits(on);
        CHECK(desk.room->state().orderWaitsForEditor == on);
        // It is no edit, so there is nothing to undo.
        CHECK(desk.bus.revision() == revision);
    };
    CHECK(desk.room->state().orderWaitsForEditor);

    SECTION("Off, the new order closes the editor of the songs that it separates")
    {
        turn(false);
        const auto editor = open(desk, "a", "far");
        desk.add("near", 121);
        CHECK(desk.order() == "a near far");
        CHECK_FALSE(desk.room->state().editor);
        refuse(desk, closed, editor, Fade, 2);
    }
    SECTION("Off with the editor open, the order that waited comes at once")
    {
        open(desk, "a", "far");
        desk.add("near", 121);
        REQUIRE(desk.order() == "a far near");
        turn(false);
        // One look to ask for the order and another to use it.
        desk.turns(2);
        CHECK(desk.order() == "a near far");
        CHECK_FALSE(desk.room->state().editor);
    }
    SECTION("On again with the editor open, the order waits, even one that was being chosen")
    {
        const auto editor = open(desk, "a", "far");
        turn(false);
        desk.holdOrder = true;
        desk.add("near", 121);
        REQUIRE(desk.calculations.size() == 1);
        turn(true);
        desk.holdOrder = false;
        desk.turns();
        CHECK(desk.order() == "a far near");
        CHECK(shown(desk, "a", "far").id == editor.id);
        desk.room->cancelTransition();
        desk.turns();
        CHECK(desk.order() == "a near far");
    }
}

// #367.
TEST_CASE("The suggestion of the next song shows the transition that was chosen for the two", "[editor]")
{
    Desk desk;
    desk.add("p", 120);
    desk.add("far", 90);
    desk.add("a", 120, 160);
    desk.add("near", 121);
    desk.choose("near", Crossfade, 8);
    desk.turns();
    REQUIRE_FALSE(desk.room->move(desk.entry("a").id, desk.entry("p").id));
    desk.turns();
    REQUIRE(desk.order() == "p a far near");
    desk.playAt(desk.songs()[0].end + 5 * rate);
    const auto suggestion = desk.room->state().suggestion;
    REQUIRE(suggestion);
    REQUIRE(suggestion->song.name == "near");
    CHECK(suggestion->transition.type == Crossfade);
    CHECK(suggestion->transition.beats == 8);

    SECTION("Accepted, that is the one that plays")
    {
        REQUIRE_FALSE(desk.room->acceptSuggestion(suggestion->id));
        CHECK(changeInto(desk, "near") == std::optional(Record{Crossfade, 8}));
    }
    SECTION("Without the choice, the same suggestion shows the one of the app")
    {
        REQUIRE(desk.bus.execute(SetChosenTransitionCommand{desk.entry("near").id}).ok);
        desk.turns();
        const auto now = desk.room->state().suggestion;
        REQUIRE(now);
        CHECK(now->id == suggestion->id);
        CHECK(now->transition.type == BassSwap);
        CHECK(now->transition.beats == 16);
    }
}

// #472: moving an unanalyzed song to first in the last 30 s leaves both new pairs without a transition record until its
// analysis finishes; when it finishes in time, the pair must gain its transition and allow choosing it.
TEST_CASE("Reordering in the last 30 s while the new first song is still analyzing gives it a transition once ready",
          "[editor]")
{
    Desk desk(true);
    // 80 s at 120 BPM; play with 30 s left.
    desk.add("a", 120, 160);
    desk.playAt(50 * rate);
    // "b" finishes analyzing before "c", which is already read (ready == true) but still analyzing.
    desk.add("b", 124, 96, Beat::Steady, true);
    desk.add("c", 122, 96, Beat::Steady, false);
    REQUIRE(desk.order() == "a b c");
    REQUIRE(rowOf(desk, "b").transition.has_value());
    REQUIRE(rowOf(desk, "c").ready);
    REQUIRE_FALSE(rowOf(desk, "c").transition.has_value());
    CHECK(open(desk, "a", "b").transition.type == BassSwap);
    desk.room->cancelTransition();

    // Still inside the last 30 s, the person puts "c" first.
    desk.playAt(55 * rate);
    REQUIRE_FALSE(desk.room->move(desk.entry("c").id, desk.entry("a").id));
    desk.turns();
    REQUIRE(desk.order() == "a c b");

    // Reproduces the autosave seen in #472: no transition records in either pair, and 3 s (6 beats) fades on both.
    CHECK(desk.bus.snapshot().transitions.empty());
    CHECK_FALSE(changeInto(desk, "c").has_value());
    CHECK_FALSE(changeInto(desk, "b").has_value());
    CHECK_FALSE(rowOf(desk, "c").transition.has_value());
    CHECK_FALSE(rowOf(desk, "b").transition.has_value());
    const auto fallback = desk.songs();
    REQUIRE(fallback.size() == 3);
    CHECK(fallback[0].clip.fadeOutBeats == 6.0);
    CHECK(fallback[1].clip.fadeInBeats == 6.0);
    CHECK(fallback[1].clip.fadeOutBeats == 6.0);
    CHECK(fallback[2].clip.fadeInBeats == 6.0);

    // While "c" is still analyzing, the pair stays without a transition, playback continues and order does not change.
    desk.playAt(60 * rate);
    CHECK_FALSE(rowOf(desk, "c").transition.has_value());
    CHECK(desk.order() == "a c b");
    CHECK(desk.clock.now.state == Transport::State::playing);
    CHECK(desk.clock.now.sample == 60 * rate);

    // As soon as "c" finishes analyzing with time left, both pairs gain their transitions and "c" can be edited.
    desk.learn({"c"});
    REQUIRE(rowOf(desk, "c").transition.has_value());
    REQUIRE(rowOf(desk, "b").transition.has_value());
    CHECK(changeInto(desk, "c") == automatic);
    CHECK(changeInto(desk, "b") == automatic);
    const auto editor = open(desk, "a", "c");
    REQUIRE(textOf(desk.room->applyTransition(editor.id, Crossfade, 8)) == "accepted");
    CHECK(changeInto(desk, "c") == std::optional(Record{Crossfade, 8}));
    // Playback kept going and automatic order did not move "c" away (#431).
    CHECK(desk.clock.now.state == Transport::State::playing);
    CHECK(desk.clock.now.sample == 60 * rate);
    CHECK(desk.songs()[0].start == 0);
    CHECK(desk.order() == "a c b");
}

// #472: when the analysis ends and the resulting change uses the same 3 s crossfade already in the mix, the button
// comes back and the person can choose another transition. The project does not change until then.
TEST_CASE("A pair that stays on a 3 s crossfade after analysis still gains a transition to choose", "[editor]")
{
    Desk desk;
    // 48 s at 120 BPM.
    desk.add("a", 120, 96);

    SECTION("The incoming song has no reliable beat")
    {
        desk.playAt(25 * rate);
        desk.add("c", 120, 96, Beat::None, false);
        REQUIRE_FALSE(rowOf(desk, "c").transition.has_value());
        desk.playAt(30 * rate);
        const auto revision = desk.bus.revision();
        desk.learn({"c"});
        CHECK(desk.bus.revision() == revision);
        REQUIRE(rowOf(desk, "c").transition == room::ShownTransition{Crossfade, 6, 3});
        const auto editor = open(desk, "a", "c");
        REQUIRE(textOf(desk.room->applyTransition(editor.id, Cut, 0)) == "accepted");
        CHECK(changeInto(desk, "c") == std::optional(Record{Cut, 0}));
    }
    SECTION("The analysis ends too late for the automatic 16-beat change, but in time for a shorter choice")
    {
        desk.playAt(25 * rate);
        desk.add("c", 122, 96, Beat::Steady, false);
        REQUIRE_FALSE(rowOf(desk, "c").transition.has_value());
        // 7 s left: 16 beats (8 s) would start at 40 s (< 43 s editable), so arrange() keeps the 3 s crossfade,
        // while 8 beats (4 s, starting at 44 s) and Cut still fit.
        desk.playAt(41 * rate);
        const auto revision = desk.bus.revision();
        desk.learn({"c"});
        CHECK(desk.bus.revision() == revision);
        REQUIRE(rowOf(desk, "c").transition == room::ShownTransition{Crossfade, 6, 3});
        const auto editor = open(desk, "a", "c");
        // It does not start with the 16 beats, which no longer fit.
        CHECK(editor.transition.type == BassSwap);
        CHECK(editor.transition.beats == 8);
        refuse(desk, tooLateForLonger, editor, BassSwap, 16);
        REQUIRE(textOf(desk.room->applyTransition(editor.id, Crossfade, 8)) == "accepted");
        CHECK(changeInto(desk, "c") == std::optional(Record{Crossfade, 8}));
    }
}

// #472: reordering in the last 30 s never refuses a possible choice, preserves choices on unchanged pairs, and keeps
// playback and next song stable (#431).
TEST_CASE("Reordering in the last 30 s allows any fitting transition and keeps existing choices", "[editor]")
{
    Desk desk(true);
    // 48 s at 120 BPM.
    desk.add("a", 120, 96);
    // Before the first Play, the automatic order could put another song before "a".
    desk.playAt(rate);
    desk.add("b", 124, 96);
    desk.add("c", 122, 96);
    desk.add("d", 121, 96);
    // Keep a user choice on (b, d) after putting d right after b.
    REQUIRE_FALSE(desk.room->move(desk.entry("b").id, desk.entry("a").id));
    REQUIRE_FALSE(desk.room->move(desk.entry("d").id, desk.entry("b").id));
    desk.turns();
    REQUIRE(desk.order() == "a b d c");
    const auto bdEditor = open(desk, "b", "d");
    REQUIRE(textOf(desk.room->applyTransition(bdEditor.id, Crossfade, 8)) == "accepted");
    const auto savedChoice = desk.entry("d").chosenTransition;
    REQUIRE(savedChoice);

    SECTION("With 23 s left, moving c to first keeps its transition editable and preserves (b, d)")
    {
        desk.playAt(25 * rate);
        REQUIRE_FALSE(desk.room->move(desk.entry("c").id, desk.entry("a").id));
        desk.turns();
        REQUIRE(desk.order() == "a c b d");
        REQUIRE(rowOf(desk, "c").transition.has_value());
        const auto editor = open(desk, "a", "c");
        REQUIRE(textOf(desk.room->applyTransition(editor.id, Crossfade, 8)) == "accepted");
        CHECK(changeInto(desk, "c") == std::optional(Record{Crossfade, 8}));
        CHECK(changeInto(desk, "d") == std::optional(Record{Crossfade, 8}));
        CHECK(desk.entry("d").chosenTransition == savedChoice);
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 25 * rate);
        CHECK(desk.songs()[0].start == 0);
    }
    SECTION("With 7 s left, moving c to first still accepts a fitting 8-beat transition")
    {
        // Make (a, b) a Cut so "b" is not settled yet at 41 s (cut starts at 48 s > 43 s editable).
        const auto abEditor = open(desk, "a", "b");
        REQUIRE(textOf(desk.room->applyTransition(abEditor.id, Cut, 0)) == "accepted");
        desk.playAt(41 * rate);
        REQUIRE_FALSE(desk.room->move(desk.entry("c").id, desk.entry("a").id));
        desk.turns();
        REQUIRE(desk.order() == "a c b d");
        REQUIRE(rowOf(desk, "c").transition.has_value());
        const auto editor = open(desk, "a", "c");
        REQUIRE(textOf(desk.room->applyTransition(editor.id, Crossfade, 8)) == "accepted");
        CHECK(changeInto(desk, "c") == std::optional(Record{Crossfade, 8}));
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 41 * rate);
    }
}

// #472
TEST_CASE("The place of the transition says why there is none, and only while there is none", "[editor]")
{
    constexpr auto tooLate = "Não vai dar tempo de mudar a transição.";
    Desk desk;
    desk.add("a", 120, 96);
    desk.playAt(25 * rate);
    desk.add("c", 122, 96, Beat::Steady, false);
    // Still preparing: nothing is known about how it ends.
    CHECK_FALSE(rowOf(desk, "c").transition);
    CHECK_FALSE(rowOf(desk, "c").transitionBlocked);

    SECTION("The analysis ends in time")
    {
        desk.learn({"c"});
        CHECK(rowOf(desk, "c").transition);
        CHECK_FALSE(rowOf(desk, "c").transitionBlocked);
    }
    SECTION("The change is about to start")
    {
        // The change of 3 s starts at 45.4 s, and nothing changes in the 2 s before it.
        desk.playAt(43 * rate);
        CHECK_FALSE(rowOf(desk, "c").transitionBlocked);
        desk.playAt(44 * rate);
        CHECK_FALSE(rowOf(desk, "c").transition);
        CHECK(rowOf(desk, "c").transitionBlocked == std::optional<std::string>(tooLate));
        const auto mix = desk.mix();
        desk.learn({"c"});
        CHECK(desk.mix() == mix);
        CHECK(rowOf(desk, "c").transitionBlocked == std::optional<std::string>(tooLate));
    }
    SECTION("The analysis fails")
    {
        desk.tunes.at("c").failed = true;
        desk.learn();
        CHECK_FALSE(rowOf(desk, "c").transition);
        CHECK(rowOf(desk, "c").transitionBlocked == std::optional<std::string>("Sem análise, a troca é simples."));
    }
}

// #472
TEST_CASE("A transition that comes with the analysis alone changes nothing in the project or in its history",
          "[editor]")
{
    Desk desk;
    desk.add("a", 120, 96);
    desk.add("b", 120, 96);
    desk.playAt(25 * rate);
    desk.add("c", 120, 96, Beat::None, false);
    REQUIRE_FALSE(desk.room->move(desk.entry("c").id, desk.entry("a").id));
    desk.turns();
    REQUIRE(desk.order() == "a c b");
    REQUIRE_FALSE(rowOf(desk, "c").transition);
    const bool undone = GENERATE(false, true);
    INFO("undone: " << undone);
    if (undone)
    {
        REQUIRE(desk.undo());
        desk.turns();
        REQUIRE(desk.order() == "a b c");
    }
    const auto before = desk.bus.snapshot();
    const auto revision = desk.bus.revision();
    desk.learn({"c"});
    CHECK(rowOf(desk, "c").transition == room::ShownTransition{Crossfade, 6, 3});
    CHECK(desk.bus.revision() == revision);
    CHECK(desk.bus.snapshot() == before);

    // Applying what already plays is no edit either.
    const auto editor = open(desk, undone ? "b" : "a", "c");
    CHECK(editor.transition == room::ShownTransition{Crossfade, 6, 3});
    CHECK(textOf(desk.room->applyTransition(editor.id, Crossfade, 6)) == "accepted");
    CHECK(desk.bus.revision() == revision);

    if (undone)
        REQUIRE(desk.redo());
    else
        REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.order() == (undone ? "a c b" : "a b c"));
}

// #472: ADR 0009 keeps the mix as it was saved.
TEST_CASE("A mix saved before its analysis ended opens unchanged, and its transition can still be chosen", "[editor]")
{
    Desk desk;
    desk.add("a", 120, 96);
    desk.add("b", 124, 96, Beat::Steady, false);
    REQUIRE_FALSE(changeInto(desk, "b"));
    desk.openRoom();
    desk.turns();
    CHECK_FALSE(rowOf(desk, "b").transition);
    CHECK_FALSE(rowOf(desk, "b").transitionBlocked);

    const auto saved = desk.bus.snapshot();
    const auto revision = desk.bus.revision();
    desk.learn({"b"});
    CHECK(desk.bus.revision() == revision);
    CHECK(desk.bus.snapshot() == saved);
    CHECK(rowOf(desk, "b").transition == room::ShownTransition{Crossfade, 6, 3});

    // Also the one that the app would have chosen, because it is not what plays.
    const auto type = GENERATE(BassSwap, Crossfade);
    const auto editor = open(desk, "a", "b");
    REQUIRE(textOf(desk.room->applyTransition(editor.id, type, 16)) == "accepted");
    CHECK(changeInto(desk, "b") == std::optional(Record{type, 16}));
    REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.bus.snapshot() == saved);
}

// #571: the window offered by the editor must match the passage the Sala actually mounts after saving,
// including songs of different speeds, and the short 3 s crossfade without a beat grid must omit `bars`.
TEST_CASE("Editor waveform windows match the mounted mix for 16 and 32 beats and omit bars without a grid", "[editor]")
{
    SECTION("Aligned pair with different tempos: 16 -> 32 -> cancel, save, undo, redo")
    {
        Desk desk;
        desk.add("a", 120, 128);
        desk.add("b", 124, 128);
        desk.turns();

        const auto findDuration = [](const room::TransitionEditor &editor, TransitionType type, double beats) {
            const auto &durations = editor.choices.at(type).durations;
            const auto found =
                std::ranges::find_if(durations, [&](const auto &d) { return std::abs(d.beats - beats) < 0.001; });
            REQUIRE(found != durations.end());
            return *found;
        };

        const auto editor = open(desk, "a", "b");
        REQUIRE(editor.waveforms);
        CHECK(editor.waveforms->sampleRate == rate);
        CHECK(editor.waveforms->outgoing.mediaId == desk.entry("a").mediaId);
        CHECK(editor.waveforms->incoming.mediaId == desk.entry("b").mediaId);
        CHECK(editor.waveforms->outgoing.maxSample > editor.waveforms->outgoing.minSample);
        CHECK(editor.waveforms->incoming.maxSample > editor.waveforms->incoming.minSample);

        const auto d16 = findDuration(editor, BassSwap, 16);
        const auto d32 = findDuration(editor, BassSwap, 32);
        REQUIRE(d16.window);
        REQUIRE(d32.window);
        CHECK(d16.window->bars == std::optional<int>(4));
        CHECK(d32.window->bars == std::optional<int>(8));
        CHECK(d32.window->outgoingStartSample < d16.window->outgoingStartSample);
        CHECK(d32.window->durationSeconds > d16.window->durationSeconds);

        // Closing without saving keeps 16 beats.
        desk.room->cancelTransition();
        CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 16}));

        // Check both 16 and 32 against the actual mounted timeline.
        for (const auto &duration : {d16, d32})
        {
            const auto w = *duration.window;
            const auto opened = open(desk, "a", "b");
            REQUIRE(textOf(desk.room->applyTransition(opened.id, BassSwap, duration.beats)) == "accepted");
            desk.turns();
            const auto mix = room::readTimeline(desk.bus.snapshot());
            REQUIRE(mix.songs.size() == 2);
            const auto &out = mix.songs[0], &in = mix.songs[1];

            const auto mountedOutEnd = out.clip.sourceOffsetSamples + out.clip.lengthSamples;
            const auto mountedOutStart =
                out.clip.sourceOffsetSamples + std::llround(double(in.start - out.start) * out.clip.speed);
            const auto mountedInStart = in.clip.sourceOffsetSamples;
            const auto mountedInEnd =
                in.clip.sourceOffsetSamples + std::llround(double(out.end - in.start) * in.clip.speed);
            const auto mountedSeconds = double(out.end - in.start) / mix.sampleRate;

            CHECK(std::abs(w.outgoingEndSample - mountedOutEnd) <= 2);
            CHECK(std::abs(w.outgoingStartSample - mountedOutStart) <= 2);
            CHECK(std::abs(w.outgoingSpeed - out.clip.speed) < 1e-6);
            CHECK(std::abs(w.incomingStartSample - mountedInStart) <= 2);
            CHECK(std::abs(w.incomingEndSample - mountedInEnd) <= 2);
            CHECK(std::abs(w.incomingSpeed - in.clip.speed) < 1e-6);
            CHECK(std::abs(w.durationSeconds - mountedSeconds) < 0.002);
        }

        // Undo / redo: after applying 32 over 16, undo gives 16 and redo gives 32.
        CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 32}));
        REQUIRE(desk.undo());
        desk.turns();
        CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 16}));
        REQUIRE(desk.redo());
        desk.turns();
        CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 32}));
    }

    SECTION("Short crossfade without beat grid omits bars")
    {
        Desk desk;
        desk.add("a", 120, 96);
        desk.add("b", 120, 96, Beat::None);
        desk.turns();
        const auto editor = open(desk, "a", "b");
        REQUIRE(editor.waveforms);
        const auto &durations = editor.choices.at(Crossfade).durations;
        REQUIRE(durations.size() == 1);
        REQUIRE(durations[0].window);
        CHECK_FALSE(durations[0].window->bars.has_value());
        CHECK(std::abs(durations[0].window->durationSeconds - 3.0) < 0.01);
        CHECK(durations[0].window->outgoingEndSample > durations[0].window->outgoingStartSample);
        CHECK(durations[0].window->incomingEndSample > durations[0].window->incomingStartSample);
    }
}
} // namespace
