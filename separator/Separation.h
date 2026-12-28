#pragma once

#include "SampleRange.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>

namespace deejai::separator
{
inline constexpr int kSampleRate = 44100;
// 7.8 s, the only length that the model takes.
inline constexpr std::int64_t kSegmentFrames = 343980;
// Neighbours share a quarter of a segment, where one fades into the other.
inline constexpr std::int64_t kSegmentStep = 257985;
inline constexpr std::size_t kStems = 4;

// In the order of the model.
enum class Stem : std::size_t
{
    Drums,
    Bass,
    Other,
    Vocals,
};

class SegmentModel
{
  public:
    virtual ~SegmentModel() = default;

    // mix has the left channel and then the right one, kSegmentFrames each. stems has the same for each stem, in order.
    virtual void run(std::span<const float> mix, std::span<float> stems) = 0;
};

// Fills the block with the interleaved frames of the song from the first one on. Each call goes on from where the one
// before it stopped, but the first call may be in the middle of the song.
using ReadFrames = std::function<void(std::int64_t first, std::span<float> interleaved)>;
// Gets the next interleaved frames of all stems, as many in each.
using WriteFrames = std::function<void(std::span<const std::span<const float>, kStems> interleaved)>;

// Splits a song of any length in segments, like apply_model of Demucs with overlap 0.25 and no shifts, and joins the
// results without a seam. The stems have the frames and channels of the song, without delay. Only about two segments
// are in memory at a time.
//
// With a part of the song, the stems only have its frames, and only the segments that touch it go through the model.
// They start where those of the whole song do, because the model answers something else when it hears the same sound
// from another place. So the frames are the same as in the stems of the whole song, bit by bit.
//
// A mono song goes to both sides of the model, and each stem is the mean of the two that come back. Reports progress
// after each segment, never decreasing and 1 at the end. Throws std::runtime_error when the model answers something
// that is not finite, besides what the callbacks and the model throw.
void separate(std::int64_t frames, int channels, const SampleRange &part, const ReadFrames &read, SegmentModel &model,
              const WriteFrames &write, const std::function<void(double)> &onProgress);
} // namespace deejai::separator
