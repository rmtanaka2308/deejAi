// Acceptance tests for the transition suggestion inside the open editor (RF-39, ADR 0013, #29 T6): what the engine
// suggests, accepting it in one undo step, dismissing it, turning suggestions off, refusing stale ids and keeping it
// apart from the next-song suggestion.
#include "ChoiceDesk.h"
#include "QueueEdits.h"
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;
using enum TransitionType;
using Error = std::optional<CommandError>;

constexpr auto noLongerHolds = "Esta sugestão não vale mais.";

std::string textOf(const Error &error)
{
    return error ? error->message : "accepted";
}

room::TransitionEditor open(Desk &desk, const std::string &to)
{
    REQUIRE(textOf(desk.room->editTransition(desk.entry(to).id)) == "accepted");
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);
    return *editor;
}

room::QueuedSong rowOf(const Desk &desk, const std::string &name)
{
    const auto queue = desk.room->state().queue;
    const auto row = std::ranges::find(queue, name, [](const auto &queued) { return queued.song.name; });
    REQUIRE(row != queue.end());
    return *row;
}

void refuseSuggestion(Desk &desk, const Id &suggestionId)
{
    const auto revision = desk.bus.revision();
    const auto before = desk.bus.snapshot();
    CHECK(textOf(desk.room->acceptSuggestion(suggestionId)) == noLongerHolds);
    CHECK(desk.bus.revision() == revision);
    CHECK(desk.bus.snapshot() == before);
}

TEST_CASE("The editor suggests what the app would choose when it differs from what plays, and nothing when it is the "
          "same",
          "[editorSuggestion]")
{
    struct Case
    {
        const char *what;
        double toBpm;
        Beat beat;
        TransitionType best;
        double bestBeats;
        const char *reason;
    };
    const auto pair = GENERATE(values<Case>({
        {"on the beat", 132, Beat::Steady, BassSwap, 16,
         "Os ritmos combinam. Só os sons mais baixos mudam de uma vez."},
        {"distant speeds", 96, Beat::Steady, Fade, 4,
         "As velocidades são distantes. A atual some enquanto a próxima vem subindo."},
        {"no beat", 128, Beat::None, Crossfade, 6.4,
         "Não dá para alinhar as batidas, e uma troca curta disfarça isso."},
    }));
    INFO(pair.what);

    // No chat, no AI agent, and no automatic order.
    Desk desk;
    desk.add("a", 128);
    desk.add("b", pair.toBpm, 96, pair.beat);
    const auto revision = desk.bus.revision();

    // When the automatic transition is already what plays, nothing is suggested.
    const auto automaticEditor = open(desk, "b");
    CHECK_FALSE(automaticEditor.suggestion);
    desk.room->cancelTransition();

    // Choosing the exact same transition as the app would choose still shows no suggestion.
    const auto &bestChoice = automaticEditor.choices.at(pair.best);
    REQUIRE(bestChoice.usual);
    desk.choose("b", pair.best, *bestChoice.usual);
    desk.turns();
    CHECK_FALSE(open(desk, "b").suggestion);
    desk.room->cancelTransition();

    // Once the person chose something else (e.g., Cut), the editor suggests what the app would choose.
    desk.choose("b", Cut, 0);
    desk.turns();
    const auto before = desk.bus.revision();
    const auto editor = open(desk, "b");
    REQUIRE(editor.suggestion);
    const auto first = *editor.suggestion;
    CHECK(first.id.size() == generateId().size());
    CHECK(first.id != editor.id);
    CHECK(first.id != editor.song);
    CHECK(first.transition.type == pair.best);
    CHECK(std::abs(first.transition.beats - pair.bestBeats) < 0.01);
    CHECK(first.reason == pair.reason);

    // The beats are exact (one of the offered durations), and the suggestion keeps the same id while nothing changes.
    const auto &offered = editor.choices.at(pair.best).durations;
    const auto match =
        std::ranges::find(offered, first.transition.beats, &room::TransitionEditor::Choice::Duration::beats);
    REQUIRE(match != offered.end());
    CHECK(first.transition.seconds == match->seconds);

    desk.turns();
    const auto again = desk.room->state().editor;
    REQUIRE(again);
    CHECK(again->suggestion == first);
    CHECK(desk.bus.revision() == before);
    CHECK(before > revision);
}

TEST_CASE("Accepting the editor suggestion applies type and duration in one undo step, closes the editor, and keeps "
          "the pair together",
          "[editorSuggestion]")
{
    Desk desk(/*automaticOrder=*/true);
    // "a" (120) and "b" (122) match well; "c" (90) and "d" (120) would tempt automatic order to put "d" right after
    // "a" if accepting the suggestion did not keep "a" and "b" together.
    desk.add("a", 120);
    desk.add("c", 90);
    desk.add("b", 122);
    desk.add("d", 120);
    REQUIRE_FALSE(desk.room->move(desk.entry("b").id, desk.entry("a").id));
    desk.choose("b", Cut, 0);
    desk.turns();
    REQUIRE(desk.order().starts_with("a b"));

    const auto beforeQueue = desk.queue();
    const auto beforeMix = desk.songs();
    const auto editor = open(desk, "b");
    REQUIRE(editor.suggestion);
    const auto proposed = *editor.suggestion;
    CHECK(proposed.transition.type == BassSwap);
    CHECK(proposed.transition.beats == 16);

    REQUIRE(textOf(desk.room->acceptSuggestion(proposed.id)) == "accepted");
    // Editor closes immediately and both type and duration enter the project and mix.
    CHECK_FALSE(desk.room->state().editor);
    CHECK(desk.entry("b").chosenTransition ==
          ChosenTransition{proposed.transition.type, proposed.transition.beats, desk.entry("a").id});
    CHECK(changeInto(desk, "b") == std::optional(Record{proposed.transition.type, proposed.transition.beats}));
    CHECK(rowOf(desk, "b").transition == proposed.transition);

    // Automatic order runs and keeps "a" and "b" together, as with any chosen transition (ADR 0013).
    desk.turns();
    CHECK(desk.order().starts_with("a b"));
    const auto appliedQueue = desk.queue();
    const auto appliedMix = desk.songs();

    // One undo reverts both the choice and the mix; redo brings them back.
    REQUIRE(desk.undo());
    desk.turns();
    CHECK(desk.queue() == beforeQueue);
    CHECK(desk.songs() == beforeMix);

    REQUIRE(desk.redo());
    desk.turns();
    CHECK(desk.queue() == appliedQueue);
    CHECK(desk.songs() == appliedMix);
}

TEST_CASE("Dismissing hides the suggestion of that pair, and turning suggestions off hides it until the app restarts",
          "[editorSuggestion]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 122);
    desk.choose("b", Cut, 0);
    desk.choose("c", Cut, 0);
    desk.turns();

    const auto first = open(desk, "b");
    REQUIRE(first.suggestion);
    const auto firstId = first.suggestion->id;
    const auto revision = desk.bus.revision();

    // Dismissing an unrelated id does nothing.
    desk.room->dismissSuggestion(generateId());
    CHECK(desk.room->state().editor->suggestion == first.suggestion);

    // Dismissing hides the suggestion of this editor without closing it or editing the project.
    desk.room->dismissSuggestion(firstId);
    REQUIRE(desk.room->state().editor);
    CHECK_FALSE(desk.room->state().editor->suggestion);
    CHECK(desk.bus.revision() == revision);
    refuseSuggestion(desk, firstId);

    // It does not come back when the editor of the same pair opens again (#457). Another pair still has its own.
    desk.room->cancelTransition();
    CHECK_FALSE(open(desk, "b").suggestion);
    desk.room->cancelTransition();
    const auto other = open(desk, "c");
    REQUIRE(other.suggestion);
    CHECK(other.suggestion->id != firstId);

    // Turning suggestions off hides it in the open editor and in any editor opened afterwards.
    const auto secondId = other.suggestion->id;
    desk.room->setSuggestions(false);
    CHECK_FALSE(desk.room->state().suggestionsOn);
    REQUIRE(desk.room->state().editor);
    CHECK_FALSE(desk.room->state().editor->suggestion);
    refuseSuggestion(desk, secondId);

    desk.room->cancelTransition();
    CHECK_FALSE(open(desk, "c").suggestion);

    // Turning suggestions back on brings it back, but not the dismissed one.
    desk.room->setSuggestions(true);
    CHECK(desk.room->state().suggestionsOn);
    REQUIRE(desk.room->state().editor);
    CHECK(desk.room->state().editor->suggestion);
    desk.room->cancelTransition();
    CHECK_FALSE(open(desk, "b").suggestion);

    // Turning off only lasts until the app restarts (new Room).
    desk.room->setSuggestions(false);
    desk.openRoom();
    desk.turns();
    CHECK(desk.room->state().suggestionsOn);
    CHECK(open(desk, "b").suggestion);
}

TEST_CASE("A stale editor suggestion is refused, and it follows what still fits as the music plays",
          "[editorSuggestion]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.choose("b", Cut, 0);
    desk.turns();
    desk.playAt(5 * rate);

    SECTION("After the editor closes")
    {
        const auto editor = open(desk, "b");
        REQUIRE(editor.suggestion);
        const auto staleId = editor.suggestion->id;
        desk.room->cancelTransition();
        refuseSuggestion(desk, staleId);
    }
    SECTION("As playback advances and the usual duration no longer fits")
    {
        const auto initial = open(desk, "b");
        REQUIRE(initial.suggestion);
        REQUIRE(initial.suggestion->transition.type == BassSwap);
        REQUIRE(initial.suggestion->transition.beats == 16);
        const auto oldId = initial.suggestion->id;

        // "a" ends at 48 s: 16 beats starts at 40 s, 8 beats starts at 44 s. At 39 s, 16 beats is too late
        // (within kLate) and only 8 beats still fits.
        desk.playAt(39 * rate);
        const auto updated = desk.room->state().editor;
        REQUIRE(updated);
        REQUIRE(updated->suggestion);
        CHECK(updated->suggestion->transition.type == BassSwap);
        CHECK(updated->suggestion->transition.beats == 8);
        CHECK(updated->suggestion->id != oldId);

        // The old 16-beat suggestion is refused; the new 8-beat one is accepted.
        refuseSuggestion(desk, oldId);
        REQUIRE(textOf(desk.room->acceptSuggestion(updated->suggestion->id)) == "accepted");
        CHECK_FALSE(desk.room->state().editor);
        CHECK(changeInto(desk, "b") == std::optional(Record{BassSwap, 8}));
    }
    SECTION("Right before the change starts, the suggestion disappears and is refused")
    {
        const auto editor = open(desk, "b");
        REQUIRE(editor.suggestion);
        const auto staleId = editor.suggestion->id;
        const auto songs = desk.songs();
        desk.playAt(songs[1].start - rate);
        REQUIRE(rowOf(desk, "b").blocked == std::optional<std::string>(room::kChangeIsNear));
        REQUIRE(desk.room->state().editor);
        CHECK_FALSE(desk.room->state().editor->suggestion);
        refuseSuggestion(desk, staleId);
    }
}

TEST_CASE("Queue and editor suggestions are independent and separated by id", "[editorSuggestion]")
{
    Desk desk;
    // "a" (120, 256 beats) plays, "far" (90) is next, "near" (120) is after it -> queue suggests "near".
    // Choosing a transition on a later pair ("slow" -> "alike") does not pin "far" or "near", so both suggestions
    // coexist.
    desk.add("a", 120, 256);
    desk.add("far", 90);
    desk.add("near", 120);
    desk.add("slow", 90);
    desk.add("alike", 120);
    desk.choose("alike", Cut, 0);
    desk.turns();
    desk.playAt(5 * rate);

    const auto queueSuggestion = desk.room->state().suggestion;
    REQUIRE(queueSuggestion);
    REQUIRE(queueSuggestion->song.name == "near");

    const auto editor = open(desk, "alike");
    REQUIRE(editor.suggestion);
    CHECK(editor.suggestion->id != queueSuggestion->id);
    CHECK(editor.suggestion->transition.type == Fade);

    SECTION("Dismissing the editor suggestion leaves the queue suggestion intact")
    {
        desk.room->dismissSuggestion(editor.suggestion->id);
        CHECK_FALSE(desk.room->state().editor->suggestion);
        CHECK(desk.room->state().suggestion == queueSuggestion);
    }
    SECTION("Accepting the editor suggestion changes the transition into \"alike\" without moving \"near\"")
    {
        REQUIRE(textOf(desk.room->acceptSuggestion(editor.suggestion->id)) == "accepted");
        CHECK(desk.order() == "a far near slow alike");
        CHECK(changeInto(desk, "alike") == std::optional(Record{Fade, 4}));
    }
}

// Opens the editor of this pair, checks what it suggests, and dismisses it.
void dismissIn(Desk &desk, const std::string &to, Record proposed)
{
    const auto editor = open(desk, to);
    REQUIRE(editor.suggestion);
    REQUIRE(editor.suggestion->transition.type == proposed.type);
    REQUIRE(editor.suggestion->transition.beats == proposed.beats);
    desk.room->dismissSuggestion(editor.suggestion->id);
    desk.room->cancelTransition();
}

TEST_CASE("A dismissed type and duration do not come back for the same pair, but another proposal does",
          "[editorSuggestion]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.add("c", 122);
    desk.choose("b", Cut, 0);
    desk.choose("c", Cut, 0);
    desk.turns();
    desk.playAt(5 * rate);
    const auto before = desk.bus.snapshot();
    const auto revision = desk.bus.revision();

    dismissIn(desk, "b", {BassSwap, 16});
    // The same type and duration for another pair is another suggestion.
    dismissIn(desk, "c", {BassSwap, 16});
    CHECK_FALSE(open(desk, "b").suggestion);
    desk.room->cancelTransition();
    CHECK_FALSE(open(desk, "c").suggestion);
    desk.room->cancelTransition();

    // Here 16 beats no longer fit, and the app proposes 8.
    desk.playAt(39 * rate);
    dismissIn(desk, "b", {BassSwap, 8});
    CHECK_FALSE(open(desk, "b").suggestion);
    desk.room->cancelTransition();
    // Both stay dismissed.
    desk.playAt(5 * rate);
    CHECK_FALSE(open(desk, "b").suggestion);

    CHECK(desk.bus.revision() == revision);
    CHECK(desk.bus.snapshot() == before);
}

TEST_CASE("Undoing an accepted editor suggestion dismisses it for that pair", "[editorSuggestion]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.choose("b", Cut, 0);
    desk.turns();
    const auto editor = open(desk, "b");
    REQUIRE(editor.suggestion);
    REQUIRE(textOf(desk.room->acceptSuggestion(editor.suggestion->id)) == "accepted");
    desk.turns();
    REQUIRE(desk.undo());
    desk.turns();
    REQUIRE(desk.entry("b").chosenTransition == ChosenTransition{Cut, 0, desk.entry("a").id});
    CHECK_FALSE(open(desk, "b").suggestion);
}

TEST_CASE("A song that leaves the queue and is added again keeps what was dismissed for the pair", "[editorSuggestion]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.choose("b", Cut, 0);
    desk.turns();
    dismissIn(desk, "b", {BassSwap, 16});

    const auto old = desk.entry("b").id;
    REQUIRE(textOf(desk.room->remove(old)) == "accepted");
    // The same file gets another media and another entry.
    desk.add("b", 124);
    REQUIRE(desk.entry("b").id != old);
    desk.choose("b", Cut, 0);
    desk.turns();
    CHECK_FALSE(open(desk, "b").suggestion);
}

TEST_CASE("Nothing is suggested when the transition was not chosen, even if the app fell back to a short crossfade",
          "[editorSuggestion]")
{
    Desk desk;
    // The stretched file is not ready yet; 2.3 s before the planned transition, the mix falls back to the 3 s
    // crossfade even though "a" and "b" fit a BassSwap. Because nobody chose a transition for this pair, the editor
    // shows no suggestion.
    desk.filesArrive = false;
    desk.add("a", 120);
    desk.add("b", 124);
    const auto planned = desk.songs();
    REQUIRE_FALSE(desk.entry("b").chosenTransition);
    desk.playAt(planned[1].start - 23 * rate / 10);
    const auto playing = changeInto(desk, "b");
    REQUIRE(playing);
    REQUIRE(playing->type == Crossfade);

    const auto editor = open(desk, "b");
    CHECK_FALSE(editor.suggestion);
}
} // namespace
