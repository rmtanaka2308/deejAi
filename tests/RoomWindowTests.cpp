// Acceptance tests for keeping only N read songs ahead in the mix (RF-30, RNF-13, #273, PR A): separating "read" from
// "in the mix" with a configurable limit on Room, still off in the app.
#include "ChoiceDesk.h"
#include "DraftSession.h"
#include "Loudness.h"
#include "PlaybackSession.h"
#include "ProjectSession.h"
#include "QueueEdits.h"
#include "TestDevice.h"
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <juce_audio_formats/juce_audio_formats.h>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;

std::string mixedNames(const Desk &desk)
{
    std::string line;
    for (const auto &song : desk.songs())
        line += (line.empty() ? "" : " ") + song.name;
    return line;
}

const room::QueuedSong &queuedById(const room::State &state, const Id &id)
{
    const auto found = std::ranges::find_if(state.queue, [&](const auto &item) { return item.song.id == id; });
    REQUIRE(found != state.queue.end());
    return *found;
}

TEST_CASE(
    "Only 10 read songs ahead are mixed; read songs outside the window are ready, clickable, and enter as changes "
    "finish",
    "[window]")
{
    Desk desk(false, 10);
    for (int i = 1; i <= 14; ++i)
        desk.add("s" + std::to_string(i), 120, 96, Beat::Steady, true, 2 * rate / 5, "Artist " + std::to_string(i));

    REQUIRE(desk.queue().size() == 14);
    // Current song (s1) plus 10 ahead (s2..s11).
    REQUIRE(desk.songs().size() == 11);
    REQUIRE(mixedNames(desk) == "s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11");

    // s12..s14 stay in the queue with their media linked, without a clip, and show as ready with metadata.
    const auto state = desk.room->state();
    REQUIRE(state.queue.size() == 13);
    for (int i = 12; i <= 14; ++i)
    {
        const auto name = "s" + std::to_string(i);
        const auto entry = desk.entry(name);
        REQUIRE(entry.mediaId.has_value());
        REQUIRE_FALSE(entry.clipId.has_value());

        const auto &queued = queuedById(state, entry.id);
        CHECK(queued.ready);
        CHECK_FALSE(queued.reading);
        CHECK(queued.song.name == name);
        CHECK(queued.song.artist == "Artist " + std::to_string(i));
        REQUIRE(queued.song.seconds.has_value());
        CHECK(*queued.song.seconds == Catch::Approx(double(desk.tunes.at(name).analysis->durationSamples) / rate));
        CHECK_FALSE(queued.playBlocked.has_value());
    }

    // Play s1 into the transition with s2: while the transition is still going, s12 has not entered yet.
    const auto s1 = desk.songs()[0];
    const auto s2 = desk.songs()[1];
    desk.playAt(s2.start + (s1.end - s2.start) / 2);
    CHECK(desk.songs().size() == 11);

    // Once the transition from s1 to s2 finishes, s12 enters the mix and s1 (already played) is never unmounted.
    desk.playAt(s1.end + rate / 2);
    REQUIRE(desk.songs().size() == 12);
    REQUIRE(mixedNames(desk) == "s1 s2 s3 s4 s5 s6 s7 s8 s9 s10 s11 s12");

    // Clicking a read song outside the window (s14) cuts to it immediately and mounts it.
    const auto s14Id = desk.entry("s14").id;
    REQUIRE_FALSE(desk.room->playSong(s14Id, room::SongChange::Cut));
    desk.turns();
    const auto afterCut = desk.room->state();
    REQUIRE(afterCut.playback.has_value());
    CHECK(afterCut.playback->song.id == s14Id);
    CHECK(desk.entry("s14").clipId.has_value());

    // At the end of the mounted mix, if there is still a read song waiting to be mounted, the Sala waits instead of
    // stopping, and plays once it mounts.
    Desk shortWindow(false, 0);
    shortWindow.add("a", 120);
    shortWindow.add("b", 120);
    REQUIRE(shortWindow.songs().size() == 1);
    REQUIRE_FALSE(shortWindow.room->play());
    shortWindow.clock.now.sample = shortWindow.songs().back().end;
    shortWindow.room->update();
    REQUIRE(shortWindow.room->state().playback.has_value());
    CHECK(shortWindow.room->state().playback->state == Transport::State::playing);
    shortWindow.turns();
    CHECK(shortWindow.songs().size() == 2);
    CHECK(shortWindow.clock.now.state == Transport::State::playing);

    // With the limit off (default in the app), everything is still mixed as before.
    Desk unlimited;
    for (int i = 1; i <= 14; ++i)
        unlimited.add("u" + std::to_string(i), 120);
    CHECK(unlimited.songs().size() == 14);

    // Reopening a saved mix that had an unread entry (no mediaId) removes the lost entry and shows a notice, even
    // with the limit off and without touching anything.
    Desk reopened;
    reopened.add("a", 120);
    const auto lostId = generateId();
    REQUIRE(reopened.bus.execute(AddToQueueCommand{lostId, "missing.wav"}).ok);
    reopened.openRoom();
    reopened.turns();
    CHECK(reopened.order() == "a");
    const auto notices = reopened.room->state().notices;
    CHECK(std::ranges::any_of(notices, [](const room::Notice &notice) {
        return notice.tone == room::Notice::Tone::Error && notice.text.find("missing.wav") != std::string::npos;
    }));

    // playSong() refuses cleanly instead of indexing an empty mix when follow() cannot run yet (e.g. active drag).
    Desk emptyMix;
    const auto mediaId = generateId(), songId = generateId();
    REQUIRE(emptyMix.bus.beginTransaction("Drag").ok);
    REQUIRE(emptyMix.bus.execute(ImportMediaCommand{mediaId, "media/a.wav", {}, 96 * rate / 2, "a"}).ok);
    REQUIRE(emptyMix.bus.execute(AddToQueueCommand{songId, "a.wav"}).ok);
    REQUIRE(emptyMix.bus.execute(LinkQueueEntryCommand{songId, mediaId}).ok);
    REQUIRE(emptyMix.songs().empty());
    CHECK(emptyMix.room->playSong(songId, room::SongChange::Cut).has_value());
    REQUIRE(emptyMix.bus.commitTransaction().ok);
}

TEST_CASE("Unmounting happens only when order changes, keeps the song in the queue, preserves ids, volume and curves, "
          "never unmounts played songs, and works with undo and redo",
          "[windowUnmount]")
{
    Desk desk(false, 3);
    for (const auto *name : {"a", "b", "c", "d", "e", "f"})
        desk.add(name, 120);

    REQUIRE(mixedNames(desk) == "a b c d");

    // Advance past the change from a to b so e enters the mix and a has already played.
    const auto aEnd = desk.songs()[0].end;
    desk.playAt(aEnd + rate / 2);
    REQUIRE(mixedNames(desk) == "a b c d e");

    // Going back to an earlier song or reopening the project does not unmount e.
    REQUIRE_FALSE(desk.room->previous());
    desk.turns();
    CHECK(mixedNames(desk) == "a b c d e");

    desk.openRoom();
    desk.turns();
    CHECK(mixedNames(desk) == "a b c d e");

    // Advance to b again and give e a distinct volume and volume curve before it leaves the window.
    desk.playAt(aEnd + rate / 2);
    REQUIRE(mixedNames(desk) == "a b c d e");
    const auto eBefore = desk.songs().back();
    REQUIRE(eBefore.name == "e");
    const std::vector<AutomationPoint> curve{{eBefore.clip.startBeat + 2.0, -3.5},
                                             {eBefore.clip.startBeat + 6.0, -1.0}};
    REQUIRE(desk.bus
                .executeGroup("Customize e", {SetVolumeCommand{eBefore.trackId, -4.5},
                                              AddAutomationPointsCommand{eBefore.trackId, "volumeDb", curve}})
                .ok);
    desk.turns();

    // Reorder: move f (outside the window) right after b. Now f mounts, e unmounts, a (already played) stays mounted.
    const auto bId = desk.entry("b").id;
    const auto eId = desk.entry("e").id;
    const auto fId = desk.entry("f").id;
    REQUIRE_FALSE(desk.room->move(fId, bId));
    desk.turns();

    REQUIRE(desk.order() == "a b f c d e");
    REQUIRE(mixedNames(desk) == "a b f c d");
    const auto eEntry = desk.entry("e");
    CHECK(eEntry.mediaId.has_value());
    CHECK_FALSE(eEntry.clipId.has_value());
    CHECK(queuedById(desk.room->state(), eId).ready);
    // Played song a was not unmounted.
    CHECK(desk.entry("a").clipId.has_value());

    // Undo brings e back into the window (and unmounts f), preserving e's ids, volume and curve.
    REQUIRE(desk.undo());
    desk.turns();
    REQUIRE(desk.order() == "a b c d e f");
    REQUIRE(mixedNames(desk) == "a b c d e");
    const auto eBack = desk.songs().back();
    REQUIRE(eBack.entryId == eId);
    CHECK(eBack.trackId == eBefore.trackId);
    CHECK(eBack.clip.id == eBefore.clip.id);
    CHECK(eBack.volumeDb == Catch::Approx(-4.5));
    CHECK(eBack.volume.size() == curve.size());
    for (std::size_t i = 0; i < std::min(eBack.volume.size(), curve.size()); ++i)
        CHECK(eBack.volume[i].value == Catch::Approx(curve[i].value));

    // Redo moves f back in and unmounts e again.
    REQUIRE(desk.redo());
    desk.turns();
    CHECK(desk.order() == "a b f c d e");
    CHECK(mixedNames(desk) == "a b f c d");
    CHECK_FALSE(desk.entry("e").clipId.has_value());
}

TEST_CASE("Auto order, shuffle, chosen transition (ADR 0013), requeued song (ADR 0014) and AI request (ADR 0012) work "
          "with a limit of 3",
          "[windowFeatures]")
{
    SECTION("Automatic order brings a matching read song from outside the window and keeps the limit")
    {
        Desk desk(true, 3);
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        desk.holdOrder = true;
        desk.add("far1", 86);
        desk.add("far2", 88);
        desk.add("far3", 90);
        desk.add("match", 121);
        // Before ordering, match is outside the window of 3 ahead.
        REQUIRE(mixedNames(desk) == "a far1 far2 far3");
        REQUIRE_FALSE(desk.entry("match").clipId.has_value());

        desk.holdOrder = false;
        desk.turns();
        // Automatic order pulls match near a, mounts it, and keeps at most 3 songs ahead mounted.
        REQUIRE(desk.order().starts_with("a match "));
        CHECK(desk.songs().size() == 4);
        CHECK(desk.entry("match").clipId.has_value());
    }

    SECTION("Shuffle keeps at most 3 songs ahead mounted")
    {
        Desk desk(true, 3);
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        for (const auto *name : {"b", "c", "d", "e", "f", "g"})
            desk.add(name, 122);
        REQUIRE(desk.songs().size() == 4);

        REQUIRE_FALSE(desk.room->setShuffle(true));
        desk.turns();
        CHECK(desk.queue().size() == 7);
        CHECK(desk.songs().size() == 4);

        REQUIRE_FALSE(desk.room->setShuffle(false));
        desk.turns();
        CHECK(desk.songs().size() == 4);
    }

    SECTION("Chosen transition (ADR 0013) survives unmounting and returning to the window")
    {
        Desk desk(false, 3);
        for (const auto *name : {"a", "b", "c", "d", "e", "f"})
            desk.add(name, 120);
        // Choose a 32-beat BassSwap from c to d while both are inside the window.
        desk.choose("d", BassSwap, 32);
        desk.turns();
        REQUIRE(changeInto(desk, "d") == Record{BassSwap, 32});

        // Push d outside the window by moving e and f ahead of it.
        const auto aId = desk.entry("a").id;
        REQUIRE_FALSE(desk.room->move(desk.entry("e").id, aId));
        REQUIRE_FALSE(desk.room->move(desk.entry("f").id, aId));
        desk.turns();
        REQUIRE_FALSE(desk.entry("d").clipId.has_value());

        // Bring c and d back together inside the window.
        REQUIRE_FALSE(desk.room->move(desk.entry("c").id, aId));
        REQUIRE_FALSE(desk.room->move(desk.entry("d").id, desk.entry("c").id));
        desk.turns();
        CHECK(desk.entry("d").clipId.has_value());
        CHECK(changeInto(desk, "d") == Record{BassSwap, 32});
    }

    SECTION("Requeued song (ADR 0014) enters outside the window as ready and mounts when played")
    {
        Desk desk(false, 3);
        for (const auto *name : {"a", "b", "c", "d", "e"})
            desk.add(name, 120);
        // Advance until a has finished playing and b is playing (c, d, e are the 3 ahead).
        const auto aEnd = desk.songs()[0].end;
        desk.playAt(aEnd + rate / 2);
        REQUIRE(mixedNames(desk) == "a b c d e");

        const auto oldAId = desk.entry("a").id;
        REQUIRE_FALSE(desk.room->requeueSong(oldAId));
        desk.turns();

        const auto queue = desk.queue();
        const auto requeued = std::ranges::find(queue, oldAId, &QueueEntry::replacesEntryId);
        REQUIRE(requeued != queue.end());
        CHECK(requeued->mediaId.has_value());
        CHECK_FALSE(requeued->clipId.has_value());
        CHECK(queuedById(desk.room->state(), requeued->id).ready);
        // Old a stays mounted in the played history.
        CHECK(desk.entry("a").clipId.has_value());

        // Clicking the requeued song cuts to it and mounts it.
        REQUIRE_FALSE(desk.room->playSong(requeued->id, room::SongChange::Cut));
        desk.turns();
        CHECK(desk.room->state().playback->song.id == requeued->id);
        const auto after = desk.queue();
        const auto mounted = std::ranges::find(after, requeued->id, &QueueEntry::id);
        REQUIRE(mounted != after.end());
        CHECK(mounted->clipId.has_value());
    }

    SECTION("AI request (ADR 0012) moves an unmounted read song into the window without false conflicts")
    {
        Desk desk(false, 3);
        for (const auto *name : {"a", "b", "c", "d", "e", "f"})
            desk.add(name, 120);
        desk.playAt(5 * rate);
        REQUIRE(mixedNames(desk) == "a b c d");

        DraftSession drafts{desk.bus,
                            [&](const std::vector<Command> &commands, const ProjectSnapshot &after) {
                                return desk.room->assemble(commands, after);
                            },
                            [&](const std::vector<Command> &commands, const ProjectSnapshot &current) {
                                return room::refit(commands, current, desk.room->held());
                            }};
        const auto draftId = drafts.open("Tocar f depois de a").value();
        auto &draft = *drafts.find(draftId);
        const auto fId = desk.entry("f").id;
        const auto aId = desk.entry("a").id;
        const auto moved = room::moveSong(draft.snapshot().queue, desk.room->held(), fId, aId);
        REQUIRE(std::holds_alternative<std::vector<Command>>(moved));
        for (const auto &cmd : std::get<std::vector<Command>>(moved))
            REQUIRE(draft.execute(cmd).ok);

        // Meanwhile, the Sala advances the window (e mounts) while the AI was thinking — must not cause a conflict.
        desk.playAt(desk.songs()[0].end + rate / 2);
        REQUIRE(mixedNames(desk) == "a b c d e");

        DraftSession::Answer answer;
        drafts.apply(draftId, [&](const auto &given) { answer = given; });
        REQUIRE(answer.outcome == DraftSession::Outcome::Applied);
        desk.turns();
        CHECK(desk.entry("f").clipId.has_value());
        // Still at most 3 ahead of current (b): a (played), b (current), f, c, d.
        CHECK(mixedNames(desk) == "a b f c d");
        CHECK_FALSE(desk.entry("e").clipId.has_value());
    }

    SECTION("Transition editor and set_transition refuse a read song outside the window honestly")
    {
        constexpr auto kExpected =
            "Esta música ainda não entrou na mixagem. Mude a transição quando ela estiver mais perto.";
        Desk desk(false, 3);
        for (const auto *name : {"a", "b", "c", "d", "e"})
            desk.add(name, 120);
        REQUIRE_FALSE(desk.entry("e").clipId.has_value());

        const auto eId = desk.entry("e").id;
        const auto editError = desk.room->editTransition(eId);
        REQUIRE(editError.has_value());
        CHECK(editError->message == kExpected);

        const auto aiResult = desk.room->chooseTransition({}, desk.queue(), eId, BassSwap, 16);
        REQUIRE(aiResult.error.has_value());
        CHECK(aiResult.error->message == kExpected);
    }

    SECTION("Suggestion can propose a read song outside the window without editing the project until accepted")
    {
        Desk desk(false, 3);
        desk.add("a", 120, 160);
        desk.playAt(5 * rate);
        desk.add("far1", 86);
        desk.add("far2", 88);
        desk.add("far3", 90);
        desk.add("match", 121);
        REQUIRE_FALSE(desk.entry("match").clipId.has_value());

        const auto revisionBefore = desk.bus.revision();
        const auto state = desk.room->state();
        REQUIRE(state.suggestion.has_value());
        CHECK(state.suggestion->song.id == desk.entry("match").id);
        CHECK(desk.bus.revision() == revisionBefore);
        CHECK_FALSE(desk.entry("match").clipId.has_value());

        REQUIRE_FALSE(desk.room->acceptSuggestion(state.suggestion->id));
        desk.turns();
        CHECK(desk.entry("match").clipId.has_value());
        CHECK(desk.songs().size() == 4);
    }
}

// Acceptance tests for turning the limit on in the app (#273, PR B): a person with a long queue must not notice it.
// Most of them do the same on a Desk without the limit, which is how the app was before, and compare the two.

// Songs of 48 s, "s1" onwards. All at their own speed: the ones from "s6" to "s8" are too far from the others for a
// change on the beat, so what fits between two songs never depends on the ones before them.
void addSongs(Desk &desk, int from, int to)
{
    for (int i = from; i <= to; ++i)
        desk.add("s" + std::to_string(i), i >= 6 && i <= 8 ? 90 : 120);
}

std::string textOf(const std::optional<CommandError> &error)
{
    return error ? error->message : "accepted";
}
std::string textOf(const std::optional<room::ShownTransition> &shown)
{
    return shown ? std::to_string(int(shown->type)) + ", " + std::to_string(shown->beats) + " beats, " +
                       std::to_string(shown->seconds) + " s"
                 : "none";
}

// The screen without the transitions of the queue, in names, because the ids of two Desks are never the same.
std::string screen(const Desk &desk)
{
    const auto state = desk.room->state();
    std::string text;
    if (const auto &now = state.playback)
        text += "plays " + now->song.name + " from " + std::to_string(now->startSample) + " to " +
                std::to_string(now->endSample) + ", changes at " + std::to_string(now->changeSample) +
                (now->mix ? " into " + now->mix->to.name : "") + "\n";
    for (const auto &song : state.played)
        text += "played " + song.name + "\n";
    for (const auto &row : state.queue)
        text += row.song.name + (row.ready ? " ready" : "") + ", " + std::to_string(row.song.seconds.value_or(-1)) +
                " s, " + row.blocked.value_or("free") + ", " + row.playBlocked.value_or("plays") + "\n";
    const auto &blocked = state.blocked;
    text += "next: " + blocked.next.value_or("free") + "\nundo: " + blocked.undo.value_or("free") +
            "\nredo: " + blocked.redo.value_or("free") + "\n";
    if (state.suggestion)
        text += "suggests " + state.suggestion->song.name + ", " + textOf(state.suggestion->transition) + "\n";
    for (const auto &notice : state.notices)
        text += "notice: " + notice.text + "\n";
    return text;
}
// The button with the transition into each song of the queue. The page shows none for a song without it.
std::string transitions(const Desk &desk)
{
    std::string text;
    for (const auto &row : desk.room->state().queue)
        text += row.song.name + ": " + textOf(row.transition) + "\n";
    return text;
}

bool isMixed(const Desk &desk, const std::string &name)
{
    return desk.entry(name).clipId.has_value();
}
// The playback goes from the end of one change to the end of the next, until the song is in the mix.
void playUntilMixed(Desk &desk, const std::string &name)
{
    for (std::size_t i = 0; !isMixed(desk, name) && i < desk.songs().size(); ++i)
        if (const auto end = desk.songs()[i].end; end > desk.clock.now.sample)
            desk.playAt(end + rate / 2);
    REQUIRE(isMixed(desk, name));
}
// Plays the whole queue in steps of a quarter of a second, as the app looks at it while the sound goes on. Returns the
// names in the order in which they were heard.
std::string listen(Desk &desk)
{
    std::string heard;
    Id last;
    REQUIRE_FALSE(desk.room->play());
    while (true)
    {
        desk.clock.now.sample += rate / 4;
        const auto songs = desk.songs();
        const bool isOver = desk.clock.now.sample >= songs.back().end;
        INFO("at " << desk.clock.now.sample << " after " << heard);
        if (isOver)
        {
            // Nothing may be left when the sound ends.
            REQUIRE(songs.size() == desk.queue().size());
            return heard;
        }
        desk.room->update();
        // It never waited for a song, not even for one update.
        REQUIRE(desk.clock.now.state == Transport::State::playing);
        REQUIRE(desk.room->state().notices.empty());
        const auto mix = desk.songs();
        for (std::size_t i = 1; i < mix.size(); ++i)
            REQUIRE(mix[i].start <= mix[i - 1].end);
        const auto current = std::ranges::find_if(
            mix.rbegin(), mix.rend(), [&](const auto &song) { return song.start <= desk.clock.now.sample; });
        REQUIRE(current != mix.rend());
        if (std::exchange(last, current->entryId) != current->entryId)
            heard += (heard.empty() ? "" : " ") + current->name;
    }
}

TEST_CASE("With the limit, the same steps in a long queue lead to the same screen as without it", "[windowSame]")
{
    const auto limit = GENERATE(std::size_t(3), std::size_t(10));
    INFO("limit " << limit);
    Desk limited(false, limit), whole;
    const auto both = [&](const std::string &what, const std::function<void(Desk &)> &act) {
        INFO(what);
        for (auto *desk : {&limited, &whole})
        {
            act(*desk);
            desk->turns();
        }
        CHECK(screen(limited) == screen(whole));
        CHECK(transitions(limited) == transitions(whole));
        REQUIRE(limited.order() == whole.order());
        // What was already played stays, and the current one does not count.
        const auto playback = limited.room->state().playback;
        const auto songs = limited.songs();
        const auto current = std::ranges::find(songs, playback->song.id, &room::PlacedSong::entryId);
        CHECK(std::size_t(songs.end() - current) <= limit + 2);
    };
    const auto accepted = [](const std::optional<CommandError> &error) { CHECK(textOf(error) == "accepted"); };
    const auto undo = [](Desk &desk) { CHECK(desk.undo()); };
    const auto redo = [](Desk &desk) { CHECK(desk.redo()); };

    both("add", [](Desk &desk) { addSongs(desk, 1, 16); });
    both("play", [](Desk &desk) { desk.playAt(5 * rate); });
    both("choose far away", [](Desk &desk) { desk.choose("s14", BassSwap, 32); });
    both("bring the last one",
         [&](Desk &desk) { accepted(desk.room->move(desk.entry("s16").id, desk.entry("s2").id)); });
    both("send one to the end",
         [&](Desk &desk) { accepted(desk.room->move(desk.entry("s3").id, desk.entry("s15").id)); });
    both("remove one near and one far", [&](Desk &desk) {
        accepted(desk.room->remove(desk.entry("s4").id));
        accepted(desk.room->remove(desk.entry("s15").id));
    });
    for (int i = 0; i < 5; ++i)
        both("undo", undo);
    for (int i = 0; i < 5; ++i)
        both("redo", redo);
    both("next", [&](Desk &desk) { accepted(desk.room->next(room::SongChange::Cut)); });
    both("play one far away",
         [&](Desk &desk) { accepted(desk.room->playSong(desk.entry("s12").id, room::SongChange::Cut)); });
    both("add one more", [](Desk &desk) { addSongs(desk, 17, 17); });
    both("undo", undo);
}

TEST_CASE("The transition into a song outside the window changes in the editor, and is there when the song enters",
          "[windowTransition]")
{
    struct Case
    {
        std::size_t limit;
        std::string from, to;
        Record chosen;
    };
    // The first song that is out, with the one before it still in the mix, and two that are out.
    const auto [limit, from, to, chosen] =
        GENERATE(Case{3, "s4", "s5", {BassSwap, 32}}, Case{3, "s8", "s9", {Fade, 2}}, Case{3, "s13", "s14", {Cut, 0}},
                 Case{10, "s11", "s12", {BassSwap, 32}}, Case{10, "s13", "s14", {Crossfade, 8}});
    INFO("limit " << limit << ", into " << to);
    Desk desk(false, limit), whole;
    for (auto *each : {&desk, &whole})
    {
        addSongs(*each, 1, 15);
        each->playAt(5 * rate);
    }
    REQUIRE_FALSE(isMixed(desk, to));
    const auto song = desk.entry(to).id;
    const auto mixed = desk.songs().size();

    // The editor offers the same as without the limit, and opening it changes nothing.
    const auto revision = desk.bus.revision();
    REQUIRE(textOf(whole.room->editTransition(whole.entry(to).id)) == "accepted");
    REQUIRE(textOf(desk.room->editTransition(song)) == "accepted");
    desk.turns();
    CHECK(desk.bus.revision() == revision);
    const auto editor = desk.room->state().editor;
    const auto expected = whole.room->state().editor;
    REQUIRE(editor);
    REQUIRE(expected);
    CHECK(editor->song == song);
    CHECK(editor->from == from);
    CHECK(editor->transition == expected->transition);
    CHECK(editor->choices == expected->choices);

    // Applying is one step of the person, which only the queue keeps. No song enters the mix for it.
    REQUIRE(textOf(desk.room->applyTransition(editor->id, chosen.type, chosen.beats)) == "accepted");
    desk.turns();
    CHECK_FALSE(desk.room->state().editor);
    const std::optional kept = ChosenTransition{chosen.type, chosen.beats, desk.entry(from).id};
    CHECK(desk.entry(to).chosenTransition == kept);
    CHECK_FALSE(isMixed(desk, to));
    CHECK(desk.songs().size() == mixed);
    const auto row = queuedById(desk.room->state(), song).transition;
    REQUIRE(row);
    CHECK(Record{row->type, row->beats} == chosen);
    REQUIRE(desk.undo());
    desk.turns();
    CHECK_FALSE(desk.entry(to).chosenTransition);
    REQUIRE(desk.redo());
    desk.turns();
    CHECK(desk.entry(to).chosenTransition == kept);

    // It is what plays when the time comes.
    playUntilMixed(desk, to);
    CHECK(changeInto(desk, to) == std::optional(chosen));
}

TEST_CASE("The AI changes the transition into a song outside the window, also in a request that moves it there",
          "[windowRequest]")
{
    const auto limit = GENERATE(std::size_t(3), std::size_t(10));
    INFO("limit " << limit);
    Desk desk(false, limit), whole;
    for (auto *each : {&desk, &whole})
    {
        addSongs(*each, 1, 16);
        each->playAt(5 * rate);
    }
    // What fits, and what does not, in the same words.
    for (const auto &[type, beats] : {std::pair{BassSwap, 32.0}, {Crossfade, 8.0}, {Fade, 4.0}, {Cut, 0.0}})
    {
        INFO("type " << int(type));
        const auto ask = [&, type = type, beats = beats](Desk &each) {
            return each.room->chooseTransition({}, each.queue(), each.entry("s14").id, type, beats);
        };
        const auto answer = ask(desk), expected = ask(whole);
        CHECK(textOf(answer.error) == textOf(expected.error));
        CHECK(textOf(answer.transition) == textOf(expected.transition));
        CHECK(answer.choices == expected.choices);
        CHECK(answer.commands.size() == expected.commands.size());
    }

    DraftSession drafts{desk.bus,
                        [&](const std::vector<Command> &commands, const ProjectSnapshot &after) {
                            return desk.room->assemble(commands, after);
                        },
                        [&](const std::vector<Command> &commands, const ProjectSnapshot &current) {
                            return room::refit(commands, current, desk.room->held());
                        }};
    const auto before = desk.queue();
    const auto draftId = drafts.open("Pedido").value();
    auto &draft = *drafts.find(draftId);
    // "s2" goes to right after "s14", and the bass changes hands between the two.
    const auto s2 = desk.entry("s2").id, s14 = desk.entry("s14").id;
    const auto moved = room::moveSong(draft.snapshot().queue, desk.room->held(), s2, s14);
    REQUIRE(std::holds_alternative<std::vector<Command>>(moved));
    for (const auto &command : std::get<std::vector<Command>>(moved))
        REQUIRE(draft.execute(command).ok);
    const auto chosen = desk.room->chooseTransition(draft.commands(), draft.snapshot().queue, s2, BassSwap, 32);
    REQUIRE(textOf(chosen.error) == "accepted");
    REQUIRE(chosen.commands.size() == 1);
    REQUIRE(draft.execute(chosen.commands.front()).ok);
    DraftSession::Answer answer;
    drafts.apply(draftId, [&](const auto &given) { answer = given; });
    REQUIRE(answer.outcome == DraftSession::Outcome::Applied);
    desk.turns();
    CHECK(desk.entry("s2").chosenTransition == std::optional(ChosenTransition{BassSwap, 32, s14}));
    CHECK_FALSE(isMixed(desk, "s2"));

    // The whole request is one step.
    REQUIRE(desk.undo());
    desk.turns();
    CHECK(std::ranges::equal(desk.queue(), before, {}, &QueueEntry::id, &QueueEntry::id));
    CHECK_FALSE(desk.entry("s2").chosenTransition);
    REQUIRE(desk.redo());
    desk.turns();
    playUntilMixed(desk, "s2");
    CHECK(changeInto(desk, "s2") == std::optional(Record{BassSwap, 32}));
}

// Gone with the test.
struct Folder
{
    const std::filesystem::path path = std::filesystem::temp_directory_path() / ("deejai-window-" + generateId());

    ~Folder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path, ignored);
    }
};

TEST_CASE("A long mix that is opened again plays each song as loud, and from the same point, as when it was made",
          "[windowReopened]")
{
    const auto limit =
        GENERATE(std::optional<std::size_t>(), std::optional<std::size_t>(3), std::optional<std::size_t>(10));
    INFO("limit " << (limit ? std::to_string(*limit) : "off"));
    const Folder folder;
    std::map<std::string, Tune> tunes;
    std::map<std::string, double> gains;
    ProjectSnapshot saved;
    {
        ProjectSession session;
        REQUIRE(session.createProject(folder.path, {generateId(), "Window", rate, 120.0, {4, 4}}).ok);
        std::filesystem::create_directories(folder.path / "media");
        Desk desk(session.bus(), {}, limit);
        for (int i = 1; i <= 15; ++i)
        {
            const auto name = "s" + std::to_string(i);
            // Opening only asks whether it can be read.
            std::ofstream(folder.path / "media" / (name + ".wav")) << "audio";
            // As the reading and the analysis find it: the two measure the same loudness.
            const double gain = -0.5 * i;
            gains[name] = gain;
            auto analysis = *analysisOf(name, 120, 96, Beat::Steady);
            analysis.loudness.integratedLufs = media::kTargetLufs - gain;
            desk.tunes[name] = {.bpm = 120,
                                .analysis = std::make_shared<const media::AudioAnalysis>(std::move(analysis)),
                                .gainDb = gain};
            desk.room->add({name});
            for (int tries = 0; !desk.entry(name).mediaId && tries < 5000; ++tries)
            {
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                desk.jobs->pump();
                desk.room->update();
            }
            REQUIRE(desk.entry(name).mediaId);
        }
        desk.turns();
        REQUIRE(desk.bus
                    .execute(SetChosenTransitionCommand{desk.entry("s14").id,
                                                        ChosenTransition{BassSwap, 32, desk.entry("s13").id}})
                    .ok);
        desk.turns();
        for (const auto &song : desk.songs())
            REQUIRE(song.volumeDb == Catch::Approx(gains.at(song.name)));
        tunes = desk.tunes;
        saved = desk.bus.snapshot();
        REQUIRE(session.saveProject().ok);
    }

    ProjectSession session;
    REQUIRE(session.openProject(folder.path).ok);
    Desk desk(session.bus(), tunes, limit);
    desk.turns();
    // Opening it is not an edit, nor is hearing the first song.
    CHECK(desk.bus.snapshot() == saved);
    desk.playAt(5 * rate);
    CHECK_FALSE(session.hasUnsavedChanges());

    // One that comes by itself, and one that the person asks for while it is still out.
    playUntilMixed(desk, "s12");
    REQUIRE_FALSE(desk.room->playSong(desk.entry("s15").id, room::SongChange::Cut));
    desk.turns();
    // From the start of the file, as any song of a mix that was opened again.
    const auto afterCut = desk.songs();
    const auto s15 = std::ranges::find(afterCut, "s15", &room::PlacedSong::name);
    REQUIRE(s15 != afterCut.end());
    CHECK(s15->clip.sourceOffsetSamples == 0);
    playUntilMixed(desk, "s14");
    for (const auto &song : desk.songs())
    {
        INFO(song.name);
        CHECK(song.volumeDb == Catch::Approx(gains.at(song.name)));
    }
    CHECK(desk.entry("s14").chosenTransition == ChosenTransition{BassSwap, 32, desk.entry("s13").id});
    CHECK(changeInto(desk, "s14") == std::optional(Record{BassSwap, 32}));
}

TEST_CASE("A long queue plays to its end without waiting, exactly as without the limit", "[windowListen]")
{
    const auto limit = GENERATE(std::size_t(3), std::size_t(10));
    INFO("limit " << limit);
    Desk limited(false, limit), whole;
    std::string expected;
    for (int i = 1; i <= 14; ++i)
    {
        const auto name = "s" + std::to_string(i);
        for (auto *desk : {&limited, &whole})
            desk->add(name, 118 + i % 5, 48);
        expected += (i == 1 ? "" : " ") + name;
    }
    CHECK(listen(limited) == expected);
    CHECK(listen(whole) == expected);
    CHECK(limited.mix() == whole.mix());
}

TEST_CASE("Shuffle draws the same order in a long queue, takes new songs, and each song plays once", "[windowShuffle]")
{
    const auto limit = GENERATE(std::size_t(3), std::size_t(10));
    INFO("limit " << limit);
    Desk limited(false, limit), whole;
    const auto both = [&](const std::function<void(Desk &)> &act) {
        for (auto *desk : {&limited, &whole})
        {
            act(*desk);
            desk->turns();
        }
        REQUIRE(limited.order() == whole.order());
        CHECK(limited.songs().size() == limit + 1);
        CHECK(screen(limited) == screen(whole));
        CHECK(transitions(limited) == transitions(whole));
    };
    both([](Desk &desk) {
        for (int i = 1; i <= 20; ++i)
            desk.add("s" + std::to_string(i), 120, 48);
        desk.playAt(rate);
    });
    const auto arrived = limited.order();
    both([](Desk &desk) { REQUIRE_FALSE(desk.room->setShuffle(true)); });
    const auto drawn = limited.order();
    REQUIRE(drawn != arrived);
    both([](Desk &desk) {
        desk.tunes["new"] = {.bpm = 120, .analysis = analysisOf("new", 120, 48, Beat::Steady)};
        desk.room->add({"new"});
        for (int tries = 0; !desk.entry("new").mediaId && tries < 5000; ++tries)
        {
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
            desk.jobs->pump();
            desk.room->update();
        }
        REQUIRE(desk.entry("new").mediaId);
    });
    const auto withNew = limited.order();
    both([](Desk &desk) { REQUIRE(desk.undo()); });
    REQUIRE(limited.order() == drawn);
    both([](Desk &desk) { REQUIRE(desk.undo()); });
    REQUIRE(limited.order() == arrived);
    both([](Desk &desk) { REQUIRE(desk.redo()); });
    both([](Desk &desk) { REQUIRE(desk.redo()); });
    REQUIRE(limited.order() == withNew);
    CHECK(listen(limited) == withNew);
}

TEST_CASE("The end of an analysis only makes the app read that one again", "[windowLearned]")
{
    Desk desk(false, 10);
    addSongs(desk, 1, 14);
    desk.playAt(5 * rate);
    const auto song = desk.entry("s14").mediaId.value();
    desk.analyses.readWhole.clear();
    JobStatus done;
    done.kind = JobKind::AnalyzeMedia;
    done.state = JobState::Done;
    done.result = AnalyzeJobResult{song};
    desk.room->jobChanged(done);
    desk.turns();
    CHECK(std::ranges::count(desk.analyses.readWhole, song) == 1);
    CHECK(std::ranges::count_if(desk.analyses.readWhole, [&](const Id &media) { return media != song; }) == 0);
}

// The Sala on the real engine, with a simulated device. The songs are already in the project, and what is known of each
// one is only its analysis.
struct EngineSala
{
    const juce::ScopedJuceInitialiser_GUI gui{};
    const Folder folder{};
    CommandBus bus{};
    std::map<Id, std::shared_ptr<const media::AudioAnalysis>> tunes{};
    struct Analyses final : SongAnalyses
    {
        Status read(const Id &, const std::optional<Range> &) const override
        {
            Status status;
            status.state = State::Ready;
            return status;
        }
    } analyses{};
    JobManager jobs{bus, {}};
    TestManager *devices = nullptr;
    std::unique_ptr<PlaybackSession> playback{};
    std::unique_ptr<room::Room> room{};

    // All with the same sound. Links to one file, because 200 songs would take gigabytes.
    EngineSala(int count, const std::function<double(int)> &bpmOf, Beat beat, int beats,
               std::optional<std::size_t> limit)
    {
        std::filesystem::create_directories(folder.path);
        const auto seconds = double(analysisOf("", 80, beats, beat)->durationSamples) / rate;
        const auto source = folder.path / "source.wav";
        write(source, seconds + 1);
        std::vector<Command> commands;
        for (int i = 1; i <= count; ++i)
        {
            const auto media = generateId(), entry = generateId(), name = "s" + std::to_string(i);
            std::filesystem::create_hard_link(source, folder.path / (name + ".wav"));
            tunes[media] = analysisOf(name, bpmOf(i), beats, beat);
            commands.push_back(ImportMediaCommand{media, name + ".wav", {}, tunes[media]->durationSamples, name});
            commands.push_back(AddToQueueCommand{entry, name + ".wav"});
            commands.push_back(LinkQueueEntryCommand{entry, media});
        }
        const auto resolve = [this](const std::string &file) { return folder.path / file; };
        auto manager = std::make_unique<TestManager>();
        devices = manager.get();
        // A song at another speed has the same sound here, because only the time that it takes to open matters.
        playback = std::make_unique<PlaybackSession>(bus, resolve, std::move(manager),
                                                     [source](const Id &, double) -> std::optional<StretchedFile> {
                                                         return StretchedFile{source, std::make_shared<int>()};
                                                     });
        room = std::make_unique<room::Room>(
            bus, jobs, *playback, analyses, [] {}, std::function<void()>{},
            room::Rhythm{[this](const Id &media) { return tunes.at(media); }, [](const Id &, double) { return true; }},
            room::Ordering{}, limit);
        REQUIRE(bus.executeGroup("Add", commands).ok);
        settle();
    }
    ~EngineSala()
    {
        room.reset();
        playback.reset();
    }
    static void write(const std::filesystem::path &path, double seconds)
    {
        juce::AudioBuffer<float> audio(2, int(seconds * rate));
        for (int ch = 0; ch < 2; ++ch)
            std::fill_n(audio.getWritePointer(ch), audio.getNumSamples(), 0.3f);
        const auto text = path.u8string();
        const juce::File target(juce::String::fromUTF8(reinterpret_cast<const char *>(text.c_str())));
        std::unique_ptr<juce::OutputStream> stream(target.createOutputStream().release());
        REQUIRE(stream);
        auto writer = juce::WavAudioFormat{}.createWriterFor(
            stream, juce::AudioFormatWriterOptions{}.withSampleRate(rate).withNumChannels(2).withBitsPerSample(16));
        REQUIRE(writer);
        REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, audio.getNumSamples()));
    }

    void turn()
    {
        juce::MessageManager::getInstance()->runDispatchLoopUntil(0);
        room->update();
    }
    // Until nothing changes any more.
    void settle()
    {
        for (int quiet = 0; quiet < 5;)
        {
            const auto revision = bus.revision();
            turn();
            quiet = bus.revision() == revision ? quiet + 1 : 0;
        }
    }
    std::vector<room::PlacedSong> songs() const
    {
        return room::readTimeline(bus.snapshot()).songs;
    }
    // While the device asks for sound.
    void play()
    {
        REQUIRE_FALSE(room->play());
        for (int i = 0; i < 2000; ++i)
        {
            if (devices->device().deliver(256).getMagnitude(0, 256) > 0.01f)
                return;
            juce::MessageManager::getInstance()->runDispatchLoopUntil(1);
        }
        FAIL("No sound");
    }
};

TEST_CASE("The sound goes on without a gap when songs enter the mix one by one, past the twelfth", "[windowSound]")
{
    // Without a reliable beat each change is a crossfade of 3 s, so the level never gets close to silence.
    constexpr int count = 15, beats = 16;
    EngineSala sala(count, [](int) { return 120; }, Beat::None, beats, 10);
    REQUIRE(sala.songs().size() == 11);
    sala.play();
    std::int64_t quiet = 0, longest = 0;
    for (int blocks = 0;; ++blocks)
    {
        if (blocks % 16 == 0)
            sala.turn();
        const auto songs = sala.songs();
        const auto now = sala.playback->status().sample;
        if (songs.size() == count && now >= songs.back().end - rate)
            break;
        REQUIRE(now < songs.back().end);
        const auto sound = sala.devices->device().deliver(256);
        for (int i = 0; i < sound.getNumSamples(); ++i)
        {
            quiet = std::abs(sound.getSample(0, i)) < 0.05f ? quiet + 1 : 0;
            longest = std::max(longest, quiet);
        }
    }
    // Less than anybody notices. The soak test has the same limit.
    CHECK(longest < rate / 50);
}

// By hand, in Release: room_tests "[windowTime]". How long each step holds the message thread, with the engine and
// without the page. "off" is the app before #273.
TEST_CASE("How long the Sala holds the window with 200 songs", "[.][windowTime]")
{
    const auto limit = GENERATE(std::optional<std::size_t>(), std::optional<std::size_t>(10));
    constexpr int count = 200, rounds = 5;
    std::printf("\nlimit %s\n", limit ? "10" : "off");
    EngineSala sala(count, [](int i) { return 118 + i * 7 % 9; }, Beat::Steady, 64, limit);
    std::vector<std::pair<std::string, std::vector<double>>> times;
    const auto time = [&](const std::string &what, const std::function<void()> &act) {
        auto found = std::ranges::find(times, what, [](const auto &row) { return row.first; });
        if (found == times.end())
            found = times.insert(times.end(), {what, {}});
        const auto start = std::chrono::steady_clock::now();
        act();
        found->second.push_back(
            std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count());
    };
    // The step of the person, and then each update until nothing changes.
    const auto step = [&](const std::string &what, const std::function<void()> &act) {
        time(what, act);
        for (int quiet = 0; quiet < 3;)
        {
            const auto revision = sala.bus.revision();
            time(what + ", update after it", [&] { sala.turn(); });
            quiet = sala.bus.revision() == revision ? quiet + 1 : 0;
        }
        for (int i = 0; i < 8; ++i)
            sala.devices->device().deliver(256);
    };
    const auto seek = [&](std::int64_t sample) {
        REQUIRE_FALSE(sala.playback->seek(sample));
        for (int i = 0; i < 12; ++i)
            sala.devices->device().deliver(256);
    };
    const auto review = [&](const auto &now, const auto &proposed) { return sala.room->review(now, proposed); };
    const auto queued = [&](std::size_t place) { return sala.room->state().queue.at(place).song.id; };
    const auto measure = [&](const char *where) {
        times.clear();
        for (int i = 0; i < rounds; ++i)
        {
            for (int idle = 0; idle < 10; ++idle)
                time("nothing changes", [&] { sala.turn(); });
            const auto last = sala.bus.snapshot().queue.back().id;
            const auto third = queued(2), fourth = queued(3), fifth = queued(4);
            step("move the last one near", [&] { REQUIRE_FALSE(sala.room->move(last, third)); });
            step("undo", [&] { REQUIRE(sala.bus.undo(review).ok); });
            step("redo", [&] { REQUIRE(sala.bus.redo(review).ok); });
            step("undo", [&] { REQUIRE(sala.bus.undo(review).ok); });
            step("remove one near", [&] { REQUIRE_FALSE(sala.room->remove(fourth)); });
            step("undo", [&] { REQUIRE(sala.bus.undo(review).ok); });
            step("change a transition", [&] {
                REQUIRE_FALSE(sala.room->editTransition(fifth));
                const auto editor = sala.room->state().editor.value();
                REQUIRE_FALSE(sala.room->applyTransition(editor.id, Cut, 0));
            });
            step("undo", [&] { REQUIRE(sala.bus.undo(review).ok); });
            step("shuffle", [&] { REQUIRE_FALSE(sala.room->setShuffle(true)); });
            step("undo", [&] { REQUIRE(sala.bus.undo(review).ok); });
            step("an analysis ends", [&] {
                JobStatus done;
                done.kind = JobKind::AnalyzeMedia;
                done.state = JobState::Done;
                done.result = AnalyzeJobResult{sala.bus.snapshot().media.back().id};
                sala.room->jobChanged(done);
            });
        }
        // The next songs take their turn.
        for (int i = 0; i < rounds; ++i)
            step("a change of songs ends", [&] {
                const auto songs = sala.songs();
                const auto now = sala.playback->status().sample;
                seek(std::ranges::find_if(songs, [&](const auto &song) { return song.end > now; })->end + rate / 4);
            });
        step("next, at once", [&] { REQUIRE_FALSE(sala.room->next(room::SongChange::Cut)); });
        std::printf("%s, %d songs in the mix\n%-46s %6s %9s %9s\n", where, int(sala.songs().size()), "", "times",
                    "median ms", "max ms");
        for (auto &[what, all] : times)
        {
            std::ranges::sort(all);
            std::printf("%-46s %6d %9.1f %9.1f\n", what.c_str(), int(all.size()), all[all.size() / 2], all.back());
        }
        std::fflush(stdout);
    };

    sala.play();
    seek(2 * rate);
    sala.settle();
    measure("At the start");
    // Song by song, as the playback would do, to 25 songs before the end.
    while (sala.room->state().queue.size() > 25)
    {
        const auto songs = sala.songs();
        const auto now = sala.playback->status().sample;
        seek(std::ranges::find_if(songs, [&](const auto &song) { return song.end > now; })->end + rate / 4);
        sala.settle();
    }
    measure("Near the end");
}
} // namespace
