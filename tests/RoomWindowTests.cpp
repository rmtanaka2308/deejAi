// Acceptance tests for keeping only N read songs ahead in the mix (RF-30, RNF-13, #273, PR A): separating "read" from
// "in the mix" with a configurable limit on Room, still off in the app.
#include "ChoiceDesk.h"
#include "DraftSession.h"
#include "QueueEdits.h"
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cstddef>
#include <optional>
#include <string>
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
} // namespace
