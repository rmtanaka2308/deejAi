#pragma once

#include "MixSong.h"
#include "ProjectModel.h"
#include "TransitionBuild.h"

#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <variant>
#include <vector>

namespace deejai::room
{
inline constexpr double kPreviewCutContextSeconds = 4.0;
inline constexpr double kPreviewNonGridContextSeconds = 2.0;

struct PreviewStretch
{
    Id mediaId;
    double speed = 1;
    bool operator==(const PreviewStretch &) const = default;
};

struct PreviewSpec
{
    // Isolated 2-track project snapshot ready for PlaybackEngine::apply().
    ProjectSnapshot snapshot;
    // Preview range in project samples: [startSample, startSample + frames).
    std::int64_t startSample = 0;
    std::int64_t frames = 0;
    // Timing metadata matching the rendered range (including clamped context).
    double durationSeconds = 0;
    double contextBeforeSeconds = 0;
    double contextAfterSeconds = 0;
    // Any clip speed != 1 that may need stretching before rendering.
    std::vector<PreviewStretch> neededStretches{};
};

struct PreviewRequest
{
    TransitionType type = TransitionType::Crossfade;
    double beats = 0;
    PreviewSpec spec;
};

// All callbacks must run on the message thread. Stale callbacks from a cancelled/replaced preview
// are ignored by Room using its generation id.
struct PreviewCallbacks
{
    std::function<void()> onPlaying;
    std::function<void(double elapsedSeconds)> onProgress;
    std::function<void()> onEnded;
    std::function<void(std::string reason)> onFailed;
};

struct PreviewHandle
{
    // Cancels preparation or fades out playback immediately. Safe to call multiple times.
    std::function<void()> stop;
};

// Hook owned by Room (injected by App or tests) so room/ stays free of audio devices and threads.
struct PreviewTools
{
    // Starts preparing and playing a preview. Returning nullptr means preview could not start.
    std::function<PreviewHandle(const PreviewRequest &, PreviewCallbacks)> start;
    // Called when the transition editor closes so any temp stretched files cached for that editor are deleted.
    std::function<void()> clearEditorCache;
};

// Pure function: builds the exact same 2-track transition snapshot that the saved mix produces
// (via mix::buildTransition), trimmed to the passage plus context on each side:
// - aligned transitions (4-beat bars): 1 bar on each side
// - cut: 4 s on each side
// - non-grid transitions (fade, short 3 s crossfade): 2 s on each side
// Context shrinks at the start or end of either song instead of inventing silence.
std::variant<PreviewSpec, std::string> buildPreviewSpec(const mix::SongToMix &outgoing, const mix::SongToMix &incoming,
                                                        const MediaItem &outMedia, const MediaItem &inMedia,
                                                        int sampleRate, double projectBpm, double outVolumeDb,
                                                        double inVolumeDb, const mix::TransitionWish &wish,
                                                        const std::string &outName = "A",
                                                        const std::string &inName = "B");
} // namespace deejai::room
