#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <vector>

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
    // Throws std::invalid_argument for a rate that is not positive or another number of channels.
    LoudnessMeter(int sampleRate, int channels);

    // Whole interleaved frames. Samples that are not finite, or more than 24 dB above full scale, count as silence:
    // a single one could drown the rest of the song.
    void add(std::span<const float> interleaved);

    Loudness result() const;

  private:
    struct Filter
    {
        double b0, b1, b2, a1, a2;
    };
    struct FilterMemory
    {
        double first = 0, second = 0;
    };

    // First frame of each step of 100 ms, to the nearest frame below.
    std::int64_t stepStart(std::size_t step) const;

    std::int64_t rate_;
    std::size_t channels_;
    std::array<Filter, 2> filters_;
    std::array<std::array<FilterMemory, 2>, 2> memory_; // by channel and then by filter
    std::int64_t frames_ = 0;
    double stepEnergy_ = 0;        // sum of the filtered squares since the last whole step
    std::vector<double> energies_; // the same sum for each whole step: 80 bytes per second of music
    double peak_ = 0;
};

// Every song is brought to this loudness.
inline constexpr double kTargetLufs = -14;
// A song quieter than -26 LUFS stays below the target, so that the noise of an almost silent recording is not raised.
inline constexpr double kMaxLoudnessGainDb = 12;

// Gain in dB for the fixed volume of the track, always within the range of set_track_volume. 0 without a loudness.
double gainToTarget(const Loudness &loudness);
} // namespace deejai::media
