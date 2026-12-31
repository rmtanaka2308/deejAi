#pragma once

#include "ProjectModel.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

namespace deejai
{
enum class ErrorCode
{
    InvalidId,
    DuplicateId,
    NotFound,
    InvalidValue,
    OutOfRange,
    Overflow,
    InvalidTarget,
    CircularRoute,
    EmptyGroup,
    GroupAlreadyActive,
    NoActiveGroup,
    ReentrancyNotAllowed,
    SessionChanged,
    JobUnavailable,
    MediaUnreadable,
    MediaWriteFailed,
    AudioUnavailable,
    AudioEngineUnavailable,
    AnalysisUnavailable,
    HistoryRefused,
    InternalError,
};

struct CommandError
{
    ErrorCode code = ErrorCode::InvalidValue;
    std::string message;
};

struct CommandResult
{
    bool ok = false;
    std::optional<CommandError> error;
    std::uint64_t revision = 0;

    static CommandResult success(std::uint64_t rev)
    {
        return {true, std::nullopt, rev};
    }

    static CommandResult failure(ErrorCode code, std::string message, std::uint64_t rev)
    {
        return {false, CommandError{code, std::move(message)}, rev};
    }

    explicit operator bool() const noexcept
    {
        return ok;
    }
};

struct ChangeEvent
{
    std::uint64_t revision = 0;
    std::vector<Id> affectedIds;
};

using ChangeCallback = std::function<void(const ChangeEvent &)>;
using ObserverToken = std::uint64_t;

// Track commands
struct AddTrackCommand
{
    Id id;
    std::string name;
};

struct RemoveTrackCommand
{
    Id trackId;
};

struct RenameTrackCommand
{
    Id trackId;
    std::string name;
};

struct ReorderTrackCommand
{
    Id trackId;
    std::size_t newIndex = 0;
};

// Media commands (Phase 1 registers already-known metadata; FFmpeg import is F1-4)
struct ImportMediaCommand
{
    Id id;
    std::string path;
    std::string hash;
    std::int64_t durationSamples = 0;
    std::string title{};
    std::string artist{};
    std::optional<MashupRecipe> mashup{};
};

struct SetMediaMetadataCommand
{
    Id mediaId;
    std::string title;
    std::string artist;
};

// Clip commands
struct CreateClipCommand
{
    Id id;
    Id trackId;
    Id mediaId;
    double startBeat = 0.0;
    std::int64_t sourceOffsetSamples = 0;
    std::int64_t lengthSamples = 0;
    double fadeInBeats = 0.0;
    double fadeOutBeats = 0.0;
    double speed = 1.0;
};

struct MoveClipCommand
{
    Id clipId;
    Id targetTrackId;
    double startBeat = 0.0;
};

struct SplitClipCommand
{
    Id clipId;
    Id rightClipId;
    // Requested timeline split position in beats. The split snaps to a whole sample
    // of the original, at most 2 samples away as heard. The right clip starts on the
    // sample where the left one ends, so the parts sound like the whole and
    // successive splits do not accumulate rounding.
    double splitBeat = 0.0;
};

struct TrimClipCommand
{
    Id clipId;
    double startBeat = 0.0;
    std::int64_t sourceOffsetSamples = 0;
    std::int64_t lengthSamples = 0;
};

struct DuplicateClipCommand
{
    Id clipId;
    Id newClipId;
    double startBeat = 0.0;
    std::optional<Id> targetTrackId = std::nullopt;
};

struct DeleteClipCommand
{
    Id clipId;
};

struct SetClipFadesCommand
{
    Id clipId;
    double fadeInBeats = 0.0;
    double fadeOutBeats = 0.0;
};

struct SetClipSpeedCommand
{
    Id clipId;
    // How many times faster than the original, within [kMinClipSpeed, kMaxClipSpeed]. The clip keeps its
    // start, its samples of the original and its stored fades, so only the time it is heard changes.
    double speed = 1.0;
};

struct SetClipPitchCommand
{
    Id clipId;
    // Whole semitones above the original, within [kMinClipPitchSemitones, kMaxClipPitchSemitones].
    int pitchSemitones = 0;
};

struct SetClipStemLevelsCommand
{
    Id clipId;
    // Per-part volume points in original media samples. Empty map clears all overrides (0 dB).
    StemLevels stemLevels{};
};

// Mixer commands
struct SetVolumeCommand
{
    // Track UUID, bus UUID, or kMasterOutputId ("master").
    Id targetId;
    double volumeDb = 0.0;
};

struct SetPanCommand
{
    // Track UUID or bus UUID.
    Id targetId;
    double pan = 0.0;
};

struct SetMuteCommand
{
    // Track UUID or bus UUID.
    Id targetId;
    bool mute = false;
};

struct SetSoloCommand
{
    // Track UUID or bus UUID.
    Id targetId;
    bool solo = false;
};

// Bus and routing commands
struct AddBusCommand
{
    Id id;
    std::string name;
};

struct RemoveBusCommand
{
    Id busId;
};

struct RouteTrackCommand
{
    Id trackId;
    // Bus UUID or kMasterOutputId ("master").
    Id outputId;
};

struct RouteBusCommand
{
    Id busId;
    // Another bus UUID or kMasterOutputId ("master").
    Id outputId;
};

// Effect commands
struct AddEffectCommand
{
    Id id;
    // Track UUID, bus UUID, or kMasterOutputId ("master").
    Id targetId;
    std::string type;
    std::map<std::string, double> params;
};

struct RemoveEffectCommand
{
    Id targetId;
    Id effectId;
};

struct ReorderEffectCommand
{
    Id targetId;
    Id effectId;
    std::size_t newIndex = 0;
};

struct SetEffectParamsCommand
{
    Id targetId;
    Id effectId;
    std::map<std::string, double> params;
};

// Automation commands. AutomationCurve says how a parameter is named. Of the effects, only the gains of an EQ
// accept a curve. Removing the effect removes its curves.
struct AddAutomationPointsCommand
{
    // Track UUID or kMasterOutputId ("master").
    Id targetId;
    std::string param;
    // In any order, without repeated beats. A point on a beat the curve already has
    // replaces its value; the other points stay.
    std::vector<AutomationPoint> points;
};

struct ClearAutomationCommand
{
    // Track UUID or kMasterOutputId ("master").
    Id targetId;
    std::string param;
};

// Transition commands. They only write the record: Transition says what it means. Removing one of the clips, alone or
// with its track, removes the transition. Dividing a clip leaves its entry on the left and hands its exit to the
// right, and removes the transition that the cut falls inside of.
struct SetTransitionInfoCommand
{
    // The id of a transition changes it, and a new id creates one.
    Id id;
    TransitionType type = TransitionType::Cut;
    Id fromClipId;
    Id toClipId;
    double lengthBeats = 0.0;
};

struct RemoveTransitionInfoCommand
{
    Id transitionId;
};

// Queue commands. They only write the queue: QueueEntry says what it means. Removing the clip of an entry, alone or
// with its track, removes the entry, because that takes the song out of the mix.
struct AddToQueueCommand
{
    // Goes to the end, still without its media.
    Id id;
    std::string fileName;
    // The entry that this one replaces. See QueueEntry.
    std::optional<Id> replacesEntryId = std::nullopt;
};

struct MoveInQueueCommand
{
    Id entryId;
    // Without it, the entry becomes the first one.
    std::optional<Id> afterId = std::nullopt;
    // A place that the person chose is theirs. Whoever orders the queue by itself sends false.
    bool fixed = true;
};

struct RemoveFromQueueCommand
{
    // Its clip stays in the mix.
    Id entryId;
};

struct LinkQueueEntryCommand
{
    Id entryId;
    Id mediaId;
    // Without it, the entry has no clip. That is how a song leaves the mix and stays in the queue: first this, and then
    // the clip can go.
    std::optional<Id> clipId = std::nullopt;
};

struct SetQueueShuffleCommand
{
    bool enabled = false;
};

struct SetQueueFixedCommand
{
    Id entryId;
    bool fixed = false;
};

struct SetChosenTransitionCommand
{
    // The song that comes in.
    Id entryId;
    // Its `previousEntryId` must be right before the entry. Without it, the app goes back to choosing.
    std::optional<ChosenTransition> chosenTransition = std::nullopt;
};

// Tempo commands
struct SetProjectTempoCommand
{
    double bpm = 120.0;
};

struct SetTimeSignatureCommand
{
    int numerator = 4;
    int denominator = 4;
};

using Command =
    std::variant<AddTrackCommand, RemoveTrackCommand, RenameTrackCommand, ReorderTrackCommand, ImportMediaCommand,
                 SetMediaMetadataCommand, CreateClipCommand, MoveClipCommand, SplitClipCommand, TrimClipCommand,
                 DuplicateClipCommand, DeleteClipCommand, SetClipFadesCommand, SetClipSpeedCommand, SetClipPitchCommand,
                 SetClipStemLevelsCommand, SetVolumeCommand, SetPanCommand, SetMuteCommand, SetSoloCommand,
                 AddBusCommand, RemoveBusCommand, RouteTrackCommand, RouteBusCommand, AddEffectCommand,
                 RemoveEffectCommand, ReorderEffectCommand, SetEffectParamsCommand, AddAutomationPointsCommand,
                 ClearAutomationCommand, SetTransitionInfoCommand, RemoveTransitionInfoCommand, AddToQueueCommand,
                 MoveInQueueCommand, RemoveFromQueueCommand, LinkQueueEntryCommand, SetQueueShuffleCommand,
                 SetQueueFixedCommand, SetChosenTransitionCommand, SetProjectTempoCommand, SetTimeSignatureCommand>;

inline std::string_view commandName(const Command &command) noexcept
{
    return std::visit(
        [](const auto &cmd) -> std::string_view {
            using T = std::decay_t<decltype(cmd)>;
            if constexpr (std::is_same_v<T, AddTrackCommand>)
                return "add_track";
            else if constexpr (std::is_same_v<T, RemoveTrackCommand>)
                return "remove_track";
            else if constexpr (std::is_same_v<T, RenameTrackCommand>)
                return "rename_track";
            else if constexpr (std::is_same_v<T, ReorderTrackCommand>)
                return "reorder_track";
            else if constexpr (std::is_same_v<T, ImportMediaCommand>)
                return "import_media";
            else if constexpr (std::is_same_v<T, SetMediaMetadataCommand>)
                return "set_media_metadata";
            else if constexpr (std::is_same_v<T, CreateClipCommand>)
                return "create_clip";
            else if constexpr (std::is_same_v<T, MoveClipCommand>)
                return "move_clip";
            else if constexpr (std::is_same_v<T, SplitClipCommand>)
                return "split_clip";
            else if constexpr (std::is_same_v<T, TrimClipCommand>)
                return "trim_clip";
            else if constexpr (std::is_same_v<T, DuplicateClipCommand>)
                return "duplicate_clip";
            else if constexpr (std::is_same_v<T, DeleteClipCommand>)
                return "delete_clip";
            else if constexpr (std::is_same_v<T, SetClipFadesCommand>)
                return "set_clip_fades";
            else if constexpr (std::is_same_v<T, SetClipSpeedCommand>)
                return "set_clip_speed";
            else if constexpr (std::is_same_v<T, SetClipPitchCommand>)
                return "set_clip_pitch";
            else if constexpr (std::is_same_v<T, SetClipStemLevelsCommand>)
                return "set_clip_stem_levels";
            else if constexpr (std::is_same_v<T, SetVolumeCommand>)
                return "set_volume";
            else if constexpr (std::is_same_v<T, SetPanCommand>)
                return "set_pan";
            else if constexpr (std::is_same_v<T, SetMuteCommand>)
                return "set_mute";
            else if constexpr (std::is_same_v<T, SetSoloCommand>)
                return "set_solo";
            else if constexpr (std::is_same_v<T, AddBusCommand>)
                return "add_bus";
            else if constexpr (std::is_same_v<T, RemoveBusCommand>)
                return "remove_bus";
            else if constexpr (std::is_same_v<T, RouteTrackCommand>)
                return "route_track";
            else if constexpr (std::is_same_v<T, RouteBusCommand>)
                return "route_bus";
            else if constexpr (std::is_same_v<T, AddEffectCommand>)
                return "add_effect";
            else if constexpr (std::is_same_v<T, RemoveEffectCommand>)
                return "remove_effect";
            else if constexpr (std::is_same_v<T, ReorderEffectCommand>)
                return "reorder_effect";
            else if constexpr (std::is_same_v<T, SetEffectParamsCommand>)
                return "set_effect_params";
            else if constexpr (std::is_same_v<T, AddAutomationPointsCommand>)
                return "add_automation_points";
            else if constexpr (std::is_same_v<T, ClearAutomationCommand>)
                return "clear_automation";
            else if constexpr (std::is_same_v<T, SetTransitionInfoCommand>)
                return "set_transition_info";
            else if constexpr (std::is_same_v<T, RemoveTransitionInfoCommand>)
                return "remove_transition_info";
            else if constexpr (std::is_same_v<T, AddToQueueCommand>)
                return "add_to_queue";
            else if constexpr (std::is_same_v<T, MoveInQueueCommand>)
                return "move_in_queue";
            else if constexpr (std::is_same_v<T, RemoveFromQueueCommand>)
                return "remove_from_queue";
            else if constexpr (std::is_same_v<T, LinkQueueEntryCommand>)
                return "link_queue_entry";
            else if constexpr (std::is_same_v<T, SetQueueShuffleCommand>)
                return "set_queue_shuffle";
            else if constexpr (std::is_same_v<T, SetQueueFixedCommand>)
                return "set_queue_fixed";
            else if constexpr (std::is_same_v<T, SetChosenTransitionCommand>)
                return "set_chosen_transition";
            else if constexpr (std::is_same_v<T, SetProjectTempoCommand>)
                return "set_project_tempo";
            else if constexpr (std::is_same_v<T, SetTimeSignatureCommand>)
                return "set_time_signature";
        },
        command);
}
} // namespace deejai
