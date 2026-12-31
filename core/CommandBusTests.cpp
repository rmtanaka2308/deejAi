#include "ClipTime.h"
#include "CommandBus.h"
#include "CommandExecutor.h"
#include "ValueTreeSchema.h"

#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <cstdio>
#include <limits>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace
{
using namespace deejai;

static_assert(!std::is_move_constructible_v<CommandBus>,
              "CommandBus must not move: ScopedTransaction holds a reference");
static_assert(!std::is_move_assignable_v<CommandBus>, "CommandBus must not move: ScopedTransaction holds a reference");

constexpr double kNaN = std::numeric_limits<double>::quiet_NaN();
constexpr double kInf = std::numeric_limits<double>::infinity();

Id makeTestUuid(std::uint32_t n)
{
    char buf[37];
    std::snprintf(buf, sizeof(buf), "00000000-0000-4000-8000-%012u", n);
    return std::string(buf);
}

void requireUndoRedoRoundTrip(CommandBus &bus, const ProjectSnapshot &before, const ProjectSnapshot &after)
{
    REQUIRE(bus.snapshot() == after);
    REQUIRE(bus.canUndo());
    REQUIRE(bus.undo().ok);
    REQUIRE(bus.snapshot() == before);
    REQUIRE(bus.canRedo());
    REQUIRE(bus.redo().ok);
    REQUIRE(bus.snapshot() == after);
}

struct Fixture
{
    CommandBus bus;
    Id mediaId;
    Id trackA;
    Id trackB;
    Id clip1;

    Fixture() : bus(), mediaId(generateId()), trackA(generateId()), trackB(generateId()), clip1(generateId())
    {
        REQUIRE(bus.execute(ImportMediaCommand{mediaId, "media/a.wav", "sha256:abc", 480000}).ok);
        REQUIRE(bus.execute(AddTrackCommand{trackA, "Track A"}).ok);
        REQUIRE(bus.execute(AddTrackCommand{trackB, "Track B"}).ok);
        // 480000 samples @ 48000 Hz = 10 s = 20 beats @ 120 BPM.
        REQUIRE(bus.execute(CreateClipCommand{clip1, trackA, mediaId, 4.0, 0, 192000, 0.5, 0.5}).ok);
    }
};
} // namespace

TEST_CASE("UUID helpers and project creation validation", "[command_bus]")
{
    const auto id = generateId();
    REQUIRE(isValidUuid(id));
    REQUIRE_FALSE(isValidUuid(""));
    REQUIRE_FALSE(isValidUuid("not-a-uuid"));
    REQUIRE_FALSE(isValidUuid("00000000-0000-4000-8000-00000000000G"));
    REQUIRE_FALSE(isValidUuid("AAAAAAAA-AAAA-4AAA-8AAA-AAAAAAAAAAAA"));
    REQUIRE_FALSE(isValidUuid("00000000_0000_4000_8000_000000000000"));
    REQUIRE(id != generateId());

    ProjectInit valid{generateId(), "Demo", 48000, 128.0, {3, 4}};
    auto created = CommandBus::create(valid);
    REQUIRE(created);
    const auto snap = created.bus->snapshot();
    REQUIRE(snap.formatVersion == kFormatVersion);
    REQUIRE(snap.id == valid.id);
    REQUIRE(snap.name == "Demo");
    REQUIRE(snap.sampleRate == 48000);
    REQUIRE(snap.tempo.bpm == 128.0);
    REQUIRE(snap.tempo.timeSignature == TimeSignature{3, 4});
    REQUIRE(snap.master.volumeDb == 0.0);
    REQUIRE(created.bus->revision() == 0);
    REQUIRE_FALSE(created.bus->canUndo());
    REQUIRE_FALSE(created.bus->canRedo());

    auto badId = valid;
    badId.id = "bad";
    REQUIRE_FALSE(CommandBus::create(badId));

    auto badName = valid;
    badName.name = "   ";
    REQUIRE_FALSE(CommandBus::create(badName));

    auto badRate = valid;
    badRate.sampleRate = 0;
    REQUIRE_FALSE(CommandBus::create(badRate));

    auto badBpm = valid;
    badBpm.bpm = kNaN;
    REQUIRE_FALSE(CommandBus::create(badBpm));

    auto badSig = valid;
    badSig.timeSignature = {4, 3};
    REQUIRE_FALSE(CommandBus::create(badSig));
}

TEST_CASE("Effect registry exposes all Phase 1 effect types", "[command_bus]")
{
    REQUIRE(findEffectType("eq3") != nullptr);
    REQUIRE(findEffectType("compressor") != nullptr);
    REQUIRE(findEffectType("reverb") != nullptr);
    REQUIRE(findEffectType("delay") != nullptr);
    REQUIRE(findEffectType("highpass") != nullptr);
    REQUIRE(findEffectType("lowpass") != nullptr);
    REQUIRE(findEffectType("limiter") != nullptr);
    REQUIRE(findEffectType("unknown_fx") == nullptr);
}

TEST_CASE("Editing both media tags is one undo step and leaves the mix alone", "[command_bus]")
{
    Fixture f;
    const auto before = f.bus.snapshot();
    auto after = before;
    after.media.front().title = "Maré";
    after.media.front().artist = "João";
    const SetMediaMetadataCommand edit{f.mediaId, "Maré", "João"};
    CHECK(commandName(edit) == "set_media_metadata");
    REQUIRE(f.bus.execute(edit).ok);
    const auto changes = f.bus.changes(1);
    REQUIRE(changes);
    REQUIRE(changes->media.size() == 1);
    CHECK(changes->media.front().item == after.media.front());
    CHECK_FALSE(f.bus.onlyQueueChanged());
    const auto revision = f.bus.revision();
    REQUIRE(f.bus.execute(edit).ok);
    CHECK(f.bus.revision() == revision);
    requireUndoRedoRoundTrip(f.bus, before, after);
    REQUIRE(f.bus.execute(SetMediaMetadataCommand{f.mediaId, "", ""}).ok);
    requireUndoRedoRoundTrip(f.bus, after, before);
}

TEST_CASE("Invalid media tag edits leave the project and its history intact", "[command_bus]")
{
    Fixture f;
    const auto before = f.bus.snapshot();
    const auto revision = f.bus.revision();
    const auto reject = [&](const SetMediaMetadataCommand &edit, ErrorCode code) {
        const auto result = f.bus.execute(edit);
        REQUIRE(result.error);
        CHECK(result.error->code == code);
        CHECK(f.bus.revision() == revision);
        CHECK(f.bus.snapshot() == before);
    };
    reject({"bad", "", ""}, ErrorCode::InvalidId);
    reject({generateId(), "", ""}, ErrorCode::NotFound);
    for (const auto &bad : {std::string("a\0b", 3), std::string("\xc3\x28")})
    {
        reject({f.mediaId, bad, "Artist"}, ErrorCode::InvalidValue);
        reject({f.mediaId, "Title", bad}, ErrorCode::InvalidValue);
    }
}

TEST_CASE("Track commands: add, rename, reorder, remove and invalid cases", "[command_bus]")
{
    CommandBus bus;
    const auto t1 = generateId();
    const auto t2 = generateId();
    const auto t3 = generateId();
    const auto m1 = generateId();
    const auto c1 = generateId();

    const auto s0 = bus.snapshot();
    REQUIRE(bus.execute(AddTrackCommand{t1, "Drums"}).ok);
    const auto s1 = bus.snapshot();
    REQUIRE(s1.tracks.size() == 1);
    REQUIRE(s1.tracks[0].name == "Drums");
    REQUIRE(s1.tracks[0].mixer.output == kMasterOutputId);
    requireUndoRedoRoundTrip(bus, s0, s1);

    // Invalid add_track cases do not alter state or redo stack.
    REQUIRE(bus.undo().ok);
    REQUIRE(bus.canRedo());
    REQUIRE(bus.execute(AddTrackCommand{"bad-id", "X"}).error->code == ErrorCode::InvalidId);
    REQUIRE(bus.execute(AddTrackCommand{s0.id, "X"}).error->code == ErrorCode::DuplicateId);
    REQUIRE(bus.execute(AddTrackCommand{generateId(), "  "}).error->code == ErrorCode::InvalidValue);
    REQUIRE(bus.execute(AddTrackCommand{generateId(), std::string("a\0b", 3)}).error->code == ErrorCode::InvalidValue);
    REQUIRE(bus.snapshot() == s0);
    REQUIRE(bus.canRedo());
    REQUIRE(bus.redo().ok);

    REQUIRE(bus.execute(AddTrackCommand{t1, "Dup"}).error->code == ErrorCode::DuplicateId);
    REQUIRE(bus.execute(AddTrackCommand{t2, "Bass"}).ok);
    REQUIRE(bus.execute(AddTrackCommand{t3, "Synth"}).ok);

    // Rename
    const auto beforeRename = bus.snapshot();
    REQUIRE(bus.execute(RenameTrackCommand{t2, "Sub Bass"}).ok);
    const auto afterRename = bus.snapshot();
    REQUIRE(afterRename.tracks[1].name == "Sub Bass");
    requireUndoRedoRoundTrip(bus, beforeRename, afterRename);

    // Rename no-op
    const auto revBeforeNoOp = bus.revision();
    REQUIRE(bus.execute(RenameTrackCommand{t2, "Sub Bass"}).ok);
    REQUIRE(bus.revision() == revBeforeNoOp);

    // Rename invalid
    REQUIRE(bus.execute(RenameTrackCommand{generateId(), "Nope"}).error->code == ErrorCode::NotFound);
    REQUIRE(bus.execute(RenameTrackCommand{t2, ""}).error->code == ErrorCode::InvalidValue);

    // Reorder forward and backward
    const auto beforeReorder = bus.snapshot();
    REQUIRE(bus.execute(ReorderTrackCommand{t1, 2}).ok);
    const auto afterReorderFwd = bus.snapshot();
    REQUIRE(afterReorderFwd.tracks[0].id == t2);
    REQUIRE(afterReorderFwd.tracks[1].id == t3);
    REQUIRE(afterReorderFwd.tracks[2].id == t1);
    requireUndoRedoRoundTrip(bus, beforeReorder, afterReorderFwd);

    REQUIRE(bus.execute(ReorderTrackCommand{t1, 0}).ok);
    REQUIRE(bus.snapshot().tracks[0].id == t1);
    REQUIRE(bus.execute(ReorderTrackCommand{t1, 3}).error->code == ErrorCode::OutOfRange);
    REQUIRE(bus.execute(ReorderTrackCommand{generateId(), 0}).error->code == ErrorCode::NotFound);

    // Reorder no-op
    const auto revReorderNoOp = bus.revision();
    REQUIRE(bus.execute(ReorderTrackCommand{t1, 0}).ok);
    REQUIRE(bus.revision() == revReorderNoOp);

    // Remove track containing a clip
    REQUIRE(bus.execute(ImportMediaCommand{m1, "media/kick.wav", "", 96000}).ok);
    REQUIRE(bus.execute(CreateClipCommand{c1, t1, m1, 0.0, 0, 48000, 0.0, 0.0}).ok);
    const auto beforeRemove = bus.snapshot();
    REQUIRE(bus.execute(RemoveTrackCommand{t1}).ok);
    const auto afterRemove = bus.snapshot();
    REQUIRE(afterRemove.tracks.size() == 2);
    requireUndoRedoRoundTrip(bus, beforeRemove, afterRemove);
    REQUIRE(bus.execute(RemoveTrackCommand{generateId()}).error->code == ErrorCode::NotFound);
}

TEST_CASE("Media registration validates id, path, hash and duration", "[command_bus]")
{
    CommandBus bus;
    const auto m1 = generateId();
    const auto before = bus.snapshot();
    const std::int64_t bigDuration = 10'000'000'000LL;
    REQUIRE(bus.execute(ImportMediaCommand{m1, "media/long.flac", "sha256:1234", bigDuration}).ok);
    const auto after = bus.snapshot();
    REQUIRE(after.media.size() == 1);
    REQUIRE(after.media[0].durationSamples == bigDuration);
    requireUndoRedoRoundTrip(bus, before, after);

    REQUIRE(bus.execute(ImportMediaCommand{m1, "media/dup.flac", "", 100}).error->code == ErrorCode::DuplicateId);
    REQUIRE(bus.execute(ImportMediaCommand{"bad", "media/x.flac", "", 100}).error->code == ErrorCode::InvalidId);
    REQUIRE(bus.execute(ImportMediaCommand{generateId(), "", "", 100}).error->code == ErrorCode::InvalidValue);
    REQUIRE(bus.execute(ImportMediaCommand{generateId(), "a.wav", std::string("x\0y", 3), 100}).error->code ==
            ErrorCode::InvalidValue);
    REQUIRE(bus.execute(ImportMediaCommand{generateId(), "a.wav", "", 0}).error->code == ErrorCode::OutOfRange);
    REQUIRE(bus.execute(ImportMediaCommand{generateId(), "a.wav", "", -50}).error->code == ErrorCode::OutOfRange);
}

TEST_CASE("Clip commands: create, move, split, trim, duplicate, delete, fades", "[command_bus]")
{
    Fixture f;
    const auto &busSnap = f.bus.snapshot();
    REQUIRE(busSnap.tracks[0].clips.size() == 1);

    // Create clip validation (overflow, bounds, NaN/Inf, missing ids)
    REQUIRE(f.bus.execute(CreateClipCommand{generateId(), f.trackA, f.mediaId, -1.0, 0, 100, 0, 0}).error->code ==
            ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(CreateClipCommand{generateId(), f.trackA, f.mediaId, kNaN, 0, 100, 0, 0}).error->code ==
            ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(CreateClipCommand{generateId(), f.trackA, f.mediaId, kInf, 0, 100, 0, 0}).error->code ==
            ErrorCode::InvalidValue);
    REQUIRE(f.bus
                .execute(CreateClipCommand{generateId(), f.trackA, f.mediaId, 0.0,
                                           std::numeric_limits<std::int64_t>::max() - 5, 10, 0, 0})
                .error->code == ErrorCode::OutOfRange);
    REQUIRE(
        f.bus.execute(CreateClipCommand{generateId(), f.trackA, f.mediaId, 0.0, 400000, 100000, 0, 0}).error->code ==
        ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(CreateClipCommand{f.clip1, f.trackA, f.mediaId, 0.0, 0, 100, 0, 0}).error->code ==
            ErrorCode::DuplicateId);
    REQUIRE(f.bus.execute(CreateClipCommand{generateId(), generateId(), f.mediaId, 0.0, 0, 100, 0, 0}).error->code ==
            ErrorCode::NotFound);
    REQUIRE(f.bus.execute(CreateClipCommand{generateId(), f.trackA, generateId(), 0.0, 0, 100, 0, 0}).error->code ==
            ErrorCode::NotFound);
    REQUIRE(f.bus.execute(CreateClipCommand{generateId(), f.trackA, f.mediaId, 0.0, 0, 48000, 2.0, 1.0}).error->code ==
            ErrorCode::OutOfRange);

    // Move clip within same track
    const auto sBeforeMove = f.bus.snapshot();
    REQUIRE(f.bus.execute(MoveClipCommand{f.clip1, f.trackA, 8.5}).ok);
    const auto sAfterMoveSame = f.bus.snapshot();
    REQUIRE(sAfterMoveSame.tracks[0].clips[0].startBeat == 8.5);
    requireUndoRedoRoundTrip(f.bus, sBeforeMove, sAfterMoveSame);

    // Move clip across tracks (with another clip already on both tracks to check ordering)
    const auto clip2 = generateId();
    const auto clip3 = generateId();
    REQUIRE(f.bus.execute(CreateClipCommand{clip2, f.trackA, f.mediaId, 1.0, 0, 48000, 0, 0}).ok);
    REQUIRE(f.bus.execute(CreateClipCommand{clip3, f.trackB, f.mediaId, 0.0, 0, 48000, 0, 0}).ok);
    const auto sBeforeCross = f.bus.snapshot();
    REQUIRE(f.bus.execute(MoveClipCommand{f.clip1, f.trackB, 12.0}).ok);
    const auto sAfterCross = f.bus.snapshot();
    REQUIRE(sAfterCross.tracks[0].clips.size() == 1);
    REQUIRE(sAfterCross.tracks[1].clips.size() == 2);
    REQUIRE(sAfterCross.tracks[1].clips[1].id == f.clip1);
    REQUIRE(sAfterCross.tracks[1].clips[1].startBeat == 12.0);
    requireUndoRedoRoundTrip(f.bus, sBeforeCross, sAfterCross);

    REQUIRE(f.bus.execute(MoveClipCommand{f.clip1, f.trackB, -0.5}).error->code == ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(MoveClipCommand{generateId(), f.trackB, 1.0}).error->code == ErrorCode::NotFound);
    REQUIRE(f.bus.execute(MoveClipCommand{f.clip1, generateId(), 1.0}).error->code == ErrorCode::NotFound);

    // Split clip at beat 14.0 (2 beats in @ 120 BPM = 1 s = 48000 samples)
    // clip1 starts at 12.0, length 192000 (8 beats -> ends at 20.0), fadeIn=0.5, fadeOut=0.5
    const auto rightId = generateId();
    const auto sBeforeSplit = f.bus.snapshot();
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, rightId, 14.0}).ok);
    const auto sAfterSplit = f.bus.snapshot();
    REQUIRE(sAfterSplit.tracks[1].clips.size() == 3);
    const auto &left = sAfterSplit.tracks[1].clips[1];
    const auto &right = sAfterSplit.tracks[1].clips[2];
    REQUIRE(left.id == f.clip1);
    REQUIRE(left.startBeat == 12.0);
    REQUIRE(left.sourceOffsetSamples == 0);
    REQUIRE(left.lengthSamples == 48000);
    REQUIRE(left.fadeInBeats == 0.5);
    REQUIRE(left.fadeOutBeats == 0.0);
    REQUIRE(right.id == rightId);
    REQUIRE(right.startBeat == 14.0);
    REQUIRE(right.sourceOffsetSamples == 48000);
    REQUIRE(right.lengthSamples == 144000);
    REQUIRE(right.fadeInBeats == 0.0);
    REQUIRE(right.fadeOutBeats == 0.5);
    requireUndoRedoRoundTrip(f.bus, sBeforeSplit, sAfterSplit);

    // Invalid splits
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, generateId(), 12.0}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, generateId(), 11.0}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, generateId(), 14.0}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, generateId(), 99.0}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, generateId(), kNaN}).error->code == ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, generateId(), kInf}).error->code == ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, rightId, 13.0}).error->code == ErrorCode::DuplicateId);

    // Trim clip
    const auto sBeforeTrim = f.bus.snapshot();
    REQUIRE(f.bus.execute(TrimClipCommand{rightId, 15.0, 96000, 96000}).ok);
    const auto sAfterTrim = f.bus.snapshot();
    REQUIRE(sAfterTrim.tracks[1].clips[2].startBeat == 15.0);
    REQUIRE(sAfterTrim.tracks[1].clips[2].sourceOffsetSamples == 96000);
    REQUIRE(sAfterTrim.tracks[1].clips[2].lengthSamples == 96000);
    requireUndoRedoRoundTrip(f.bus, sBeforeTrim, sAfterTrim);

    REQUIRE(f.bus.execute(TrimClipCommand{rightId, 15.0, 400000, 100000}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(TrimClipCommand{rightId, 15.0, 0, 0}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(TrimClipCommand{rightId, 15.0, -1, 100}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(TrimClipCommand{rightId, kNaN, 0, 100}).error->code == ErrorCode::InvalidValue);

    // Duplicate clip (same track and cross-track)
    const auto dupId1 = generateId();
    const auto sBeforeDup = f.bus.snapshot();
    REQUIRE(f.bus.execute(DuplicateClipCommand{rightId, dupId1, 20.0}).ok);
    const auto sAfterDup = f.bus.snapshot();
    REQUIRE(sAfterDup.tracks[1].clips.size() == 4);
    REQUIRE(sAfterDup.tracks[1].clips[3].id == dupId1);
    REQUIRE(sAfterDup.tracks[1].clips[3].startBeat == 20.0);
    REQUIRE(sAfterDup.tracks[1].clips[3].lengthSamples == 96000);
    requireUndoRedoRoundTrip(f.bus, sBeforeDup, sAfterDup);

    const auto dupId2 = generateId();
    REQUIRE(f.bus.execute(DuplicateClipCommand{rightId, dupId2, 2.0, f.trackA}).ok);
    REQUIRE(f.bus.snapshot().tracks[0].clips.size() == 2);
    REQUIRE(f.bus.execute(DuplicateClipCommand{rightId, dupId2, 2.0}).error->code == ErrorCode::DuplicateId);
    REQUIRE(f.bus.execute(DuplicateClipCommand{rightId, generateId(), -1.0}).error->code == ErrorCode::InvalidValue);

    // Set clip fades (rightId has 96000 samples @ 48kHz, 120 BPM => 4.0 beats)
    const auto sBeforeFades = f.bus.snapshot();
    REQUIRE(f.bus.execute(SetClipFadesCommand{rightId, 1.5, 2.5}).ok);
    const auto sAfterFades = f.bus.snapshot();
    REQUIRE(sAfterFades.tracks[1].clips[2].fadeInBeats == 1.5);
    REQUIRE(sAfterFades.tracks[1].clips[2].fadeOutBeats == 2.5);
    requireUndoRedoRoundTrip(f.bus, sBeforeFades, sAfterFades);

    REQUIRE(f.bus.execute(SetClipFadesCommand{rightId, 2.0, 2.1}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetClipFadesCommand{rightId, -0.1, 0.0}).error->code == ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(SetClipFadesCommand{rightId, kNaN, 0.0}).error->code == ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(SetClipFadesCommand{rightId, 0.0, kInf}).error->code == ErrorCode::InvalidValue);

    // Delete clip
    const auto sBeforeDel = f.bus.snapshot();
    REQUIRE(f.bus.execute(DeleteClipCommand{dupId1}).ok);
    const auto sAfterDel = f.bus.snapshot();
    REQUIRE(sAfterDel.tracks[1].clips.size() == 3);
    requireUndoRedoRoundTrip(f.bus, sBeforeDel, sAfterDel);
    REQUIRE(f.bus.execute(DeleteClipCommand{generateId()}).error->code == ErrorCode::NotFound);
}

TEST_CASE("Mixer, buses, routing and circular route detection", "[command_bus]")
{
    Fixture f;
    const auto bus1 = generateId();
    const auto bus2 = generateId();
    const auto bus3 = generateId();

    REQUIRE(f.bus.execute(AddBusCommand{bus1, "Drums Bus"}).ok);
    REQUIRE(f.bus.execute(AddBusCommand{bus2, "Submix"}).ok);
    REQUIRE(f.bus.execute(AddBusCommand{bus3, "Reverb Bus"}).ok);
    REQUIRE(f.bus.execute(AddBusCommand{bus1, "Dup"}).error->code == ErrorCode::DuplicateId);
    REQUIRE(f.bus.execute(AddBusCommand{generateId(), ""}).error->code == ErrorCode::InvalidValue);

    // Volume on track, bus, master
    const auto sVol0 = f.bus.snapshot();
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -6.5}).ok);
    REQUIRE(f.bus.execute(SetVolumeCommand{bus1, -3.0}).ok);
    REQUIRE(f.bus.execute(SetVolumeCommand{std::string(kMasterOutputId), -1.0}).ok);
    REQUIRE(f.bus.snapshot().tracks[0].mixer.volumeDb == -6.5);
    REQUIRE(f.bus.snapshot().buses[0].mixer.volumeDb == -3.0);
    REQUIRE(f.bus.snapshot().master.volumeDb == -1.0);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, kMinVolumeDb}).ok);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, kMaxVolumeDb}).ok);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -120.1}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, 12.1}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, kNaN}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, kInf}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -kInf}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetVolumeCommand{generateId(), 0.0}).error->code == ErrorCode::NotFound);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.snapshot() == sVol0);

    // Pan, mute, solo
    const auto sMix0 = f.bus.snapshot();
    REQUIRE(f.bus.execute(SetPanCommand{f.trackA, -0.75}).ok);
    REQUIRE(f.bus.execute(SetPanCommand{bus1, 1.0}).ok);
    REQUIRE(f.bus.execute(SetMuteCommand{f.trackA, true}).ok);
    REQUIRE(f.bus.execute(SetSoloCommand{bus1, true}).ok);
    REQUIRE(f.bus.snapshot().tracks[0].mixer.pan == -0.75);
    REQUIRE(f.bus.snapshot().tracks[0].mixer.mute);
    REQUIRE(f.bus.snapshot().buses[0].mixer.pan == 1.0);
    REQUIRE(f.bus.snapshot().buses[0].mixer.solo);

    REQUIRE(f.bus.execute(SetPanCommand{std::string(kMasterOutputId), 0.0}).error->code == ErrorCode::InvalidTarget);
    REQUIRE(f.bus.execute(SetMuteCommand{std::string(kMasterOutputId), true}).error->code == ErrorCode::InvalidTarget);
    REQUIRE(f.bus.execute(SetSoloCommand{std::string(kMasterOutputId), true}).error->code == ErrorCode::InvalidTarget);
    REQUIRE(f.bus.execute(SetPanCommand{f.trackA, 1.01}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetPanCommand{f.trackA, -1.01}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetPanCommand{f.trackA, kNaN}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.snapshot() == sMix0);

    // Routing chain: trackA -> bus1 -> bus2 -> bus3 -> master
    REQUIRE(f.bus.execute(RouteTrackCommand{f.trackA, bus1}).ok);
    REQUIRE(f.bus.execute(RouteBusCommand{bus1, bus2}).ok);
    REQUIRE(f.bus.execute(RouteBusCommand{bus2, bus3}).ok);

    // Circular routes must be rejected
    REQUIRE(f.bus.execute(RouteBusCommand{bus1, bus1}).error->code == ErrorCode::CircularRoute);
    REQUIRE(f.bus.execute(RouteBusCommand{bus2, bus1}).error->code == ErrorCode::CircularRoute);
    REQUIRE(f.bus.execute(RouteBusCommand{bus3, bus1}).error->code == ErrorCode::CircularRoute);
    REQUIRE(f.bus.execute(RouteTrackCommand{f.trackA, generateId()}).error->code == ErrorCode::NotFound);
    REQUIRE(f.bus.execute(RouteBusCommand{bus3, generateId()}).error->code == ErrorCode::NotFound);

    // Remove bus1 re-routes trackA back to master and reports trackA as affected
    std::vector<Id> lastAffected;
    const auto token = f.bus.addObserver([&](const ChangeEvent &e) { lastAffected = e.affectedIds; });
    const auto sBeforeRemoveBus = f.bus.snapshot();
    REQUIRE(f.bus.execute(RemoveBusCommand{bus1}).ok);
    const auto sAfterRemoveBus = f.bus.snapshot();
    REQUIRE(sAfterRemoveBus.buses.size() == 2);
    REQUIRE(sAfterRemoveBus.tracks[0].mixer.output == kMasterOutputId);
    REQUIRE(std::find(lastAffected.begin(), lastAffected.end(), bus1) != lastAffected.end());
    REQUIRE(std::find(lastAffected.begin(), lastAffected.end(), f.trackA) != lastAffected.end());
    requireUndoRedoRoundTrip(f.bus, sBeforeRemoveBus, sAfterRemoveBus);
    f.bus.removeObserver(token);
}

TEST_CASE("Effect commands on track, bus and master", "[command_bus]")
{
    Fixture f;
    const auto busId = generateId();
    REQUIRE(f.bus.execute(AddBusCommand{busId, "FX Bus"}).ok);

    const auto fx1 = generateId();
    const auto fx2 = generateId();
    const auto limId = generateId();

    const auto s0 = f.bus.snapshot();
    REQUIRE(f.bus.execute(AddEffectCommand{fx1, f.trackA, "eq3", {{"lowGainDb", -6.0}}}).ok);
    REQUIRE(f.bus.execute(AddEffectCommand{fx2, f.trackA, "compressor", {}}).ok);
    REQUIRE(f.bus.execute(AddEffectCommand{limId, std::string(kMasterOutputId), "limiter", {{"ceilingDb", -1.5}}}).ok);

    const auto s1 = f.bus.snapshot();
    REQUIRE(s1.tracks[0].effects.size() == 2);
    REQUIRE(s1.tracks[0].effects[0].params.at("lowGainDb") == -6.0);
    REQUIRE(s1.tracks[0].effects[0].params.at("midGainDb") == 0.0);
    REQUIRE(s1.master.effects.size() == 1);
    REQUIRE(s1.master.effects[0].params.at("ceilingDb") == -1.5);

    // Invalid add_effect
    REQUIRE(f.bus.execute(AddEffectCommand{generateId(), f.trackA, "magic_fx", {}}).error->code ==
            ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(AddEffectCommand{generateId(), f.trackA, "eq3", {{"nope", 1.0}}}).error->code ==
            ErrorCode::InvalidValue);
    // The bass goes down to where it disappears under another song's. The other bands do not.
    REQUIRE(f.bus.execute(AddEffectCommand{generateId(), f.trackA, "eq3", {{"lowGainDb", -48.0}}}).ok);
    REQUIRE(f.bus.undo().ok);
    for (const auto &[param, value] : std::map<std::string, double>{{"lowGainDb", -48.1}, {"midGainDb", -24.1}})
        REQUIRE(f.bus.execute(AddEffectCommand{generateId(), f.trackA, "eq3", {{param, value}}}).error->code ==
                ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(AddEffectCommand{generateId(), f.trackA, "eq3", {{"lowGainDb", 99.0}}}).error->code ==
            ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(AddEffectCommand{generateId(), f.trackA, "eq3", {{"lowGainDb", kNaN}}}).error->code ==
            ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(AddEffectCommand{fx1, f.trackA, "reverb", {}}).error->code == ErrorCode::DuplicateId);

    // Reorder effects
    const auto sBeforeReorder = f.bus.snapshot();
    REQUIRE(f.bus.execute(ReorderEffectCommand{f.trackA, fx2, 0}).ok);
    const auto sAfterReorder = f.bus.snapshot();
    REQUIRE(sAfterReorder.tracks[0].effects[0].id == fx2);
    REQUIRE(sAfterReorder.tracks[0].effects[1].id == fx1);
    requireUndoRedoRoundTrip(f.bus, sBeforeReorder, sAfterReorder);
    REQUIRE(f.bus.execute(ReorderEffectCommand{f.trackA, fx2, 2}).error->code == ErrorCode::OutOfRange);

    // Set effect params (and partial failure must not mutate anything)
    const auto sBeforeParams = f.bus.snapshot();
    REQUIRE(
        f.bus.execute(SetEffectParamsCommand{f.trackA, fx1, {{"lowGainDb", 3.0}, {"highGainDb", 999.0}}}).error->code ==
        ErrorCode::OutOfRange);
    REQUIRE(f.bus.snapshot() == sBeforeParams);
    REQUIRE(f.bus.execute(SetEffectParamsCommand{f.trackA, fx1, {}}).error->code == ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(SetEffectParamsCommand{f.trackA, fx1, {{"lowGainDb", 3.0}, {"highGainDb", -2.5}}}).ok);
    const auto sAfterParams = f.bus.snapshot();
    REQUIRE(sAfterParams.tracks[0].effects[1].params.at("lowGainDb") == 3.0);
    REQUIRE(sAfterParams.tracks[0].effects[1].params.at("highGainDb") == -2.5);
    requireUndoRedoRoundTrip(f.bus, sBeforeParams, sAfterParams);

    // Remove effect
    const auto sBeforeRm = f.bus.snapshot();
    REQUIRE(f.bus.execute(RemoveEffectCommand{f.trackA, fx1}).ok);
    const auto sAfterRm = f.bus.snapshot();
    REQUIRE(sAfterRm.tracks[0].effects.size() == 1);
    requireUndoRedoRoundTrip(f.bus, sBeforeRm, sAfterRm);

    // Undo all three additions back to s0
    REQUIRE(f.bus.undo().ok); // remove
    REQUIRE(f.bus.undo().ok); // params
    REQUIRE(f.bus.undo().ok); // reorder
    REQUIRE(f.bus.undo().ok); // limiter
    REQUIRE(f.bus.undo().ok); // fx2
    REQUIRE(f.bus.undo().ok); // fx1
    REQUIRE(f.bus.snapshot() == s0);
}

TEST_CASE("Tempo and BPM change preserve clip startBeat and lengthSamples", "[command_bus]")
{
    Fixture f;
    const auto sBefore = f.bus.snapshot();
    const auto origStart = sBefore.tracks[0].clips[0].startBeat;
    const auto origLen = sBefore.tracks[0].clips[0].lengthSamples;

    REQUIRE(f.bus.execute(SetProjectTempoCommand{90.0}).ok);
    const auto sAfter = f.bus.snapshot();
    REQUIRE(sAfter.tempo.bpm == 90.0);
    REQUIRE(sAfter.tracks[0].clips[0].startBeat == origStart);
    REQUIRE(sAfter.tracks[0].clips[0].lengthSamples == origLen);

    // Duration in beats changes with BPM even though lengthSamples is unchanged.
    const auto beatsAt120 = samplesToBeats(origLen, 48000, 120.0);
    const auto beatsAt90 = samplesToBeats(origLen, 48000, 90.0);
    REQUIRE(beatsAt120.has_value());
    REQUIRE(beatsAt90.has_value());
    REQUIRE(*beatsAt120 == Catch::Approx(8.0));
    REQUIRE(*beatsAt90 == Catch::Approx(6.0));
    requireUndoRedoRoundTrip(f.bus, sBefore, sAfter);

    REQUIRE(f.bus.execute(SetProjectTempoCommand{19.9}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetProjectTempoCommand{300.1}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetProjectTempoCommand{kNaN}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetProjectTempoCommand{kInf}).error->code == ErrorCode::OutOfRange);

    const auto sSig0 = f.bus.snapshot();
    REQUIRE(f.bus.execute(SetTimeSignatureCommand{6, 8}).ok);
    requireUndoRedoRoundTrip(f.bus, sSig0, f.bus.snapshot());
    REQUIRE(f.bus.execute(SetTimeSignatureCommand{0, 4}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetTimeSignatureCommand{33, 4}).error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.execute(SetTimeSignatureCommand{4, 3}).error->code == ErrorCode::InvalidValue);
    REQUIRE(f.bus.execute(SetTimeSignatureCommand{4, 64}).error->code == ErrorCode::InvalidValue);
}

TEST_CASE("Atomic command groups roll back cleanly and preserve redo stack", "[command_bus]")
{
    Fixture f;
    // Create a redo entry first.
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -2.0}).ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.canRedo());

    const auto sBefore = f.bus.snapshot();
    const auto revBefore = f.bus.revision();
    int notifications = 0;
    const auto token = f.bus.addObserver([&](const ChangeEvent &) { ++notifications; });

    // Empty group rejected.
    REQUIRE(f.bus.executeGroup("Empty", {}).error->code == ErrorCode::EmptyGroup);
    REQUIRE(f.bus.canRedo());
    REQUIRE(notifications == 0);

    // Group where the 3rd command fails must touch nothing (including redo stack).
    const auto newTrack = generateId();
    const auto badGroup =
        f.bus.executeGroup("Failing AI batch", {AddTrackCommand{newTrack, "Vocals"}, SetVolumeCommand{newTrack, -4.0},
                                                SetVolumeCommand{f.trackA, 999.0}});
    REQUIRE_FALSE(badGroup.ok);
    REQUIRE(badGroup.error->code == ErrorCode::OutOfRange);
    REQUIRE(f.bus.snapshot() == sBefore);
    REQUIRE(f.bus.revision() == revBefore);
    REQUIRE(f.bus.canRedo());
    REQUIRE(notifications == 0);

    // Valid group becomes one undo step and emits one notification.
    const auto fxId = generateId();
    const auto okGroup =
        f.bus.executeGroup("Valid AI batch", {AddTrackCommand{newTrack, "Vocals"}, SetVolumeCommand{newTrack, -3.5},
                                              AddEffectCommand{fxId, newTrack, "reverb", {{"wetMix", 0.3}}}});
    REQUIRE(okGroup.ok);
    REQUIRE_FALSE(f.bus.canRedo());
    REQUIRE(notifications == 1);
    REQUIRE(f.bus.revision() == revBefore + 1);
    const auto sAfter = f.bus.snapshot();
    REQUIRE(sAfter.tracks.size() == 3);
    REQUIRE(sAfter.tracks[2].mixer.volumeDb == -3.5);
    REQUIRE(sAfter.tracks[2].effects.size() == 1);

    requireUndoRedoRoundTrip(f.bus, sBefore, sAfter);
    f.bus.removeObserver(token);
}

TEST_CASE("Explicit drag transaction coalesces edits without timing dependency", "[command_bus]")
{
    Fixture f;
    const auto sBefore = f.bus.snapshot();
    int notifications = 0;
    std::uint64_t lastRev = f.bus.revision();
    const auto token = f.bus.addObserver([&](const ChangeEvent &e) {
        REQUIRE(e.revision == lastRev + 1);
        lastRev = e.revision;
        ++notifications;
    });

    REQUIRE(f.bus.commitTransaction().error->code == ErrorCode::NoActiveGroup);

    {
        ScopedTransaction drag(f.bus, "Drag volume");
        REQUIRE(drag);
        REQUIRE(f.bus.hasActiveTransaction());
        REQUIRE(f.bus.beginTransaction("Nested").error->code == ErrorCode::GroupAlreadyActive);
        REQUIRE(f.bus.executeGroup("Nested", {SetVolumeCommand{f.trackA, -1.0}}).error->code ==
                ErrorCode::GroupAlreadyActive);

        for (int i = 1; i <= 10; ++i)
        {
            REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -static_cast<double>(i)}).ok);
        }
        // Invalid command during drag does not abort or corrupt the drag.
        REQUIRE_FALSE(f.bus.execute(SetVolumeCommand{f.trackA, kNaN}).ok);
        REQUIRE(f.bus.snapshot().tracks[0].mixer.volumeDb == -10.0);
    }

    REQUIRE_FALSE(f.bus.hasActiveTransaction());
    REQUIRE(notifications == 10);
    const auto sAfterDrag = f.bus.snapshot();
    REQUIRE(sAfterDrag.tracks[0].mixer.volumeDb == -10.0);

    // One undo reverts all 10 drag updates.
    requireUndoRedoRoundTrip(f.bus, sBefore, sAfterDrag);

    // Next edit after commit starts a separate undo step immediately.
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -11.0}).ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.snapshot() == sAfterDrag);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.snapshot() == sBefore);

    f.bus.removeObserver(token);
}

TEST_CASE("Observer re-entrancy is rejected and subscription changes are safe", "[command_bus]")
{
    Fixture f;
    const auto s0 = f.bus.snapshot();
    CommandResult nestedExec{};
    CommandResult nestedGroup{};
    CommandResult nestedUndo{};
    CommandResult nestedRedo{};
    CommandResult nestedBegin{};
    CommandResult nestedCommit{};
    bool secondaryCalled = false;
    ObserverToken token1 = 0;
    ObserverToken token2 = 0;

    token1 = f.bus.addObserver([&](const ChangeEvent &) {
        nestedExec = f.bus.execute(SetVolumeCommand{f.trackA, -9.0});
        nestedGroup = f.bus.executeGroup("x", {SetVolumeCommand{f.trackA, -9.0}});
        nestedUndo = f.bus.undo();
        nestedRedo = f.bus.redo();
        nestedBegin = f.bus.beginTransaction("t");
        nestedCommit = f.bus.commitTransaction();
        // Safe reads and subscription edits during notification.
        REQUIRE(f.bus.snapshot().tracks[0].mixer.volumeDb == -3.0);
        REQUIRE(f.bus.canUndo());
        f.bus.removeObserver(token1);
        token2 = f.bus.addObserver([&](const ChangeEvent &) { secondaryCalled = true; });
    });

    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -3.0}).ok);
    REQUIRE(nestedExec.error->code == ErrorCode::ReentrancyNotAllowed);
    REQUIRE(nestedGroup.error->code == ErrorCode::ReentrancyNotAllowed);
    REQUIRE(nestedUndo.error->code == ErrorCode::ReentrancyNotAllowed);
    REQUIRE(nestedRedo.error->code == ErrorCode::ReentrancyNotAllowed);
    REQUIRE(nestedBegin.error->code == ErrorCode::ReentrancyNotAllowed);
    REQUIRE(nestedCommit.error->code == ErrorCode::ReentrancyNotAllowed);
    REQUIRE_FALSE(secondaryCalled); // Added during notification; fires on next mutation.
    REQUIRE(f.bus.snapshot().tracks[0].mixer.volumeDb == -3.0);

    REQUIRE(f.bus.undo().ok);
    REQUIRE(secondaryCalled);
    REQUIRE(f.bus.snapshot() == s0);
    f.bus.removeObserver(token2);
}

TEST_CASE("Removing an observer during notification prevents calling it in the same pass", "[command_bus]")
{
    Fixture f;
    bool bCalled = false;
    bool cCalled = false;
    bool selfDestroyedWhileRunning = false;
    bool selfStillRunning = false;
    ObserverToken tokenA = 0;
    ObserverToken tokenB = 0;
    ObserverToken tokenC = 0;

    struct SelfTracker
    {
        bool &stillRunning;
        bool &destroyedWhileRunning;
        ~SelfTracker()
        {
            if (stillRunning)
                destroyedWhileRunning = true;
        }
    };
    auto tracker = std::make_shared<SelfTracker>(SelfTracker{selfStillRunning, selfDestroyedWhileRunning});

    tokenA = f.bus.addObserver([&, tracker](const ChangeEvent &) {
        selfStillRunning = true;
        f.bus.removeObserver(tokenB);
        f.bus.removeObserver(tokenA);
        tokenC = f.bus.addObserver([&](const ChangeEvent &) { cCalled = true; });
        selfStillRunning = false;
    });
    tokenB = f.bus.addObserver([&](const ChangeEvent &) { bCalled = true; });
    tracker.reset();

    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -3.0}).ok);
    REQUIRE_FALSE(bCalled);
    REQUIRE_FALSE(cCalled);
    REQUIRE_FALSE(selfDestroyedWhileRunning);

    // On the next notification, only C runs.
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -4.0}).ok);
    REQUIRE_FALSE(bCalled);
    REQUIRE(cCalled);
    f.bus.removeObserver(tokenC);
}

TEST_CASE("Free-text fields reject invalid UTF-8 and round-trip valid UTF-8", "[command_bus]")
{
    Fixture f;
    // Create a redo step to confirm rejected UTF-8 commands never clear redo history.
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -2.0}).ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.canRedo());

    const auto before = f.bus.snapshot();
    const auto revBefore = f.bus.revision();

    const std::vector<std::string> invalidStrings = {
        std::string("ab\xFF\xFE"
                    "c"),                // invalid bytes
        std::string("\x80"),             // stray continuation byte
        std::string("\xC3"),             // truncated 2-byte sequence
        std::string("\xE2\x82"),         // truncated 3-byte sequence
        std::string("\xF0\x9F\x98"),     // truncated 4-byte sequence
        std::string("\xC0\xAF"),         // overlong 2-byte '/'
        std::string("\xE0\x80\xAF"),     // overlong 3-byte '/'
        std::string("\xF0\x80\x80\xAF"), // overlong 4-byte '/'
        std::string("\xED\xA0\x80"),     // UTF-16 high surrogate U+D800
        std::string("\xED\xBF\xBF"),     // UTF-16 low surrogate U+DFFF
        std::string("\xF4\x90\x80\x80"), // above U+10FFFF (U+110000)
        std::string("\xF5\x80\x80\x80"), // invalid leading byte > 0xF4
    };

    for (const auto &bad : invalidStrings)
    {
        INFO("invalid UTF-8 length=" << bad.size());
        ProjectInit init{generateId(), bad, 48000, 120.0, {4, 4}};
        auto badProject = CommandBus::create(init);
        REQUIRE_FALSE(badProject);
        REQUIRE(badProject.error->code == ErrorCode::InvalidValue);

        REQUIRE(f.bus.execute(AddTrackCommand{generateId(), bad}).error->code == ErrorCode::InvalidValue);
        REQUIRE(f.bus.execute(RenameTrackCommand{f.trackA, bad}).error->code == ErrorCode::InvalidValue);
        REQUIRE(f.bus.execute(AddBusCommand{generateId(), bad}).error->code == ErrorCode::InvalidValue);
        REQUIRE(f.bus.execute(ImportMediaCommand{generateId(), bad, "sha256:ok", 48000}).error->code ==
                ErrorCode::InvalidValue);
        REQUIRE(f.bus.execute(ImportMediaCommand{generateId(), "media/ok.wav", bad, 48000}).error->code ==
                ErrorCode::InvalidValue);
    }

    REQUIRE(f.bus.snapshot() == before);
    REQUIRE(f.bus.revision() == revBefore);
    REQUIRE(f.bus.canRedo());

    // Valid UTF-8 with accents and emoji round-trips cleanly.
    const std::string accented = "Faixa \xC3\xA1\xC3\xA9\xC3\xAD\xC3\xB3\xC3\xBA \xC3\xA7 "
                                 "\xF0\x9F\xA5\x81";                    // "Faixa áéíóú ç 🥁"
    const std::string busName = "\xC3\x93rg\xC3\xA3o \xF0\x9F\x8E\xB5"; // "Órgão 🎵"
    const std::string mediaPath = "media/bateria_\xC3\xA7\xC3\xA3o_\xF0\x9F\x94\x8A.flac";
    const std::string mediaHash = "sha256:caf\xC3\xA9";

    auto okProject = CommandBus::create({generateId(), accented, 48000, 120.0, {4, 4}});
    REQUIRE(okProject);
    REQUIRE(okProject.bus->snapshot().name == accented);

    const auto busId = generateId();
    const auto mediaId = generateId();
    REQUIRE(f.bus.execute(RenameTrackCommand{f.trackA, accented}).ok);
    REQUIRE(f.bus.execute(AddBusCommand{busId, busName}).ok);
    REQUIRE(f.bus.execute(ImportMediaCommand{mediaId, mediaPath, mediaHash, 48000}).ok);

    const auto after = f.bus.snapshot();
    REQUIRE(after.tracks[0].name == accented);
    REQUIRE(after.buses[0].name == busName);
    REQUIRE(after.media.back().path == mediaPath);
    REQUIRE(after.media.back().hash == mediaHash);
}

TEST_CASE("Stored fades are preserved when split, trim or BPM change shorten a clip", "[command_bus]")
{
    Fixture f;
    // clip1: startBeat=4.0, lengthSamples=192000 (8 beats @ 120 BPM).
    REQUIRE(f.bus.execute(SetClipFadesCommand{f.clip1, 3.0, 4.0}).ok);

    // Split at beat 5.0 -> left clip is 1 beat long, keeps fadeInBeats=3.0.
    const auto rightId = generateId();
    const auto beforeSplit = f.bus.snapshot();
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, rightId, 5.0}).ok);
    const auto afterSplit = f.bus.snapshot();
    REQUIRE(afterSplit.tracks[0].clips[0].lengthSamples == 24000);
    REQUIRE(afterSplit.tracks[0].clips[0].fadeInBeats == 3.0);
    REQUIRE(afterSplit.tracks[0].clips[0].fadeOutBeats == 0.0);
    REQUIRE(afterSplit.tracks[0].clips[1].fadeInBeats == 0.0);
    REQUIRE(afterSplit.tracks[0].clips[1].fadeOutBeats == 4.0);
    requireUndoRedoRoundTrip(f.bus, beforeSplit, afterSplit);

    // Trim left clip to 0.5 beat (12000 samples @ 120 BPM) -> fadeInBeats=3.0 stays stored.
    const auto beforeTrim = f.bus.snapshot();
    REQUIRE(f.bus.execute(TrimClipCommand{f.clip1, 4.0, 0, 12000}).ok);
    const auto afterTrim = f.bus.snapshot();
    REQUIRE(afterTrim.tracks[0].clips[0].lengthSamples == 12000);
    REQUIRE(afterTrim.tracks[0].clips[0].fadeInBeats == 3.0);
    requireUndoRedoRoundTrip(f.bus, beforeTrim, afterTrim);

    // Lower BPM to 60 -> right clip shortens in beats (7 -> 3.5), fadeOutBeats=4.0 stays stored.
    const auto beforeBpm = f.bus.snapshot();
    REQUIRE(f.bus.execute(SetProjectTempoCommand{60.0}).ok);
    const auto afterBpm = f.bus.snapshot();
    REQUIRE(afterBpm.tracks[0].clips[1].fadeOutBeats == 4.0);
    const auto rightBeatsAt60 = samplesToBeats(afterBpm.tracks[0].clips[1].lengthSamples, 48000, 60.0);
    REQUIRE(rightBeatsAt60.has_value());
    REQUIRE(*rightBeatsAt60 < afterBpm.tracks[0].clips[1].fadeOutBeats);
    requireUndoRedoRoundTrip(f.bus, beforeBpm, afterBpm);
}

TEST_CASE("Undo history is unlimited past JUCE default transaction and unit limits", "[command_bus]")
{
    CommandBus bus;
    const auto trackId = makeTestUuid(1);
    REQUIRE(bus.execute(AddTrackCommand{trackId, "Long Undo Track"}).ok);
    const auto initial = bus.snapshot();

    // JUCE UndoManager defaults to 30000 units and 30 minimum transactions.
    // Each ValueTree SetPropertyAction reports sizeof(*this) units (dozens of bytes on 64-bit),
    // so 1200 distinct rename transactions exceed both default limits by a wide margin.
    constexpr int kSteps = 1200;
    for (int i = 1; i <= kSteps; ++i)
    {
        REQUIRE(bus.execute(RenameTrackCommand{trackId, "Track " + std::to_string(i)}).ok);
    }
    const auto finalSnap = bus.snapshot();

    for (int i = kSteps; i >= 1; --i)
    {
        REQUIRE(bus.canUndo());
        REQUIRE(bus.undo().ok);
    }
    REQUIRE(bus.snapshot() == initial);

    for (int i = 1; i <= kSteps; ++i)
    {
        REQUIRE(bus.canRedo());
        REQUIRE(bus.redo().ok);
    }
    REQUIRE(bus.snapshot() == finalSnap);
}

TEST_CASE("Double quantization keeps ValueTree undo/redo exact for near-equal values", "[command_bus]")
{
    SECTION("Group setting master volume to 1.0 then 1e-16 restores exact 0.0 on undo")
    {
        CommandBus bus;
        const auto s0 = bus.snapshot();
        REQUIRE(s0.master.volumeDb == 0.0);
        const auto res = bus.executeGroup("Near-zero volume", {SetVolumeCommand{std::string(kMasterOutputId), 1.0},
                                                               SetVolumeCommand{std::string(kMasterOutputId), 1e-16}});
        REQUIRE(res.ok);
        REQUIRE(bus.canUndo());
        REQUIRE(bus.undo().ok);
        REQUIRE(bus.snapshot().master.volumeDb == 0.0);
        REQUIRE(bus.snapshot() == s0);
    }

    SECTION("Add track, undo, then SetVolume(master, 1e-16) stays a no-op with aligned redo and affectedIds")
    {
        CommandBus bus;
        const auto trackId = generateId();
        REQUIRE(bus.execute(AddTrackCommand{trackId, "Track 1"}).ok);
        const auto afterAdd = bus.snapshot();
        REQUIRE(bus.undo().ok);
        const auto revAfterUndo = bus.revision();
        REQUIRE(bus.canRedo());

        std::vector<Id> redoAffected;
        const auto token = bus.addObserver([&](const ChangeEvent &e) { redoAffected = e.affectedIds; });

        REQUIRE(bus.execute(SetVolumeCommand{std::string(kMasterOutputId), 1e-16}).ok);
        REQUIRE(bus.revision() == revAfterUndo);
        REQUIRE(bus.canRedo());
        REQUIRE(bus.snapshot().master.volumeDb == 0.0);

        REQUIRE(bus.redo().ok);
        REQUIRE(bus.snapshot() == afterAdd);
        REQUIRE(std::find(redoAffected.begin(), redoAffected.end(), trackId) != redoAffected.end());
        bus.removeObserver(token);
    }

    SECTION("nextafter(0.1) around an existing value is treated as equal and never desyncs undo/redo")
    {
        CommandBus bus;
        REQUIRE(bus.execute(SetVolumeCommand{std::string(kMasterOutputId), 0.1}).ok);
        REQUIRE(bus.execute(SetVolumeCommand{std::string(kMasterOutputId), -2.0}).ok);
        REQUIRE(bus.undo().ok);
        REQUIRE(bus.canRedo());
        const auto revBefore = bus.revision();

        const double almostPointOneUp = std::nextafter(0.1, 1.0);
        const double almostPointOneDown = std::nextafter(0.1, 0.0);
        REQUIRE(bus.execute(SetVolumeCommand{std::string(kMasterOutputId), almostPointOneUp}).ok);
        REQUIRE(bus.execute(SetVolumeCommand{std::string(kMasterOutputId), almostPointOneDown}).ok);
        REQUIRE(bus.revision() == revBefore);
        REQUIRE(bus.canRedo());

        // Group ending at nextafter(0.1) restores exact 0.1 on undo.
        const auto beforeGroup = bus.snapshot();
        REQUIRE(bus.executeGroup("Near 0.1", {SetVolumeCommand{std::string(kMasterOutputId), 1.0},
                                              SetVolumeCommand{std::string(kMasterOutputId), almostPointOneUp}})
                    .ok);
        REQUIRE(bus.snapshot().master.volumeDb == 0.1);
        REQUIRE(bus.canUndo());
        REQUIRE(bus.undo().ok);
        REQUIRE(bus.snapshot() == beforeGroup);
    }

    SECTION("Quantization applies to all model doubles, normalizes -0.0, and preserves huge values")
    {
        auto created = CommandBus::create({generateId(), "Quantized", 48000, std::nextafter(120.0, 121.0), {4, 4}});
        REQUIRE(created);
        auto &bus = *created.bus;
        REQUIRE(bus.snapshot().tempo.bpm == 120.0);

        const auto rev0 = bus.revision();
        REQUIRE(bus.execute(SetProjectTempoCommand{std::nextafter(120.0, 119.0)}).ok);
        REQUIRE(bus.revision() == rev0);

        const auto trackId = generateId();
        const auto mediaId = generateId();
        const auto clipId = generateId();
        const auto fxId = generateId();
        REQUIRE(bus.execute(AddTrackCommand{trackId, "T"}).ok);
        REQUIRE(bus.execute(ImportMediaCommand{mediaId, "a.wav", "", 480000}).ok);
        REQUIRE(bus.execute(CreateClipCommand{clipId, trackId, mediaId, 1e-16, 0, 48000, 1e-16, -0.0}).ok);
        const auto snapClip = bus.snapshot();
        REQUIRE(snapClip.tracks[0].clips[0].startBeat == 0.0);
        REQUIRE(!std::signbit(snapClip.tracks[0].clips[0].startBeat));
        REQUIRE(snapClip.tracks[0].clips[0].fadeInBeats == 0.0);
        REQUIRE(snapClip.tracks[0].clips[0].fadeOutBeats == 0.0);
        REQUIRE(!std::signbit(snapClip.tracks[0].clips[0].fadeOutBeats));

        const auto revAfterClip = bus.revision();
        REQUIRE(bus.execute(SetPanCommand{trackId, -1e-16}).ok);
        REQUIRE(bus.revision() == revAfterClip);
        REQUIRE(!std::signbit(bus.snapshot().tracks[0].mixer.pan));

        REQUIRE(bus.execute(AddEffectCommand{fxId, trackId, "reverb", {{"wetMix", std::nextafter(0.5, 1.0)}}}).ok);
        REQUIRE(bus.snapshot().tracks[0].effects[0].params.at("wetMix") == 0.5);
        const auto revAfterFx = bus.revision();
        REQUIRE(bus.execute(SetEffectParamsCommand{trackId, fxId, {{"wetMix", std::nextafter(0.5, 1.0)}}}).ok);
        REQUIRE(bus.revision() == revAfterFx);

        // Huge beat positions (where double step > 1e-9) must not overflow or lose precision.
        const double hugeBeat = 1e12;
        const auto beforeHuge = bus.snapshot();
        REQUIRE(bus.execute(MoveClipCommand{clipId, trackId, hugeBeat}).ok);
        REQUIRE(bus.snapshot().tracks[0].clips[0].startBeat == hugeBeat);
        requireUndoRedoRoundTrip(bus, beforeHuge, bus.snapshot());
        REQUIRE(quantizeDouble(1e300) == 1e300);

        // Min/max bounds and 1e-9 grid steps remain valid and round-trip cleanly through undo/redo.
        REQUIRE(quantizeDouble(kMinBpm) == kMinBpm);
        REQUIRE(quantizeDouble(kMaxBpm) == kMaxBpm);
        REQUIRE(quantizeDouble(kMinVolumeDb) == kMinVolumeDb);
        REQUIRE(quantizeDouble(kMaxVolumeDb) == kMaxVolumeDb);
        REQUIRE(quantizeDouble(kMinPan) == kMinPan);
        REQUIRE(quantizeDouble(kMaxPan) == kMaxPan);
        for (const auto &spec : effectTypes())
        {
            for (const auto &param : spec.params)
            {
                REQUIRE(quantizeDouble(param.minValue) == param.minValue);
                REQUIRE(quantizeDouble(param.maxValue) == param.maxValue);
                REQUIRE(quantizeDouble(param.defaultValue) == param.defaultValue);
            }
        }

        const auto beforeTiny = bus.snapshot();
        REQUIRE(bus.executeGroup("Tiny step", {SetVolumeCommand{std::string(kMasterOutputId), 1.0},
                                               SetVolumeCommand{std::string(kMasterOutputId), 1e-9}})
                    .ok);
        REQUIRE(bus.snapshot().master.volumeDb == 1e-9);
        requireUndoRedoRoundTrip(bus, beforeTiny, bus.snapshot());
    }
}

TEST_CASE("Successive clip splits stay aligned with direct split samples", "[command_bus]")
{
    SECTION("Two splits at 0.25 and 0.5 match direct split at 0.5 at 48 kHz / 123 BPM")
    {
        auto makeBus = []() {
            auto created = CommandBus::create({generateId(), "SplitDrift", 48000, 123.0, {4, 4}});
            REQUIRE(created);
            auto bus = std::move(created.bus);
            const auto trackId = generateId();
            const auto mediaId = generateId();
            const auto clipId = generateId();
            REQUIRE(bus->execute(AddTrackCommand{trackId, "T"}).ok);
            REQUIRE(bus->execute(ImportMediaCommand{mediaId, "a.wav", "", 24000}).ok);
            REQUIRE(bus->execute(CreateClipCommand{clipId, trackId, mediaId, 0.0, 0, 24000, 0.0, 0.0}).ok);
            return std::make_pair(std::move(bus), clipId);
        };

        auto [directBus, directClip] = makeBus();
        const auto directRight = generateId();
        REQUIRE(directBus->execute(SplitClipCommand{directClip, directRight, 0.5}).ok);
        const auto directOffset = directBus->snapshot().tracks[0].clips[1].sourceOffsetSamples;
        REQUIRE(directOffset == 11707);

        auto [chainedBus, chainedClip] = makeBus();
        const auto right1 = generateId();
        const auto right2 = generateId();
        REQUIRE(chainedBus->execute(SplitClipCommand{chainedClip, right1, 0.25}).ok);
        const auto right1Start = chainedBus->snapshot().tracks[0].clips[1].startBeat;
        const double halfSampleBeats = 0.5 / 48000.0 * (123.0 / 60.0);
        REQUIRE(std::abs(right1Start - 0.25) <= halfSampleBeats);
        REQUIRE(chainedBus->execute(SplitClipCommand{right1, right2, 0.5}).ok);
        const auto chainedOffset = chainedBus->snapshot().tracks[0].clips[2].sourceOffsetSamples;
        REQUIRE(chainedOffset == directOffset);
    }

    SECTION("64 successive grid splits at 48 kHz / 123 BPM stay within 1 sample of direct split")
    {
        constexpr int kSplits = 64;
        constexpr double kStep = 0.25;
        constexpr std::int64_t kClipSamples = 4800000; // > 200 beats @ 123 BPM

        auto created = CommandBus::create({generateId(), "GridSplits", 48000, 123.0, {4, 4}});
        REQUIRE(created);
        auto &bus = *created.bus;
        const auto trackId = generateId();
        const auto mediaId = generateId();
        const auto baseClipId = generateId();
        REQUIRE(bus.execute(AddTrackCommand{trackId, "T"}).ok);
        REQUIRE(bus.execute(ImportMediaCommand{mediaId, "long.wav", "", kClipSamples}).ok);
        REQUIRE(bus.execute(CreateClipCommand{baseClipId, trackId, mediaId, 0.0, 0, kClipSamples, 0.0, 0.0}).ok);

        Id currentClip = baseClipId;
        for (int k = 1; k <= kSplits; ++k)
        {
            const double splitBeat = static_cast<double>(k) * kStep;
            const auto nextClip = generateId();
            REQUIRE(bus.execute(SplitClipCommand{currentClip, nextClip, splitBeat}).ok);

            const auto snap = bus.snapshot();
            const auto &rightClip = snap.tracks[0].clips.back();
            REQUIRE(rightClip.id == nextClip);

            const long double exactSamples = static_cast<long double>(splitBeat) * (60.0L / 123.0L) * 48000.0L;
            const auto directOffset = static_cast<std::int64_t>(std::round(exactSamples));
            const auto drift = std::abs(rightClip.sourceOffsetSamples - directOffset);
            INFO("split k=" << k << " chained=" << rightClip.sourceOffsetSamples << " direct=" << directOffset);
            REQUIRE(drift <= 1);
            currentClip = nextClip;
        }
    }
}

TEST_CASE("Clip speeds that are not finite or are out of range change nothing", "[command_bus]")
{
    Fixture f;
    const auto before = f.bus.snapshot();
    const auto revision = f.bus.revision();
    for (const double speed :
         {kNaN, kInf, -kInf, 0.0, -1.0, std::nextafter(kMinClipSpeed, 0.0), std::nextafter(kMaxClipSpeed, 2.0)})
    {
        CAPTURE(speed);
        CHECK(f.bus.execute(SetClipSpeedCommand{f.clip1, speed}).error->code == ErrorCode::OutOfRange);
        CHECK(
            f.bus.execute(CreateClipCommand{generateId(), f.trackA, f.mediaId, 0, 0, 48000, 0, 0, speed}).error->code ==
            ErrorCode::OutOfRange);
        auto broken = before;
        broken.tracks[0].clips[0].speed = speed;
        CHECK(CommandBus::fromSnapshot(broken).error->code == ErrorCode::OutOfRange);
    }
    CHECK(f.bus.execute(SetClipSpeedCommand{"clip", 1.25}).error->code == ErrorCode::InvalidId);
    CHECK(f.bus.execute(SetClipSpeedCommand{generateId(), 1.25}).error->code == ErrorCode::NotFound);
    CHECK(f.bus.snapshot() == before);
    CHECK(f.bus.revision() == revision);

    REQUIRE(f.bus.execute(SetClipSpeedCommand{f.clip1, kMinClipSpeed}).ok);
    CHECK(f.bus.snapshot().tracks[0].clips[0].speed == 0.666666667);
    requireUndoRedoRoundTrip(f.bus, before, f.bus.snapshot());
}

TEST_CASE("Clip pitches out of range change nothing, and a valid one is a step to undo", "[command_bus]")
{
    Fixture f;
    const auto before = f.bus.snapshot();
    for (const int semitones :
         {std::numeric_limits<int>::min(), kMinClipPitchSemitones - 1, kMaxClipPitchSemitones + 1})
    {
        CAPTURE(semitones);
        CHECK(f.bus.execute(SetClipPitchCommand{f.clip1, semitones}).error->code == ErrorCode::OutOfRange);
        auto broken = before;
        broken.tracks[0].clips[0].pitchSemitones = semitones;
        CHECK(CommandBus::fromSnapshot(broken).error->code == ErrorCode::OutOfRange);
    }
    CHECK(f.bus.execute(SetClipPitchCommand{"clip", 1}).error->code == ErrorCode::InvalidId);
    CHECK(f.bus.execute(SetClipPitchCommand{generateId(), 1}).error->code == ErrorCode::NotFound);
    CHECK(f.bus.snapshot() == before);

    REQUIRE(f.bus.execute(SetClipPitchCommand{f.clip1, kMinClipPitchSemitones}).ok);
    CHECK(f.bus.snapshot().tracks[0].clips[0].pitchSemitones == kMinClipPitchSemitones);
    requireUndoRedoRoundTrip(f.bus, before, f.bus.snapshot());
}

TEST_CASE("Clip stem levels validate, ignore no-ops, and undo and redo", "[command_bus]")
{
    Fixture f;
    const auto before = f.bus.snapshot();
    const auto startRevision = f.bus.revision();
    const auto startCanUndo = f.bus.canUndo();
    constexpr std::int64_t kMediaDuration = 480000;

    // Invalid clip ids and missing clip.
    CHECK(f.bus.execute(SetClipStemLevelsCommand{"clip", {{"drums", {{0, -6.0}}}}}).error->code ==
          ErrorCode::InvalidId);
    CHECK(f.bus.execute(SetClipStemLevelsCommand{generateId(), {{"drums", {{0, -6.0}}}}}).error->code ==
          ErrorCode::NotFound);

    const auto checkRejected = [&](const StemLevels &levels, ErrorCode expected) {
        CHECK(f.bus.execute(SetClipStemLevelsCommand{f.clip1, levels}).error->code == expected);
        auto broken = before;
        broken.tracks[0].clips[0].stemLevels = levels;
        CHECK(CommandBus::fromSnapshot(broken).error->code == expected);
    };

    // Unknown part name.
    checkRejected({{"guitar", {{0, -6.0}}}}, ErrorCode::InvalidValue);
    // Samples outside the media range [0, durationSamples].
    checkRejected({{"drums", {{-1, 0.0}}}}, ErrorCode::OutOfRange);
    checkRejected({{"drums", {{kMediaDuration + 1, 0.0}}}}, ErrorCode::OutOfRange);
    // Out-of-order and duplicate samples.
    checkRejected({{"drums", {{2000, -6.0}, {1000, 0.0}}}}, ErrorCode::InvalidValue);
    checkRejected({{"drums", {{1000, 0.0}, {1000, -6.0}}}}, ErrorCode::InvalidValue);
    // Non-finite and out-of-range dB values.
    for (const double db : {kNaN, kInf, -kInf, kMinVolumeDb - 1.0, kMaxVolumeDb + 1.0})
    {
        CAPTURE(db);
        checkRejected({{"vocals", {{0, db}}}}, ErrorCode::OutOfRange);
    }
    // Too many points in one part.
    std::vector<StemLevelPoint> tooMany;
    tooMany.reserve(kMaxStemLevelPointsPerStem + 1);
    for (std::size_t i = 0; i <= kMaxStemLevelPointsPerStem; ++i)
        tooMany.push_back({static_cast<std::int64_t>(i), 0.0});
    checkRejected({{"bass", std::move(tooMany)}}, ErrorCode::OutOfRange);

    CHECK(f.bus.snapshot() == before);
    CHECK(f.bus.revision() == startRevision);
    CHECK(f.bus.canUndo() == startCanUndo);

    // Setting empty levels or a part with no points on a clip without stemLevels is a no-op.
    REQUIRE(f.bus.execute(SetClipStemLevelsCommand{f.clip1, {}}).ok);
    REQUIRE(f.bus.execute(SetClipStemLevelsCommand{f.clip1, {{"drums", {}}}}).ok);
    CHECK(f.bus.revision() == startRevision);
    CHECK(f.bus.canUndo() == startCanUndo);

    // Valid edit including silence (-120 dB), boost (+12 dB) and endpoint at mediaDuration.
    const StemLevels levels{{"drums", {{0, 0.0}, {96000, kMinVolumeDb}}},
                            {"vocals", {{48000, kMaxVolumeDb}, {kMediaDuration, -6.5}}}};
    REQUIRE(f.bus.execute(SetClipStemLevelsCommand{f.clip1, levels}).ok);
    const auto after = f.bus.snapshot();
    CHECK(after.tracks[0].clips[0].stemLevels == levels);
    requireUndoRedoRoundTrip(f.bus, before, after);

    // Repeating the same value (including an omitted empty part) creates no undo step.
    const auto revAfter = f.bus.revision();
    auto withEmptyPart = levels;
    withEmptyPart.emplace("other", std::vector<StemLevelPoint>{});
    REQUIRE(f.bus.execute(SetClipStemLevelsCommand{f.clip1, withEmptyPart}).ok);
    CHECK(f.bus.revision() == revAfter);
    CHECK(f.bus.snapshot() == after);

    // Clearing restores the empty state and is undoable.
    REQUIRE(f.bus.execute(SetClipStemLevelsCommand{f.clip1, {}}).ok);
    CHECK(f.bus.snapshot().tracks[0].clips[0].stemLevels.empty());
    requireUndoRedoRoundTrip(f.bus, after, before);
}

TEST_CASE("Trim, split, duplicate, speed and pitch keep stem levels intact at every original sample", "[command_bus]")
{
    auto stemDbAt = [](const StemLevels &levels, const std::string &stem, std::int64_t sample) -> double {
        const auto it = levels.find(stem);
        if (it == levels.end() || it->second.empty())
            return 0.0;
        const auto &pts = it->second;
        if (sample <= pts.front().sample)
            return pts.front().db;
        if (sample >= pts.back().sample)
            return pts.back().db;
        for (std::size_t i = 1; i < pts.size(); ++i)
        {
            if (sample <= pts[i].sample)
            {
                const double t = static_cast<double>(sample - pts[i - 1].sample) /
                                 static_cast<double>(pts[i].sample - pts[i - 1].sample);
                return pts[i - 1].db + t * (pts[i].db - pts[i - 1].db);
            }
        }
        return pts.back().db;
    };

    Fixture f;
    const StemLevels levels{{"drums", {{48000, 0.0}, {144000, kMinVolumeDb}}}, {"vocals", {{96000, -12.0}}}};
    REQUIRE(f.bus.execute(SetClipStemLevelsCommand{f.clip1, levels}).ok);

    // Edits that do not change original sample coordinates or that copy/cut the clip.
    REQUIRE(f.bus.execute(SetProjectTempoCommand{90.0}).ok);
    REQUIRE(f.bus.execute(MoveClipCommand{f.clip1, f.trackA, 8.0}).ok);
    REQUIRE(f.bus.execute(SetClipSpeedCommand{f.clip1, 1.25}).ok);
    REQUIRE(f.bus.execute(SetClipPitchCommand{f.clip1, -1}).ok);
    REQUIRE(f.bus.execute(TrimClipCommand{f.clip1, 8.0, 24000, 144000}).ok);
    const auto copyId = generateId();
    const auto rightId = generateId();
    REQUIRE(f.bus.execute(DuplicateClipCommand{f.clip1, copyId, 24.0, f.trackB}).ok);
    REQUIRE(f.bus.execute(SplitClipCommand{f.clip1, rightId, 9.0}).ok);

    const auto snap = f.bus.snapshot();
    std::vector<Clip> clips;
    for (const auto &track : snap.tracks)
        clips.insert(clips.end(), track.clips.begin(), track.clips.end());
    REQUIRE(clips.size() == 3);
    for (const auto &clip : clips)
    {
        CHECK(clip.stemLevels == levels);
        // Sample start, midpoint and last sample of each resulting clip.
        for (const std::int64_t sample : {clip.sourceOffsetSamples, clip.sourceOffsetSamples + clip.lengthSamples / 2,
                                          clip.sourceOffsetSamples + clip.lengthSamples - 1})
        {
            CHECK(stemDbAt(clip.stemLevels, "drums", sample) == Catch::Approx(stemDbAt(levels, "drums", sample)));
            CHECK(stemDbAt(clip.stemLevels, "vocals", sample) == Catch::Approx(stemDbAt(levels, "vocals", sample)));
            CHECK(stemDbAt(clip.stemLevels, "bass", sample) == 0.0);
        }
    }
}

TEST_CASE("Fades may fill a stretched clip, whatever its edges round to", "[command_bus]")
{
    Fixture f;
    for (const double speed : {0.963480963, 1.25, 1.5})
        for (std::int64_t offset = 0; offset < 20; ++offset)
        {
            CAPTURE(speed, offset);
            const auto id = generateId();
            const auto beats = [&](double extra) { return (1001 / speed + extra) * 120 / (60.0 * 48000); };
            const auto fades = [&](double extra) {
                return SetClipFadesCommand{id, beats(0) / 4, beats(extra) * 3 / 4};
            };
            REQUIRE(f.bus.execute(CreateClipCommand{id, f.trackB, f.mediaId, 0, offset, 1001, 0, 0, speed}).ok);
            CHECK(f.bus.execute(fades(0)).ok);
            CHECK_FALSE(f.bus.execute(fades(3)).ok);
        }
}

TEST_CASE("A cut near the ends of a short clip leaves two parts with sound or is refused", "[command_bus]")
{
    Fixture f;
    int accepted = 0, refused = 0;
    for (const double speed : {kMinClipSpeed, 0.8, 1.0, 1.25, kMaxClipSpeed})
        for (std::int64_t offset = 0; offset < 6; ++offset)
            for (std::int64_t length = 1; length < 8; ++length)
            {
                const auto id = generateId();
                REQUIRE(f.bus.execute(CreateClipCommand{id, f.trackB, f.mediaId, 0, offset, length, 0, 0, speed}).ok);
                const auto before = f.bus.snapshot();
                const auto whole = before.tracks[1].clips[0];
                const auto heard = heardRange(whole);
                for (int cut = 0; cut < 13; ++cut)
                {
                    CAPTURE(speed, offset, length, cut);
                    const auto result = f.bus.execute(SplitClipCommand{id, generateId(), cut / 24000.0});
                    if (!result.ok)
                    {
                        ++refused;
                        REQUIRE(result.error->code == ErrorCode::OutOfRange);
                        REQUIRE(f.bus.snapshot() == before);
                        continue;
                    }
                    ++accepted;
                    const auto after = f.bus.snapshot();
                    const auto &left = after.tracks[1].clips.at(0), &right = after.tracks[1].clips.at(1);
                    REQUIRE(left.lengthSamples > 0);
                    REQUIRE(right.lengthSamples > 0);
                    REQUIRE(heardSample(right.sourceOffsetSamples, speed) > heard.start);
                    REQUIRE(heardSample(right.sourceOffsetSamples, speed) < heard.end);
                    REQUIRE(left.lengthSamples + right.lengthSamples == length);
                    REQUIRE(right.speed == whole.speed);
                    REQUIRE(heardRange(left).start == heard.start);
                    REQUIRE(heardRange(left).end == heardRange(right).start);
                    REQUIRE(heardRange(right).end == heard.end);
                    // No other sample of the original is heard closer to where the cut was asked.
                    const auto miss = [&](std::int64_t source) {
                        return std::abs(heardSample(source, speed) - heard.start - cut);
                    };
                    const auto edge = right.sourceOffsetSamples;
                    REQUIRE(miss(edge) <= std::min(miss(edge - 1), miss(edge + 1)));
                    REQUIRE(startSample(right.startBeat, 48000, 120) == static_cast<double>(heardRange(left).length()));
                    REQUIRE(f.bus.undo().ok);
                    REQUIRE(f.bus.snapshot() == before);
                }
                REQUIRE(f.bus.execute(DeleteClipCommand{id}).ok);
            }
    CHECK(accepted > 500);
    CHECK(refused > 500);
}

TEST_CASE("ScopedTransaction only commits the transaction generation it opened", "[command_bus]")
{
    CommandBus bus;
    const auto s0 = bus.snapshot();

    std::unique_ptr<ScopedTransaction> txA = std::make_unique<ScopedTransaction>(bus, "A");
    REQUIRE(*txA);
    REQUIRE(bus.hasActiveTransaction());
    REQUIRE(bus.execute(SetProjectTempoCommand{130.0}).ok);

    // undo() implicitly closes A.
    REQUIRE(bus.undo().ok);
    REQUIRE_FALSE(bus.hasActiveTransaction());
    REQUIRE(bus.snapshot() == s0);

    // Open transaction B, then destroy A: B must remain active.
    ScopedTransaction txB(bus, "B");
    REQUIRE(txB);
    REQUIRE(bus.hasActiveTransaction());

    txA.reset();
    REQUIRE(bus.hasActiveTransaction());

    // Subsequent edits inside B still coalesce into a single undo step.
    REQUIRE(bus.execute(SetProjectTempoCommand{140.0}).ok);
    REQUIRE(bus.execute(SetProjectTempoCommand{150.0}).ok);
    REQUIRE(bus.snapshot().tempo.bpm == 150.0);

    REQUIRE(bus.commitTransaction().ok);
    REQUIRE_FALSE(bus.hasActiveTransaction());

    REQUIRE(bus.undo().ok);
    REQUIRE(bus.snapshot() == s0);
}

TEST_CASE("ScopedTransaction destroyed by an observer still closes its transaction", "[command_bus]")
{
    CommandBus bus;
    auto tx = std::make_unique<ScopedTransaction>(bus, "Drag");
    REQUIRE(*tx);
    const auto token = bus.addObserver([&](const ChangeEvent &) { tx.reset(); });
    REQUIRE(bus.execute(SetProjectTempoCommand{130.0}).ok);
    REQUIRE_FALSE(bus.hasActiveTransaction());
    bus.removeObserver(token);

    REQUIRE(bus.execute(SetProjectTempoCommand{140.0}).ok);
    REQUIRE(bus.undo().ok);
    REQUIRE(bus.snapshot().tempo.bpm == 130.0);
    REQUIRE(bus.undo().ok);
    REQUIRE(bus.snapshot().tempo.bpm == 120.0);
}

TEST_CASE("Stateful mutable lambda observers retain state across notifications", "[command_bus]")
{
    Fixture f;
    std::vector<int> seenCounts;
    const auto token = f.bus.addObserver([count = 0, &seenCounts](const ChangeEvent &) mutable {
        ++count;
        seenCounts.push_back(count);
    });

    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -1.0}).ok);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -2.0}).ok);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -3.0}).ok);

    REQUIRE(seenCounts == std::vector<int>{1, 2, 3});
    f.bus.removeObserver(token);
}

TEST_CASE("Clip fade validation is order-independent at exact clip duration", "[command_bus]")
{
    CommandBus bus;
    const auto trackId = generateId();
    const auto mediaId = generateId();
    const auto clipId = generateId();
    REQUIRE(bus.execute(AddTrackCommand{trackId, "T"}).ok);
    // 24000 samples @ 48000 Hz, 120 BPM = 0.5 s = exactly 1.0 beat.
    REQUIRE(bus.execute(ImportMediaCommand{mediaId, "one_beat.wav", "", 24000}).ok);
    REQUIRE(bus.execute(CreateClipCommand{clipId, trackId, mediaId, 0.0, 0, 24000, 0.8, 0.2}).ok);

    REQUIRE(bus.execute(SetClipFadesCommand{clipId, 0.2, 0.8}).ok);
    REQUIRE(bus.execute(SetClipFadesCommand{clipId, 0.8, 0.2}).ok);
    REQUIRE(bus.snapshot().tracks[0].clips[0].fadeInBeats == 0.8);
    REQUIRE(bus.snapshot().tracks[0].clips[0].fadeOutBeats == 0.2);

    // Two grid steps past the duration is more than storage rounding can explain.
    REQUIRE(bus.execute(SetClipFadesCommand{clipId, 0.8, 0.2 + 2e-9}).error->code == ErrorCode::OutOfRange);
    REQUIRE(bus.execute(SetClipFadesCommand{clipId, 0.2 + 2e-9, 0.8}).error->code == ErrorCode::OutOfRange);
    REQUIRE(bus.execute(SetClipFadesCommand{clipId, 1.0 + 2e-9, 0.0}).error->code == ErrorCode::OutOfRange);
}

TEST_CASE("Fades that exactly fill a clip are accepted and can be sent back", "[command_bus]")
{
    auto created = CommandBus::create({generateId(), "Fades", 48000, 123.0, {4, 4}});
    REQUIRE(created);
    auto &bus = *created.bus;
    const auto trackId = generateId();
    const auto mediaId = generateId();
    const auto clipId = generateId();
    REQUIRE(bus.execute(AddTrackCommand{trackId, "T"}).ok);
    REQUIRE(bus.execute(ImportMediaCommand{mediaId, "a.wav", "", 24001}).ok);
    REQUIRE(bus.execute(CreateClipCommand{clipId, trackId, mediaId, 0.0, 0, 24001, 0.0, 0.0}).ok);

    // Both fades may round up to the storage grid, ending up to one step past the duration.
    const double duration = 24001.0 / 48000.0 * 123.0 / 60.0;
    for (int i = 0; i <= 1000; ++i)
    {
        const double fadeIn = duration * i / 1000.0;
        INFO("i=" << i);
        REQUIRE(bus.execute(SetClipFadesCommand{clipId, fadeIn, duration - fadeIn}).ok);
        const auto stored = bus.snapshot().tracks[0].clips[0];
        REQUIRE(bus.execute(SetClipFadesCommand{clipId, stored.fadeInBeats, stored.fadeOutBeats}).ok);
    }
}

TEST_CASE("Fade tolerance scales with very long clips", "[command_bus]")
{
    constexpr std::int64_t samples = 480000000001;
    CommandBus bus;
    const auto trackId = generateId();
    const auto mediaId = generateId();
    const auto clipId = generateId();
    REQUIRE(bus.execute(AddTrackCommand{trackId, "T"}).ok);
    REQUIRE(bus.execute(ImportMediaCommand{mediaId, "a.wav", "", samples}).ok);
    REQUIRE(bus.execute(CreateClipCommand{clipId, trackId, mediaId, 0.0, 0, samples, 0.0, 0.0}).ok);
    const double duration = *samplesToBeats(samples, 48000, 120.0);
    for (int i = 0; i <= 1000; ++i)
    {
        const double fadeIn = duration * i / 1000.0;
        INFO("i=" << i);
        REQUIRE(bus.execute(SetClipFadesCommand{clipId, fadeIn, duration - fadeIn}).ok);
    }
}

TEST_CASE("executeGroup and beginTransaction reject invalid UTF-8 and NUL labels", "[command_bus]")
{
    Fixture f;
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -2.0}).ok);
    REQUIRE(f.bus.undo().ok);
    REQUIRE(f.bus.canRedo());

    const auto before = f.bus.snapshot();
    const auto revBefore = f.bus.revision();

    const std::vector<std::string> badLabels = {
        std::string("a\0b", 3),
        std::string("\xFF\xFE"),
        std::string("\xC3"),
        std::string("\xED\xA0\x80"),
    };

    for (const auto &bad : badLabels)
    {
        const auto gRes = f.bus.executeGroup(bad, {SetVolumeCommand{f.trackA, -5.0}});
        REQUIRE_FALSE(gRes.ok);
        REQUIRE(gRes.error->code == ErrorCode::InvalidValue);

        const auto tRes = f.bus.beginTransaction(bad);
        REQUIRE_FALSE(tRes.ok);
        REQUIRE(tRes.error->code == ErrorCode::InvalidValue);
        REQUIRE_FALSE(f.bus.hasActiveTransaction());
    }

    // State, revision, and redo stack must be completely untouched.
    REQUIRE(f.bus.snapshot() == before);
    REQUIRE(f.bus.revision() == revBefore);
    REQUIRE(f.bus.canRedo());

    // Empty label and valid UTF-8 label remain accepted.
    REQUIRE(f.bus.beginTransaction("").ok);
    REQUIRE(f.bus.commitTransaction().ok);
    REQUIRE(f.bus.executeGroup("", {SetVolumeCommand{f.trackA, -4.0}}).ok);
    REQUIRE(f.bus.executeGroup("Ajuste \xC3\xA1udio \xF0\x9F\x8E\x9B", {SetVolumeCommand{f.trackA, -5.0}}).ok);
}

TEST_CASE("CommandBus::fromSnapshot validates model invariants, keeps oversized fades, and starts undo empty",
          "[command_bus]")
{
    Fixture f;
    // Create a clip with fades exceeding its trimmed duration.
    REQUIRE(f.bus.execute(SetClipFadesCommand{f.clip1, 3.0, 4.0}).ok);
    REQUIRE(f.bus.execute(TrimClipCommand{f.clip1, 4.0, 0, 12000}).ok);
    REQUIRE(f.bus.execute(SetProjectTempoCommand{60.0}).ok);

    const auto snap = f.bus.snapshot();
    auto hydrated = CommandBus::fromSnapshot(snap, 42);
    REQUIRE(hydrated);
    REQUIRE(hydrated.bus->revision() == 42);
    REQUIRE_FALSE(hydrated.bus->canUndo());
    REQUIRE_FALSE(hydrated.bus->canRedo());
    REQUIRE(hydrated.bus->snapshot() == snap);

    // Rejects duplicate IDs.
    {
        auto bad = snap;
        bad.buses.push_back(Bus{f.trackA, "Dup", Mixer{}, {}});
        auto res = CommandBus::fromSnapshot(bad, 10);
        REQUIRE_FALSE(res);
        REQUIRE(res.error->code == ErrorCode::DuplicateId);
    }

    // Rejects broken media reference.
    {
        auto bad = snap;
        bad.tracks[0].clips[0].mediaId = generateId();
        auto res = CommandBus::fromSnapshot(bad, 10);
        REQUIRE_FALSE(res);
        REQUIRE(res.error->code == ErrorCode::NotFound);
    }

    // Rejects bus routing cycle.
    {
        auto bad = snap;
        const auto b1 = generateId();
        const auto b2 = generateId();
        bad.buses.push_back(Bus{b1, "B1", Mixer{0.0, 0.0, false, false, b2}, {}});
        bad.buses.push_back(Bus{b2, "B2", Mixer{0.0, 0.0, false, false, b1}, {}});
        auto res = CommandBus::fromSnapshot(bad, 10);
        REQUIRE_FALSE(res);
        REQUIRE(res.error->code == ErrorCode::CircularRoute);
    }

    // Rejects clip range exceeding media duration.
    {
        auto bad = snap;
        bad.tracks[0].clips[0].lengthSamples = bad.media[0].durationSamples + 1;
        auto res = CommandBus::fromSnapshot(bad, 10);
        REQUIRE_FALSE(res);
        REQUIRE(res.error->code == ErrorCode::OutOfRange);
    }

    // Rejects negative fades.
    {
        auto bad = snap;
        bad.tracks[0].clips[0].fadeInBeats = -0.1;
        auto res = CommandBus::fromSnapshot(bad, 10);
        REQUIRE_FALSE(res);
        REQUIRE(res.error->code == ErrorCode::InvalidValue);
    }
}

TEST_CASE("Notification ended callback runs once the bus is usable again", "[commandbus][observer]")
{
    Fixture f;
    int calls = 0;
    bool sawNotifying = true;
    f.bus.setNotificationEndedCallback([&] {
        ++calls;
        sawNotifying = f.bus.isNotifying();
        throw std::runtime_error("ignored");
    });
    REQUIRE(f.bus.execute(SetProjectTempoCommand{90.0}).ok);
    REQUIRE(f.bus.undo().ok);
    CHECK(calls == 2);
    CHECK_FALSE(sawNotifying);

    // Also runs when an observer throws.
    f.bus.addObserver([](const ChangeEvent &) { throw std::runtime_error("observer"); });
    CHECK_THROWS(f.bus.execute(SetProjectTempoCommand{91.0}));
    CHECK(calls == 3);
    CHECK_FALSE(f.bus.isNotifying());
}

TEST_CASE("Automation points merge by beat on tracks and master", "[command_bus][automation]")
{
    Fixture f;
    const auto curveOf = [&](const Id &target) {
        const auto snap = f.bus.snapshot();
        return target == kMasterOutputId ? snap.master.automation : snap.tracks[0].automation;
    };
    for (const auto &target : {f.trackA, Id{kMasterOutputId}})
    {
        CAPTURE(target);
        std::vector<Id> affected;
        const auto token = f.bus.addObserver([&](const ChangeEvent &e) { affected = e.affectedIds; });
        const auto empty = f.bus.snapshot();
        // Points may come in any order and both limits are valid values.
        REQUIRE(
            f.bus.execute(AddAutomationPointsCommand{target, "volumeDb", {{8, kMaxVolumeDb}, {0, kMinVolumeDb}}}).ok);
        REQUIRE(affected == std::vector<Id>{target});
        REQUIRE(curveOf(target) == std::vector<AutomationCurve>{{"volumeDb", {{0, -120}, {8, 12}}}});
        const auto first = f.bus.snapshot();
        requireUndoRedoRoundTrip(f.bus, empty, first);

        // 1e-10 is below the grid, so the point lands on beat 8 and replaces its value.
        REQUIRE(f.bus.execute(AddAutomationPointsCommand{target, "volumeDb", {{8 + 1e-10, -3}, {4, 0.1}}}).ok);
        REQUIRE(curveOf(target) == std::vector<AutomationCurve>{{"volumeDb", {{0, -120}, {4, 0.1}, {8, -3}}}});
        const auto merged = f.bus.snapshot();
        requireUndoRedoRoundTrip(f.bus, first, merged);

        // Sending what is already there keeps the revision and the redo stack.
        REQUIRE(f.bus.undo().ok);
        const auto revision = f.bus.revision();
        REQUIRE(f.bus.execute(AddAutomationPointsCommand{target, "volumeDb", {{8, 12}}}).ok);
        REQUIRE(f.bus.revision() == revision);
        REQUIRE(f.bus.canRedo());
        REQUIRE(f.bus.redo().ok);

        REQUIRE(f.bus.execute(ClearAutomationCommand{target, "volumeDb"}).ok);
        REQUIRE(affected == std::vector<Id>{target});
        REQUIRE(curveOf(target).empty());
        requireUndoRedoRoundTrip(f.bus, merged, empty);
        const auto cleared = f.bus.revision();
        REQUIRE(f.bus.execute(ClearAutomationCommand{target, "volumeDb"}).ok);
        REQUIRE(f.bus.revision() == cleared);
        f.bus.removeObserver(token);
    }
}

TEST_CASE("Invalid automation commands leave the project and its history alone", "[command_bus][automation]")
{
    Fixture f;
    const auto busId = generateId();
    REQUIRE(f.bus.execute(AddBusCommand{busId, "Bus"}).ok);
    REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackA, "volumeDb", {{1, -6}}}).ok);
    REQUIRE(f.bus.execute(SetVolumeCommand{f.trackA, -1}).ok);
    REQUIRE(f.bus.undo().ok);
    const auto before = f.bus.snapshot();
    const auto revision = f.bus.revision();
    const auto reject = [&](const Command &command, ErrorCode code) {
        const auto result = f.bus.execute(command);
        REQUIRE_FALSE(result.ok);
        CHECK(result.error->code == code);
        // A group must reject it too, even after a valid edit.
        REQUIRE_FALSE(f.bus.executeGroup("Bad", {SetVolumeCommand{f.trackA, -9}, command}).ok);
        CHECK(f.bus.snapshot() == before);
        CHECK(f.bus.revision() == revision);
        CHECK(f.bus.canRedo());
    };
    const std::vector<std::pair<Id, ErrorCode>> badTargets{{"nope", ErrorCode::InvalidId},
                                                           {generateId(), ErrorCode::NotFound},
                                                           {f.clip1, ErrorCode::NotFound},
                                                           {busId, ErrorCode::InvalidTarget}};
    for (const auto &[target, code] : badTargets)
    {
        CAPTURE(target);
        reject(AddAutomationPointsCommand{target, "volumeDb", {{0, 0}}}, code);
        reject(ClearAutomationCommand{target, "volumeDb"}, code);
    }
    for (const auto *param : {"", "pan", "VolumeDb"})
    {
        reject(AddAutomationPointsCommand{f.trackA, param, {{0, 0}}}, ErrorCode::InvalidValue);
        reject(ClearAutomationCommand{f.trackA, param}, ErrorCode::InvalidValue);
    }
    const auto rejectPoints = [&](std::vector<AutomationPoint> points, ErrorCode code) {
        reject(AddAutomationPointsCommand{f.trackA, "volumeDb", std::move(points)}, code);
    };
    rejectPoints({}, ErrorCode::InvalidValue);
    for (const double beat : {-1.0, kNaN, kInf})
        rejectPoints({{2, 0}, {beat, 0}}, ErrorCode::InvalidValue);
    for (const double value : {-120.5, 12.5, kNaN, -kInf})
        rejectPoints({{2, 0}, {3, value}}, ErrorCode::OutOfRange);
    // Repeated beats are ambiguous, also when they only meet on the grid.
    rejectPoints({{4, 0}, {2, 0}, {4, -6}}, ErrorCode::InvalidValue);
    rejectPoints({{4, 0}, {4 + 1e-10, 0}}, ErrorCode::InvalidValue);
}

TEST_CASE("EQ curves belong to their effect and leave and return with it", "[command_bus][automation]")
{
    Fixture f;
    const auto curveOf = [&](const Id &target) {
        const auto snap = f.bus.snapshot();
        return target == kMasterOutputId ? snap.master.automation : snap.tracks[0].automation;
    };
    for (const auto &target : {f.trackA, Id{kMasterOutputId}})
    {
        CAPTURE(target);
        const auto eq = generateId();
        const auto low = eq + ".lowGainDb", high = eq + ".highGainDb";
        const auto empty = f.bus.snapshot();
        // A transition adds the EQ and its curve in one group.
        REQUIRE(f.bus
                    .executeGroup("Transition", {AddEffectCommand{eq, target, "eq3", {}},
                                                 AddAutomationPointsCommand{target, low, {{8, -48}, {4, 0}}}})
                    .ok);
        REQUIRE(curveOf(target) == std::vector<AutomationCurve>{{low, {{4, 0}, {8, -48}}}});
        requireUndoRedoRoundTrip(f.bus, empty, f.bus.snapshot());

        const auto one = f.bus.snapshot();
        REQUIRE(f.bus.execute(AddAutomationPointsCommand{target, high, {{8, 24}}}).ok);
        REQUIRE(f.bus.execute(AddAutomationPointsCommand{target, "volumeDb", {{8, -3}}}).ok);
        REQUIRE(f.bus.execute(ClearAutomationCommand{target, low}).ok);
        REQUIRE(curveOf(target) == std::vector<AutomationCurve>{{high, {{8, 24}}}, {"volumeDb", {{8, -3}}}});
        REQUIRE(f.bus.undo().ok);

        // A curve without its effect would point at nothing, so both go and come back in the same step.
        const auto full = f.bus.snapshot();
        REQUIRE(CommandBus::fromSnapshot(full));
        REQUIRE(f.bus.execute(RemoveEffectCommand{target, eq}).ok);
        REQUIRE(curveOf(target) == std::vector<AutomationCurve>{{"volumeDb", {{8, -3}}}});
        requireUndoRedoRoundTrip(f.bus, full, f.bus.snapshot());
        REQUIRE(f.bus.undo().ok);
        REQUIRE(f.bus.undo().ok);
        REQUIRE(f.bus.undo().ok);
        REQUIRE(f.bus.snapshot() == one);
    }
}

TEST_CASE("Curves that point at no EQ gain are refused", "[command_bus][automation]")
{
    Fixture f;
    const auto eq = generateId(), other = generateId(), compressor = generateId();
    REQUIRE(f.bus.execute(AddEffectCommand{eq, f.trackA, "eq3", {}}).ok);
    REQUIRE(f.bus.execute(AddEffectCommand{other, f.trackB, "eq3", {}}).ok);
    REQUIRE(f.bus.execute(AddEffectCommand{compressor, f.trackA, "compressor", {}}).ok);
    // The control: only the parameter changes below.
    REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackA, eq + ".midGainDb", {{0, 0}}}).ok);
    REQUIRE(f.bus.undo().ok);
    const auto before = f.bus.snapshot();
    // An effect of another channel, one that does not exist, and parameters that the engine does not move.
    for (const auto &param :
         {other + ".lowGainDb", generateId() + ".lowGainDb", compressor + ".ratio", eq + ".lowFreqHz", eq + ".gain",
          eq + ".", eq, "." + eq, eq + "lowGainDb", std::string("lowGainDb")})
    {
        CAPTURE(param);
        for (const Command &command : {Command{AddAutomationPointsCommand{f.trackA, param, {{0, 0}}}},
                                       Command{ClearAutomationCommand{f.trackA, param}}})
        {
            const auto result = f.bus.execute(command);
            REQUIRE_FALSE(result.ok);
            CHECK(result.error->code == ErrorCode::InvalidValue);
        }
        auto broken = before;
        broken.tracks[0].automation = {{param, {{0, 0}}}};
        CHECK_FALSE(CommandBus::fromSnapshot(broken));
    }
    for (const double value : {-48.1, 24.1})
    {
        const auto result = f.bus.execute(AddAutomationPointsCommand{f.trackA, eq + ".lowGainDb", {{0, value}}});
        REQUIRE_FALSE(result.ok);
        CHECK(result.error->code == ErrorCode::OutOfRange);
    }
    CHECK(f.bus.snapshot() == before);
}

TEST_CASE("EQ curves follow the rules of the volume curve", "[command_bus][automation]")
{
    Fixture f;
    const auto eq = generateId(), busId = generateId(), busEq = generateId();
    const auto low = eq + ".lowGainDb";
    REQUIRE(f.bus.execute(AddBusCommand{busId, "Bus"}).ok);
    REQUIRE(f.bus.execute(AddEffectCommand{busEq, busId, "eq3", {}}).ok);
    CHECK(f.bus.execute(AddAutomationPointsCommand{busId, busEq + ".lowGainDb", {{0, 0}}}).error->code ==
          ErrorCode::InvalidTarget);
    REQUIRE(f.bus.execute(AddEffectCommand{eq, f.trackA, "eq3", {}}).ok);

    // The beat is matched on the grid, and both ends of the range are valid.
    REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackA, low, {{8, 24}, {1.0 / 3, -2.0 / 3}, {2, -48}}}).ok);
    REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackA, low, {{8 + 1e-10, -3}}}).ok);
    CHECK(f.bus.execute(AddAutomationPointsCommand{f.trackA, low, {{4, 0}, {4 + 1e-10, 0}}}).error->code ==
          ErrorCode::InvalidValue);
    const std::vector<AutomationCurve> curves{{low, {{0.333333333, -0.666666667}, {2, -48}, {8, -3}}}};
    REQUIRE(f.bus.snapshot().tracks[0].automation == curves);
    const auto revision = f.bus.revision();
    REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackA, low, {{8, -3}}}).ok);
    REQUIRE(f.bus.revision() == revision);

    auto broken = f.bus.snapshot();
    broken.tracks[0].automation[0].points[1].value = -48.5;
    CHECK(CommandBus::fromSnapshot(broken).error->code == ErrorCode::OutOfRange);
}

TEST_CASE("The list of curves does not depend on the edits that led to it", "[command_bus][automation]")
{
    Fixture f;
    const auto eq = generateId();
    const auto send = [&](const std::string &param) {
        REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackA, param, {{0, 0}}}).ok);
    };
    REQUIRE(f.bus.execute(AddEffectCommand{eq, f.trackA, "eq3", {}}).ok);
    send("volumeDb");
    REQUIRE(f.bus.undo().ok);
    send(eq + ".lowGainDb");
    // The same edit, on the project that lived through the undo and on a copy that did not.
    auto reopened = CommandBus::fromSnapshot(f.bus.snapshot());
    REQUIRE(reopened);
    for (const std::string &param : {std::string("volumeDb"), eq + ".highGainDb"})
    {
        send(param);
        REQUIRE(reopened.bus->execute(AddAutomationPointsCommand{f.trackA, param, {{0, 0}}}).ok);
        CHECK(reopened.bus->snapshot() == f.bus.snapshot());
    }
}

TEST_CASE("One undo restores an EQ that was edited, removed and added again", "[command_bus][automation]")
{
    const bool drag = GENERATE(false, true);
    CAPTURE(drag);
    Fixture f;
    const auto eq = generateId();
    const auto low = eq + ".lowGainDb", high = eq + ".highGainDb";
    for (const Command &command : {Command{AddEffectCommand{eq, "master", "eq3", {{"midGainDb", 3}}}},
                                   Command{AddAutomationPointsCommand{"master", low, {{0, 0}, {4, -48}}}},
                                   Command{AddAutomationPointsCommand{"master", high, {{0, 6}}}},
                                   Command{AddAutomationPointsCommand{"master", "volumeDb", {{0, -1}}}}})
        REQUIRE(f.bus.execute(command).ok);
    const auto before = f.bus.snapshot();
    const std::vector<Command> commands{AddAutomationPointsCommand{"master", low, {{2, -12}}},
                                        RemoveEffectCommand{"master", eq}, AddEffectCommand{eq, "master", "eq3", {}},
                                        AddAutomationPointsCommand{"master", low, {{4, -48}, {6, -6}}},
                                        AddAutomationPointsCommand{"master", "volumeDb", {{0, -2}}}};
    if (drag)
    {
        ScopedTransaction transaction(f.bus, "Drag");
        for (const auto &command : commands)
            REQUIRE(f.bus.execute(command).ok);
    }
    else
        REQUIRE(f.bus.executeGroup("Group", commands).ok);
    const auto after = f.bus.snapshot();
    // Nothing of the old EQ comes back with the new one.
    REQUIRE(after.master.automation ==
            std::vector<AutomationCurve>{{low, {{4, -48}, {6, -6}}}, {"volumeDb", {{0, -2}}}});
    for (int round = 0; round < 2; ++round)
        requireUndoRedoRoundTrip(f.bus, before, after);
}

TEST_CASE("Automation works in groups and drags and follows its track", "[command_bus][automation]")
{
    Fixture f;
    const auto start = f.bus.snapshot();
    REQUIRE(f.bus
                .executeGroup("Transition", {AddAutomationPointsCommand{f.trackA, "volumeDb", {{8, 0}, {16, -120}}},
                                             AddAutomationPointsCommand{f.trackB, "volumeDb", {{8, -120}, {16, 0}}},
                                             ClearAutomationCommand{f.trackB, "volumeDb"},
                                             AddAutomationPointsCommand{f.trackB, "volumeDb", {{12, -3}}},
                                             AddAutomationPointsCommand{f.trackB, "volumeDb", {{10, -6}}}})
                .ok);
    const auto grouped = f.bus.snapshot();
    REQUIRE(grouped.tracks[1].automation == std::vector<AutomationCurve>{{"volumeDb", {{10, -6}, {12, -3}}}});
    requireUndoRedoRoundTrip(f.bus, start, grouped);

    {
        // The drag also creates a curve, so its undo has to remove it.
        ScopedTransaction drag(f.bus, "Drag point");
        for (int i = 1; i <= 10; ++i)
        {
            REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackA, "volumeDb", {{16, -double(i)}}}).ok);
            REQUIRE(f.bus.execute(AddAutomationPointsCommand{"master", "volumeDb", {{16, -double(i)}}}).ok);
        }
        REQUIRE(f.bus.execute(ClearAutomationCommand{f.trackB, "volumeDb"}).ok);
    }
    const auto dragged = f.bus.snapshot();
    REQUIRE(dragged.tracks[0].automation[0].points == std::vector<AutomationPoint>{{8, 0}, {16, -10}});
    requireUndoRedoRoundTrip(f.bus, grouped, dragged);

    // Moving a clip does not move the curve.
    REQUIRE(f.bus.execute(MoveClipCommand{f.clip1, f.trackA, 40}).ok);
    REQUIRE(f.bus.snapshot().tracks[0].automation == dragged.tracks[0].automation);
    const auto moved = f.bus.snapshot();
    REQUIRE(f.bus.execute(RemoveTrackCommand{f.trackA}).ok);
    requireUndoRedoRoundTrip(f.bus, moved, f.bus.snapshot());
    while (f.bus.undo().ok)
    {
    }
    REQUIRE(f.bus.snapshot().tracks.empty());
    REQUIRE(f.bus.snapshot().master.automation.empty());
    while (f.bus.redo().ok)
    {
    }
    REQUIRE(f.bus.snapshot().tracks.size() == 1);
}

TEST_CASE("A long automation curve merges like a sorted map", "[command_bus][automation]")
{
    Fixture f;
    std::map<double, double> expected;
    for (int batch = 0; batch < 3; ++batch)
    {
        std::vector<AutomationPoint> points;
        for (int i = 0; i < 5000; ++i)
        {
            // Strides that are coprime with 5000 visit each beat once, out of order.
            const double beat = double((i * 1237) % 5000) * (batch + 1) / 4;
            points.push_back({beat, -double((i + batch) % 100)});
            expected[beat] = points.back().value;
        }
        REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackA, "volumeDb", points}).ok);
    }
    const auto points = f.bus.snapshot().tracks[0].automation.at(0).points;
    REQUIRE(
        std::equal(points.begin(), points.end(), expected.begin(), expected.end(),
                   [](const AutomationPoint &p, const auto &e) { return p.beat == e.first && p.value == e.second; }));
}

TEST_CASE("Snapshots with broken automation are refused", "[command_bus][automation]")
{
    Fixture f;
    REQUIRE(f.bus.execute(AddAutomationPointsCommand{f.trackB, "volumeDb", {{1, -6}, {2.5, 0.1}}}).ok);
    REQUIRE(f.bus.execute(AddAutomationPointsCommand{"master", "volumeDb", {{0, 0}}}).ok);
    const auto good = f.bus.snapshot();
    const auto hydrated = CommandBus::fromSnapshot(good);
    REQUIRE(hydrated);
    REQUIRE(hydrated.bus->snapshot() == good);

    using Curves = std::vector<AutomationCurve>;
    const std::vector<std::pair<Curves, ErrorCode>> cases{
        {{{"volumeDb", {}}}, ErrorCode::InvalidValue},
        {{{"fx1.lowGainDb", {{0, 0}}}}, ErrorCode::InvalidValue},
        {{{"volumeDb", {{0, 0}}}, {"volumeDb", {{1, 0}}}}, ErrorCode::InvalidValue},
        {{{"volumeDb", {{2, 0}, {1, 0}}}}, ErrorCode::InvalidValue},
        {{{"volumeDb", {{2, 0}, {2, -6}}}}, ErrorCode::InvalidValue},
        {{{"volumeDb", {{1.0 / 3, 0}}}}, ErrorCode::InvalidValue},
        {{{"volumeDb", {{0, -1.0 / 3}}}}, ErrorCode::InvalidValue},
        {{{"volumeDb", {{-1, 0}}}}, ErrorCode::InvalidValue},
        {{{"volumeDb", {{kNaN, 0}}}}, ErrorCode::InvalidValue},
        {{{"volumeDb", {{0, 12.5}}}}, ErrorCode::OutOfRange},
    };
    for (std::size_t i = 0; i < cases.size(); ++i)
    {
        CAPTURE(i);
        auto bad = good;
        bad.tracks[1].automation = cases[i].first;
        const auto track = CommandBus::fromSnapshot(bad);
        REQUIRE_FALSE(track);
        CHECK(track.error->code == cases[i].second);
        CHECK(track.error->message.find(f.trackB) != std::string::npos);
        bad = good;
        bad.master.automation = cases[i].first;
        const auto master = CommandBus::fromSnapshot(bad);
        REQUIRE_FALSE(master);
        CHECK(master.error->code == cases[i].second);
    }
}

TEST_CASE("Automation history keeps changes, not a version of the curve per edit", "[command_bus][automation]")
{
    auto root = schema::createProjectTree({generateId()});
    const auto track = generateId();
    REQUIRE(internal::applyCommand(root, nullptr, AddTrackCommand{track, "A"}).ok);
    std::vector<AutomationPoint> curve;
    for (int i = 0; i < 500; ++i)
        curve.push_back({double(i), 0});
    for (const auto &target : {track, Id{"master"}})
        REQUIRE(internal::applyCommand(root, nullptr, AddAutomationPointsCommand{target, "volumeDb", curve}).ok);

    juce::UndoManager history(std::numeric_limits<int>::max(), std::numeric_limits<int>::max());
    // Every version of the points that ever existed. A count above ours means something else keeps it.
    std::vector<juce::ReferenceCountedObjectPtr<juce::ReferenceCountedObject>> versions;
    const auto edit = [&](const Command &command) {
        REQUIRE(internal::applyCommand(root, &history, command).changed);
        for (const auto &owner :
             {root.getChildWithName(schema::kTracks).getChild(0), root.getChildWithName(schema::kMaster)})
            for (const auto &node : owner.getChildWithName(schema::kAutomation))
                versions.emplace_back(node[schema::kPoints].getObject());
    };
    const auto kept = [&] {
        std::sort(versions.begin(), versions.end(), [](const auto &a, const auto &b) { return a.get() < b.get(); });
        versions.erase(std::unique(versions.begin(), versions.end()), versions.end());
        return std::count_if(versions.begin(), versions.end(),
                             [](const auto &v) { return v->getReferenceCount() > 1; });
    };
    const auto before = schema::readSnapshot(root);

    SECTION("One step that alternates curves, as in a group or a drag")
    {
        const bool rewrite = GENERATE(false, true);
        CAPTURE(rewrite);
        history.beginNewTransaction();
        for (int i = 0; i < 40; ++i)
        {
            const auto target = i % 2 == 0 ? track : Id{"master"};
            if (rewrite)
            {
                // The documented way to move a point to another beat.
                edit(ClearAutomationCommand{target, "volumeDb"});
                curve.back().beat = 1000 + i;
                edit(AddAutomationPointsCommand{target, "volumeDb", curve});
            }
            else
                edit(AddAutomationPointsCommand{target, "volumeDb", {{0, -1.0 - i}}});
        }
        CHECK(kept() == 2);
        // One entry per curve, however many edits it had.
        CHECK(history.getNumActionsInCurrentTransaction() == 2);
        const auto after = schema::readSnapshot(root);
        REQUIRE(history.undo());
        CHECK(schema::readSnapshot(root) == before);
        REQUIRE(history.redo());
        CHECK(schema::readSnapshot(root) == after);
    }
    SECTION("Separate edits")
    {
        for (int i = 0; i < 40; ++i)
        {
            history.beginNewTransaction();
            edit(AddAutomationPointsCommand{track, "volumeDb", {{double(i), -1}}});
        }
        CHECK(kept() == 2);
        while (history.undo())
        {
        }
        CHECK(schema::readSnapshot(root) == before);
    }
}

TEST_CASE("One undo restores curves that were alternated, replaced or removed", "[command_bus][automation]")
{
    const bool drag = GENERATE(false, true);
    CAPTURE(drag);
    Fixture f;
    for (const auto &target : {f.trackA, Id{"master"}})
        REQUIRE(f.bus.execute(AddAutomationPointsCommand{target, "volumeDb", {{0, -1}, {4, -2}, {8, -3}}}).ok);
    const auto before = f.bus.snapshot();
    std::vector<Command> commands;
    for (int i = 0; i < 6; ++i)
        for (const auto &target : {f.trackA, f.trackB, Id{"master"}})
        {
            commands.emplace_back(AddAutomationPointsCommand{target, "volumeDb", {{4, -10.0 - i}, {20.0 + i, 0}}});
            if (i == 3)
            {
                commands.emplace_back(ClearAutomationCommand{target, "volumeDb"});
                // Beat 8 returns with its old value and beat 0 does not return.
                commands.emplace_back(AddAutomationPointsCommand{target, "volumeDb", {{8, -3}, {30, -7}}});
            }
        }
    SECTION("Curves replaced halfway")
    {
    }
    SECTION("A curve left empty")
    {
        commands.emplace_back(ClearAutomationCommand{"master", "volumeDb"});
    }
    SECTION("A track removed at the end")
    {
        commands.emplace_back(RemoveTrackCommand{f.trackA});
    }
    if (drag)
    {
        ScopedTransaction transaction(f.bus, "Drag");
        for (const auto &command : commands)
            REQUIRE(f.bus.execute(command).ok);
    }
    else
        REQUIRE(f.bus.executeGroup("Group", commands).ok);
    const auto after = f.bus.snapshot();
    const std::vector<AutomationPoint> expected{{4, -15}, {8, -3}, {24, 0}, {25, 0}, {30, -7}};
    if (!after.master.automation.empty())
        CHECK(after.master.automation[0].points == expected);
    const auto &trackB = after.tracks.back();
    REQUIRE(trackB.id == f.trackB);
    CHECK(trackB.automation.at(0).points == expected);
    for (int round = 0; round < 2; ++round)
        requireUndoRedoRoundTrip(f.bus, before, after);
}

namespace
{
// Songs of 100 beats at 120 BPM and 48 kHz, each on its track, that sound together with the next one for 16.
struct Mix
{
    CommandBus bus;
    std::vector<Id> tracks, clips;

    explicit Mix(int songs)
    {
        const auto media = generateId();
        REQUIRE(bus.execute(ImportMediaCommand{media, "a.wav", "", 2'400'000}).ok);
        for (int i = 0; i < songs; ++i)
        {
            tracks.push_back(generateId());
            clips.push_back(generateId());
            REQUIRE(bus.execute(AddTrackCommand{tracks.back(), "Song"}).ok);
            REQUIRE(bus.execute(CreateClipCommand{clips.back(), tracks.back(), media, 84.0 * i, 0, 2'400'000}).ok);
        }
    }
    SetTransitionInfoCommand join(const Id &id, std::size_t from, std::size_t to) const
    {
        return {id, TransitionType::Crossfade, clips[from], clips[to], 16};
    }
};
} // namespace

TEST_CASE("A group sees the transitions that it creates, changes and removes", "[command_bus][transition_info]")
{
    Mix mix(4);
    const auto ab = generateId(), bc = generateId(), cd = generateId();
    REQUIRE(mix.bus.executeGroup("Join", {mix.join(ab, 0, 1), mix.join(bc, 1, 2), mix.join(cd, 2, 3)}).ok);
    const auto before = mix.bus.snapshot();

    // The order a, b, c, d becomes a, c, b, d. No clip may leave or enter twice, not even halfway through the group.
    CHECK(mix.bus.executeGroup("Swap", {mix.join(ab, 0, 2), mix.join(bc, 2, 1), mix.join(cd, 1, 3)}).error->code ==
          ErrorCode::InvalidValue);
    CHECK(mix.bus.snapshot() == before);
    REQUIRE(mix.bus
                .executeGroup("Swap", {RemoveTransitionInfoCommand{bc}, RemoveTransitionInfoCommand{cd},
                                       mix.join(ab, 0, 2), mix.join(bc, 2, 1), mix.join(cd, 1, 3)})
                .ok);
    const auto swapped = mix.bus.snapshot();
    REQUIRE(swapped.transitions.size() == 3);
    CHECK(swapped.transitions[0].toClipId == mix.clips[2]);
    REQUIRE(mix.bus.undo().ok);
    CHECK(mix.bus.snapshot() == before);
    REQUIRE(mix.bus.redo().ok);
    CHECK(mix.bus.snapshot() == swapped);

    // A clip that the same group removes takes its transition along, so what comes next cannot name either of them.
    CHECK(
        mix.bus.executeGroup("Gone", {DeleteClipCommand{mix.clips[3]}, RemoveTransitionInfoCommand{cd}}).error->code ==
        ErrorCode::NotFound);
    CHECK(mix.bus.executeGroup("Gone", {RemoveTrackCommand{mix.tracks[3]}, mix.join(cd, 1, 3)}).error->code ==
          ErrorCode::NotFound);
    CHECK(mix.bus.snapshot() == swapped);
}

TEST_CASE("Transitions leave and return with a track in groups, drags and automatic steps",
          "[command_bus][transition_info]")
{
    Mix mix(4);
    const std::vector<Id> ids{generateId(), generateId(), generateId()};
    for (std::size_t i = 0; i < ids.size(); ++i)
        REQUIRE(mix.bus.execute(mix.join(ids[i], i, i + 1)).ok);
    const auto before = mix.bus.snapshot();
    std::vector<Id> affected;
    mix.bus.addObserver([&](const ChangeEvent &event) { affected = event.affectedIds; });
    // Its two transitions are the first and the second of the list, so the order also has to come back.
    const std::vector<Command> commands{RemoveTrackCommand{mix.tracks[1]}, SetProjectTempoCommand{124}};
    const auto check = [&](const ProjectSnapshot &undone) {
        REQUIRE(mix.bus.snapshot().transitions.size() == 1);
        CHECK(mix.bus.snapshot().transitions[0].id == ids[2]);
        for (const auto &id : {mix.tracks[1], ids[0], ids[1]})
            CHECK(std::count(affected.begin(), affected.end(), id) == 1);
        CHECK(std::count(affected.begin(), affected.end(), ids[2]) == 0);
        const auto after = mix.bus.snapshot();
        REQUIRE(mix.bus.undo().ok);
        CHECK(mix.bus.snapshot() == undone);
        REQUIRE(mix.bus.redo().ok);
        CHECK(mix.bus.snapshot() == after);
        REQUIRE(mix.bus.undo().ok);
    };

    REQUIRE(mix.bus.executeGroup("Group", commands).ok);
    check(before);
    {
        ScopedTransaction drag(mix.bus, "Drag");
        REQUIRE(mix.bus.execute(commands[1]).ok);
        REQUIRE(mix.bus.execute(commands[0]).ok);
    }
    check(before);
    // An automatic step goes with the edit of the person before it.
    REQUIRE(mix.bus.execute(RenameTrackCommand{mix.tracks[0], "First"}).ok);
    REQUIRE(mix.bus.executeAutomaticGroup("Automatic", commands).ok);
    check(before);
}

TEST_CASE("Transition lengths that are not finite are refused and tiny ones count as zero",
          "[command_bus][transition_info]")
{
    Mix mix(2);
    const auto before = mix.bus.snapshot();
    const auto id = generateId();
    for (const auto type :
         {TransitionType::Cut, TransitionType::Fade, TransitionType::Crossfade, TransitionType::BassSwap})
    {
        for (const double beats : {kNaN, kInf})
        {
            const auto result = mix.bus.execute(SetTransitionInfoCommand{id, type, mix.clips[0], mix.clips[1], beats});
            REQUIRE_FALSE(result.ok);
            CHECK(result.error->code == ErrorCode::InvalidValue);
            auto broken = before;
            broken.transitions.push_back({id, type, mix.clips[0], mix.clips[1], beats});
            CHECK_FALSE(CommandBus::fromSnapshot(broken));
        }
    }
    CHECK(mix.bus.snapshot() == before);
    // Below the grid of the model.
    REQUIRE(mix.bus.execute(SetTransitionInfoCommand{id, TransitionType::Cut, mix.clips[0], mix.clips[1], -1e-10}).ok);
    CHECK(mix.bus.snapshot().transitions.at(0).lengthBeats == 0);
}

TEST_CASE("Dividing a clip only undoes a transition where both songs still sound", "[command_bus][transition_info]")
{
    Mix mix(2);
    const auto id = generateId();
    REQUIRE(mix.bus.execute(SetTransitionInfoCommand{id, TransitionType::Fade, mix.clips[0], mix.clips[1], 4}).ok);
    // Moved until they share only 8 beats, which start at beat 92.
    REQUIRE(mix.bus.execute(MoveClipCommand{mix.clips[1], mix.tracks[1], 92}).ok);
    const auto transitionsAfterCut = [&](std::size_t song, double beat) {
        REQUIRE(mix.bus.execute(SplitClipCommand{mix.clips[song], generateId(), beat}).ok);
        const auto transitions = mix.bus.snapshot().transitions;
        REQUIRE(mix.bus.undo().ok);
        return transitions;
    };
    CHECK(transitionsAfterCut(0, 90).size() == 1);
    CHECK(transitionsAfterCut(0, 94).empty());
    CHECK(transitionsAfterCut(1, 98).empty());
    CHECK(transitionsAfterCut(1, 101).size() == 1);
    // Apart, neither a crossfade nor a fade has a passage left to divide.
    REQUIRE(mix.bus.execute(MoveClipCommand{mix.clips[1], mix.tracks[1], 101}).ok);
    CHECK(transitionsAfterCut(0, 98).size() == 1);
    CHECK(transitionsAfterCut(1, 103).size() == 1);
}
