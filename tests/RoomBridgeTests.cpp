// Acceptance tests for #554 in the Sala (RF-40, RF-39, RF-07): bridge state on queue and playback,
// editing a bridged pair to return to a common transition, time limits, and editor.mashup availability.
#include "MashupDesk.h"
#include "Timeline.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <optional>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::mashup;
using enum TransitionType;

constexpr auto kGoesOn = "O mashup liga as duas músicas sem troca.";

std::string textOf(const std::optional<CommandError> &error)
{
    return error ? error->message : "accepted";
}

room::QueuedSong rowOf(const Desk &desk, const Id &id)
{
    const auto queue = desk.room->state().queue;
    const auto found = std::ranges::find(queue, id, [](const auto &queued) { return queued.song.id; });
    REQUIRE(found != queue.end());
    return *found;
}

Id bridgeEntryId(const Desk &desk, const std::string &voice, const std::string &base)
{
    const auto queue = desk.bus.snapshot().queue;
    const auto first = std::ranges::find(queue, voice + ".wav", &QueueEntry::fileName);
    REQUIRE(first != queue.end());
    REQUIRE(queue.end() - first >= 3);
    REQUIRE((first + 2)->fileName == base + ".wav");
    return (first + 1)->id;
}

TEST_CASE("Editing song info updates a mashup, its notice and the open editor", "[bridgeEditor]")
{
    Desk desk;
    desk.add("Cais");
    desk.add("Maré");
    desk.add("Lume");
    const auto voice = desk.id("Maré"), base = desk.id("Lume");
    desk.holdSeparating = true;
    REQUIRE_FALSE(desk.room->makeMashup(voice, base));
    desk.waitStep(room::Mashup::Step::Separating);
    REQUIRE_FALSE(desk.room->editSongInfo(voice, "Sol", "Nina"));
    CHECK(desk.room->state().mashup->voice == "Sol");
    CHECK(desk.room->lastMashup()->voice == "Sol");
    desk.holdSeparating = false;
    CHECK(desk.waitEnd().text == "Mashup adicionado entre “Sol” e “Lume”.");
    const auto bridge = bridgeEntryId(desk, "Maré", "Lume");
    CHECK(rowOf(desk, bridge).song.name == "Voz de Sol com a base de Lume");
    REQUIRE_FALSE(desk.room->editTransition(base));
    REQUIRE_FALSE(desk.room->editSongInfo(voice, "Lua", ""));
    const auto state = desk.room->state();
    REQUIRE(state.editor);
    CHECK(state.editor->from == "Lua");
    CHECK(rowOf(desk, bridge).bridge == room::Bridge{"Lua", "Lume"});
    CHECK(state.notices.back().text == "Mashup adicionado entre “Lua” e “Lume”.");
    REQUIRE(desk.undo());
    CHECK(desk.room->state().editor->from == "Sol");
    CHECK(desk.room->state().notices.back().text == "Mashup adicionado entre “Sol” e “Lume”.");
}

TEST_CASE("The Sala marks a bridge on the queue and playback, and clears it when the pair separates", "[bridgeEditor]")
{
    Desk desk;
    desk.add("Cais");
    desk.add("Maré");
    desk.add("Lume");
    desk.add("Farol");
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    CHECK(desk.waitEnd().tone == room::Notice::Tone::Success);
    desk.turns();

    const auto bridgeId = bridgeEntryId(desk, "Maré", "Lume");
    const room::Bridge expected{"Maré", "Lume"};

    // Bridge between two queued songs.
    CHECK(rowOf(desk, bridgeId).bridge == expected);
    CHECK_FALSE(rowOf(desk, desk.id("Maré")).bridge);
    CHECK_FALSE(rowOf(desk, desk.id("Lume")).bridge);
    CHECK_FALSE(rowOf(desk, desk.id("Farol")).bridge);

    // Bridge still marked when the first song of the pair is playing.
    const auto mix = room::readTimeline(desk.bus.snapshot());
    const auto mare = std::ranges::find(mix.songs, desk.id("Maré"), &room::PlacedSong::entryId);
    const auto mashup = std::ranges::find(mix.songs, bridgeId, &room::PlacedSong::entryId);
    REQUIRE(mare != mix.songs.end());
    REQUIRE(mashup != mix.songs.end());
    desk.playAt(double(mare->start) / rate + 2.0);
    CHECK_FALSE(desk.room->state().playback->bridge);
    CHECK(rowOf(desk, bridgeId).bridge == expected);

    // Playback itself carries the bridge while the bridge mashup plays (MashupDesk writes a 1 s dummy WAV).
    desk.playAt(double(mashup->start) / rate + 0.3);
    REQUIRE(desk.room->state().playback);
    CHECK(desk.room->state().playback->song.id == bridgeId);
    CHECK(desk.room->state().playback->bridge == expected);

    // Separating the pair clears the bridge so it becomes a normal row again.
    Desk separate;
    separate.add("Cais");
    separate.add("Maré");
    separate.add("Lume");
    separate.add("Farol");
    REQUIRE_FALSE(separate.room->makeMashup(separate.id("Maré"), separate.id("Lume")));
    CHECK(separate.waitEnd().tone == room::Notice::Tone::Success);
    separate.turns();
    const auto sepBridge = bridgeEntryId(separate, "Maré", "Lume");
    REQUIRE(rowOf(separate, sepBridge).bridge == expected);
    // Moving another song into the middle of the block is refused (#611);
    // if a saved queue or direct command separates the pair, the bridge clears and becomes a normal row again.
    const auto split = separate.room->move(separate.id("Farol"), separate.id("Maré"));
    REQUIRE(split.has_value());
    CHECK(split->message == room::kSplitsMashup);
    REQUIRE(separate.bus.execute(MoveInQueueCommand{separate.id("Farol"), separate.id("Maré")}).ok);
    separate.turns();
    CHECK_FALSE(rowOf(separate, sepBridge).bridge);
}

TEST_CASE(
    "Editing a bridged pair offers direct transitions, replaces the bridge in one undo step, and restores B's start",
    "[bridgeEditor]")
{
    Desk desk;
    desk.add("Cais");
    desk.add("Maré");
    desk.add("Lume");
    const auto initialTimeline = room::readTimeline(desk.bus.snapshot());
    const auto lumeInitial = std::ranges::find(initialTimeline.songs, desk.id("Lume"), &room::PlacedSong::entryId);
    REQUIRE(lumeInitial != initialTimeline.songs.end());
    const auto normalOffset = lumeInitial->clip.sourceOffsetSamples;

    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    CHECK(desk.waitEnd().tone == room::Notice::Tone::Success);
    desk.turns();

    const auto bridgeId = bridgeEntryId(desk, "Maré", "Lume");
    const auto beforeQueue = desk.names();
    const auto beforeTimeline = room::readTimeline(desk.bus.snapshot());
    const auto lumeBefore = std::ranges::find(beforeTimeline.songs, desk.id("Lume"), &room::PlacedSong::entryId);
    REQUIRE(lumeBefore != beforeTimeline.songs.end());
    REQUIRE(lumeBefore->clip.sourceOffsetSamples > normalOffset);

    // Editing the bridge entry itself is still refused; editing B opens the pair (Maré -> Lume).
    CHECK(textOf(desk.room->editTransition(bridgeId)) == kGoesOn);
    REQUIRE(textOf(desk.room->editTransition(desk.id("Lume"))) == "accepted");
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);
    CHECK(editor->from == "Maré");
    CHECK(editor->song == desk.id("Lume"));
    REQUIRE(editor->mashup);
    CHECK(editor->mashup->voice == desk.id("Maré"));
    CHECK(editor->mashup->bridge == std::optional(bridgeId));
    CHECK_FALSE(editor->choices.at(Crossfade).durations.empty());
    CHECK_FALSE(editor->choices.at(BassSwap).durations.empty());

    // Applying a common transition removes the bridge and puts Lume back at its normal start.
    REQUIRE(textOf(desk.room->applyTransition(editor->id, Crossfade, 16)) == "accepted");
    desk.turns();
    CHECK_FALSE(desk.room->state().editor);
    CHECK(desk.names() == Names{"Cais", "Maré", "Lume"});
    const auto afterApply = room::readTimeline(desk.bus.snapshot());
    const auto lumeAfter = std::ranges::find(afterApply.songs, desk.id("Lume"), &room::PlacedSong::entryId);
    REQUIRE(lumeAfter != afterApply.songs.end());
    CHECK(lumeAfter->clip.sourceOffsetSamples == normalOffset);
    REQUIRE(rowOf(desk, desk.id("Lume")).transition);
    CHECK(rowOf(desk, desk.id("Lume")).transition->type == Crossfade);
    CHECK(rowOf(desk, desk.id("Lume")).transition->beats == 16);

    // One undo brings the bridge and the previous sound back; redo restores the common transition.
    REQUIRE(desk.undo());
    CHECK(desk.names() == beforeQueue);
    CHECK(rowOf(desk, bridgeId).bridge == std::optional(room::Bridge{"Maré", "Lume"}));
    const auto undone = room::readTimeline(desk.bus.snapshot());
    CHECK(undone.songs == beforeTimeline.songs);

    REQUIRE(desk.bus.redo([&](const auto &now, const auto &then) { return desk.room->review(now, then); }).ok);
    desk.turns();
    CHECK(desk.names() == Names{"Cais", "Maré", "Lume"});
    CHECK(rowOf(desk, desk.id("Lume")).transition->type == Crossfade);
}

TEST_CASE("Replacing a bridge is refused once it is about to start or already playing", "[bridgeEditor]")
{
    Desk desk;
    desk.add("Maré");
    desk.add("Lume");
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    CHECK(desk.waitEnd().tone == room::Notice::Tone::Success);
    desk.turns();

    const auto bridgeId = bridgeEntryId(desk, "Maré", "Lume");
    const auto mix = room::readTimeline(desk.bus.snapshot());
    const auto mashup = std::ranges::find(mix.songs, bridgeId, &room::PlacedSong::entryId);
    REQUIRE(mashup != mix.songs.end());

    desk.playAt(2.0);
    REQUIRE(textOf(desk.room->editTransition(desk.id("Lume"))) == "accepted");
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);

    // Time runs out while the editor is open (within 2 s of the bridge starting).
    desk.playAt(double(mashup->start) / rate - 1.0);
    const auto revNear = desk.bus.revision();
    const auto nearError = desk.room->applyTransition(editor->id, Cut, 0);
    REQUIRE(nearError);
    CHECK_FALSE(nearError->message.empty());
    CHECK(desk.bus.revision() == revNear);
    CHECK(desk.names().size() == 3);

    // Once the bridge itself is playing, neither applying nor opening is allowed.
    desk.playAt(double(mashup->start) / rate + 0.3);
    const auto revPlaying = desk.bus.revision();
    CHECK(desk.room->applyTransition(editor->id, Cut, 0).has_value());
    CHECK(desk.room->editTransition(desk.id("Lume")).has_value());
    CHECK(desk.bus.revision() == revPlaying);
}

TEST_CASE("The editor reports whether a mashup fits or why it is blocked", "[bridgeEditor]")
{
    Desk desk;
    desk.add("Maré", {.bpm = 120, .key = "8A"});
    desk.add("Lume", {.bpm = 120, .key = "8A"});
    desk.add("Farol", {.bpm = 90, .key = "3B"});

    // Matching pair with room has a reason and is not blocked.
    REQUIRE(textOf(desk.room->editTransition(desk.id("Lume"))) == "accepted");
    auto editor = desk.room->state().editor;
    REQUIRE(editor);
    REQUIRE(editor->mashup);
    CHECK(editor->mashup->voice == desk.id("Maré"));
    CHECK_FALSE(editor->mashup->bridge);
    CHECK_FALSE(editor->mashup->blocked);
    REQUIRE(editor->mashup->reason);
    CHECK_FALSE(editor->mashup->reason->empty());

    // Distant pair is blocked with a reason.
    REQUIRE(textOf(desk.room->editTransition(desk.id("Farol"))) == "accepted");
    editor = desk.room->state().editor;
    REQUIRE(editor);
    REQUIRE(editor->mashup);
    REQUIRE(editor->mashup->blocked);
    CHECK_FALSE(editor->mashup->blocked->empty());

    // While another mashup is being made, Mashup in the editor is blocked with a reason.
    desk.holdSeparating = true;
    REQUIRE_FALSE(desk.room->makeMashup(desk.id("Maré"), desk.id("Lume")));
    desk.waitStep(Mashup::Step::Separating);
    REQUIRE(textOf(desk.room->editTransition(desk.id("Lume"))) == "accepted");
    editor = desk.room->state().editor;
    REQUIRE(editor);
    REQUIRE(editor->mashup);
    REQUIRE(editor->mashup->blocked);
    CHECK(editor->mashup->blocked->find("Espere") != std::string::npos);
    desk.room->cancelMashup();
    desk.holdSeparating = false;
    desk.finishJobs();

    // When too little time is left on the playing song for a bridge mashup (48 s song, automatic 8 s change at 40 s),
    // the editor still opens at 32 s, and Mashup is blocked with a reason.
    desk.playAt(32.0);
    REQUIRE(textOf(desk.room->editTransition(desk.id("Lume"))) == "accepted");
    editor = desk.room->state().editor;
    REQUIRE(editor);
    REQUIRE(editor->mashup);
    REQUIRE(editor->mashup->blocked);
    CHECK_FALSE(editor->mashup->blocked->empty());

    // A common (non-bridge) mashup right before a song cannot be paired into another mashup (#557).
    Desk common;
    common.add("Cais");
    common.add("Maré");
    common.add("Lume");
    common.add("Farol");
    common.make("Maré", "Farol");
    const std::string made = "Voz de Maré com a base de Farol";
    common.add("Brisa");
    common.learnNew(made);
    REQUIRE(common.names() == Names{"Cais", "Maré", "Lume", "Farol", made, "Brisa"});
    REQUIRE_FALSE(rowOf(common, common.id(made)).bridge);
    REQUIRE(textOf(common.room->editTransition(common.id("Brisa"))) == "accepted");
    const auto afterMashup = common.room->state().editor;
    REQUIRE(afterMashup);
    REQUIRE(afterMashup->mashup);
    REQUIRE(afterMashup->mashup->blocked);
    CHECK(afterMashup->mashup->blocked->find("já é um mashup") != std::string::npos);
}
} // namespace
