// Acceptance tests for #572 (RF-42, RF-39, RNF-02):
// Draft transition preview in the Sala editor before saving.
//
// NOTE (Etapa 1): this file is committed before implementation and is wired into
// tests/CMakeLists.txt in Etapa 2 once the preview API on room::Room / room::Control is approved.
#include "ChoiceDesk.h"
#include "PlaybackEngine.h"
#include "TransitionBuild.h"
#include <algorithm>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <cmath>
#include <optional>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;
using enum TransitionType;

// Tolerance for comparing draft preview render against saved transition render through the same
// PlaybackEngine::render() path: floating-point rounding only (both pass through identical Tracktion
// clips, curves, EQ and MasterLimiter).
constexpr float kRenderTolerance = 1e-4f;

TEST_CASE("Previewing a different duration changes neither queue, project, history nor unsaved flag", "[preview]")
{
    Desk desk;
    desk.add("a", 128);
    desk.add("b", 132);
    desk.turns();

    const auto revision = desk.bus.revision();
    const auto queueBefore = desk.queue();
    const auto mixBefore = desk.songs();
    const auto canUndoBefore = desk.bus.canUndo();
    const auto canRedoBefore = desk.bus.canRedo();

    REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);
    REQUIRE(editor->transition.beats == 16);

    // Preview 32 beats without saving.
    REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 32));
    desk.turns();

    CHECK(desk.bus.revision() == revision);
    CHECK(desk.queue() == queueBefore);
    CHECK(desk.songs() == mixBefore);
    CHECK(desk.bus.canUndo() == canUndoBefore);
    CHECK(desk.bus.canRedo() == canRedoBefore);
    CHECK_FALSE(desk.entry("b").chosenTransition.has_value());

    desk.room->stopPreview();
    desk.turns();
    CHECK(desk.bus.revision() == revision);
}

TEST_CASE("Preview pauses the Sala and resumes from the exact position only if it was playing and untouched",
          "[preview]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();

    SECTION("When the Sala was playing and nobody touched playback, stopping resumes from the same sample")
    {
        desk.playAt(10 * rate);
        REQUIRE(desk.clock.now.state == Transport::State::playing);
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);

        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 16));
        CHECK(desk.clock.now.state == Transport::State::paused);
        CHECK(desk.clock.now.sample == 10 * rate);

        desk.room->stopPreview();
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 10 * rate);
    }

    SECTION("When the Sala was already paused, stopping leaves it paused")
    {
        desk.playAt(10 * rate);
        REQUIRE_FALSE(desk.room->pause());
        REQUIRE(desk.clock.now.state == Transport::State::paused);
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);

        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 16));
        desk.room->stopPreview();
        CHECK(desk.clock.now.state == Transport::State::paused);
        CHECK(desk.clock.now.sample == 10 * rate);
    }

    SECTION("When the person pauses or seeks during the preview, ending the preview does not resume")
    {
        desk.playAt(10 * rate);
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);

        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 16));
        REQUIRE(desk.clock.now.state == Transport::State::paused);

        REQUIRE_FALSE(desk.room->seek(14 * rate));
        desk.room->stopPreview();
        CHECK(desk.clock.now.state == Transport::State::paused);
        CHECK(desk.clock.now.sample == 14 * rate);
    }
}

TEST_CASE("Closing, saving, or failing a preview never leaves the Sala stuck paused", "[preview]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();
    desk.playAt(8 * rate);
    REQUIRE(desk.clock.now.state == Transport::State::playing);

    SECTION("Closing the editor stops the preview and resumes playback")
    {
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 8));
        REQUIRE(desk.clock.now.state == Transport::State::paused);

        desk.room->cancelTransition();
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 8 * rate);
    }

    SECTION("Saving the transition stops the preview and resumes playback")
    {
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 8));
        REQUIRE(desk.clock.now.state == Transport::State::paused);

        REQUIRE_FALSE(desk.room->applyTransition(editor->id, Crossfade, 8));
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 8 * rate);
    }

    SECTION("A preview failure surfaces the reason and restores Sala playback")
    {
        // Triggered with a failing fake preview backend in Etapa 2.
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 32));
        // Once the backend reports failure, editor->preview->state == Failed and Sala resumes.
        const auto preview = desk.room->state().editor->preview;
        REQUIRE(preview);
        CHECK(preview->state == room::TransitionEditor::Preview::State::Failed);
        REQUIRE(preview->reason.has_value());
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 8 * rate);
    }
}

TEST_CASE("A preparing preview can be cancelled immediately and resumes the Sala", "[preview]")
{
    Desk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();
    desk.playAt(6 * rate);

    REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);

    REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 32));
    REQUIRE(desk.room->state().editor->preview.has_value());
    CHECK(desk.room->state().editor->preview->state == room::TransitionEditor::Preview::State::Preparing);

    desk.room->stopPreview();
    CHECK_FALSE(desk.room->state().editor->preview.has_value());
    CHECK(desk.clock.now.state == Transport::State::playing);
    CHECK(desk.clock.now.sample == 6 * rate);
}

TEST_CASE("Draft preview render matches the start and end of the same saved transition render", "[preview][render]")
{
    // Compares the isolated 2-track preview snapshot built from `forChange` + `mix::buildTransition`
    // (with one bar of context on each side) against rendering the exact same saved transition via
    // PlaybackEngine::render() on real generated WAV tones, checking start and end samples within
    // kRenderTolerance.
    // Wired to the concrete `room::buildPreviewSpec` helper in Etapa 2.
    FAIL("Preview builder not implemented yet (Etapa 1 acceptance test)");
}
} // namespace
