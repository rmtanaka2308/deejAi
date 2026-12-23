#pragma once

#include <optional>
#include <span>

namespace deejai::media
{
struct Loudness
{
    // Integrated loudness of the whole song by ITU-R BS.1770-4, as heard in stereo. Absent when nothing passes the
    // -70 LUFS gate: silence, a recording that is almost silent, or less than 400 ms of audio.
    std::optional<double> integratedLufs;
    // The largest sample of any channel, from -120 up. Above 0 is possible, because the samples are floating point.
    double peakDbfs = -120;
    bool operator==(const Loudness &) const = default;
};

// Measures a song while it is read, without keeping its samples. The size of the blocks does not change the result.
// Never use it on the audio thread, because it allocates memory.
class LoudnessMeter
{
  public:
    // One or two channels. One channel counts as two equal ones, because that is how the engine plays it: 3 LU more
    // than the same channel alone in a stereo file.
    LoudnessMeter(int sampleRate, int channels);

    // Whole interleaved frames. Samples that are not finite, or more than 24 dB above full scale, count as silence:
    // a single one could drown the rest of the song.
    void add(std::span<const float> interleaved);

    Loudness result() const;
};

// Every song is brought to this loudness.
inline constexpr double kTargetLufs = -14;
// A song quieter than -26 LUFS stays below the target, so that the noise of an almost silent recording is not raised.
inline constexpr double kMaxLoudnessGainDb = 12;

// Gain in dB for the fixed volume of the track, always within the range of set_track_volume. 0 without a loudness.
double gainToTarget(const Loudness &loudness);
} // namespace deejai::media
