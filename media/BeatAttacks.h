#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace deejai::media::detail
{
// Moves the 20 ms marks of the model to nearby attacks. A window can support either a steady beat or a common
// delay relative to the original marks. The latter keeps the timing of a drummer. See media/README.md.
// The marks are samples of the audio and must increase. The result has one for each of them, in the same order, and
// also increases.
std::vector<std::int64_t> moveToAttacks(std::span<const std::int64_t> marks, std::span<const float> mono,
                                        int sampleRate);

// The tempo, in BPM, of the straight line that at least half of the beats follow, or nothing when there is none. The
// mean interval depends on the first and the last mark and, around the extra ones, on which intervals it leaves out,
// so it can be 10 ms off after 48 beats. The rough tempo only tells how many beats there are from one mark to the next.
std::optional<double> steadyTempo(std::span<const std::int64_t> beats, int sampleRate, double roughBpm);
} // namespace deejai::media::detail
