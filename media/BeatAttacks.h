#pragma once

#include <cstdint>
#include <optional>
#include <span>
#include <vector>

namespace deejai::media::detail
{
// Moves the marks of the beat model, which come in steps of 20 ms, to where the sound close to each one starts. A mark
// moves only when most of the marks around it have attacks that follow one steady beat. Without that, as in music
// without drums or while the tempo changes, it stays where it is. See media/README.md for the rule.
// The marks are samples of the audio and must increase. The result has one for each of them, in the same order, and
// also increases.
std::vector<std::int64_t> moveToAttacks(std::span<const std::int64_t> marks, std::span<const float> mono,
                                        int sampleRate);

// The tempo, in BPM, of the straight line that at least half of the beats follow, or nothing when there is none. The
// mean interval depends on the first and the last mark and, around the extra ones, on which intervals it leaves out,
// so it can be 10 ms off after 48 beats. The rough tempo only tells how many beats there are from one mark to the next.
std::optional<double> steadyTempo(std::span<const std::int64_t> beats, int sampleRate, double roughBpm);
} // namespace deejai::media::detail
