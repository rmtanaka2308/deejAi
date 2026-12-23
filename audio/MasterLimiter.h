#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace deejai
{
// Keeps the true peak of the master below -1 dBTP with one gain for both channels.
// It must look ahead to turn the volume down before a peak, so sound leaves it lookAhead
// frames after it enters. The caller asks for that many extra frames to hide the delay.
class MasterLimiter
{
  public:
    // Neighbours needed on each side to rebuild the wave between two samples.
    static constexpr int neighbours = 16;
    // The gain falls in just under 1 ms at 48 kHz, short enough for the peak itself to mask it.
    static constexpr int attack = 44;
    static constexpr int lookAhead = attack + neighbours;
    // 0.1 dB under -1 dBTP. The detector may read a few hundredths of a dB low near 20 kHz.
    static constexpr float ceiling = 0.8810489f;

    // Allocates. Everything else is safe on the audio thread.
    explicit MasterLimiter(int sampleRate = 48000);

    // Forgets the sound still inside and its gain reduction.
    void restart() noexcept;

    // Reads the given frames and writes those that are ready, returning how many. After a
    // restart the first lookAhead frames only fill the limiter. Input and output may be the
    // same buffer. peaks receives the true peak of each channel around each written frame.
    int process(const float *const *in, int frames, float *const *out, float *const *peaks = nullptr) noexcept;

    // Input still missing before each new frame releases one frame.
    int missing() const noexcept
    {
        return written < lookAhead ? lookAhead - static_cast<int>(written) : 0;
    }

  private:
    static constexpr int points = 8, ring = 128, unity = 1 << 30;
    static_assert(ring > lookAhead + 2 * neighbours);

    struct Channel
    {
        // Mirrored so that any run of neighbours is contiguous.
        std::array<float, 2 * ring> wave{};
        std::array<float, ring> peak{};
        float previous = 0;
    };
    std::array<Channel, 2> channels;

    // Lowest gain needed in a sliding window, as a queue of rising candidates.
    struct Need
    {
        std::int64_t frame;
        float gain;
    };
    std::vector<Need> needs;
    std::uint32_t first = 0, last = 0;
    int hold = 0;
    double recovery = 0;

    // Whole numbers keep the running sum exact, so silence and quiet music get exactly 1.
    std::array<std::int32_t, attack + 1> steps{};
    std::int64_t sum = 0;
    double gain = 1;
    std::int64_t written = 0;

    float between(const Channel &, std::int64_t frame) const noexcept;
};
} // namespace deejai
