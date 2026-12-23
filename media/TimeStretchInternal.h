#pragma once

#include "TimeStretch.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

namespace deejai::media::detail
{
// Internal hooks used by tests to change how the source is read, fail a write halfway and create the output
// just before it is published, without exposing test knobs in TimeStretch.h.
struct StretchHooks
{
    std::size_t readBlockFrames = 16384;
    std::optional<std::uint64_t> failWriteAfterBytes;
    std::function<void()> beforePublish;
};

StretchResult stretchWavWithHooks(const StretchOptions &options, const StretchHooks &hooks);

// Where a plain WAV can no longer hold the song.
inline constexpr std::uint64_t kRf64ThresholdBytes = 0xFFFFFFFFULL;

// Names the stretcher and every rule of ours that changes how the same song sounds.
std::string stretcherVersion();

// The steps of stretchWav, for a caller that also needs the bytes of the source or chooses the name of the output only
// at the end. None of them looks at outputPath.
std::optional<StretchError> findRequestProblem(const StretchOptions &options);
std::optional<StretchError> openStretchSource(WavReader &reader, const StretchOptions &options,
                                              std::size_t blockFrames);
// Leaves the writer flushed and ready to publish. Does not report 1.0, because nothing is published yet.
StretchResult stretchInto(WavReader &reader, WavWriter &writer, const StretchOptions &options);
} // namespace deejai::media::detail
