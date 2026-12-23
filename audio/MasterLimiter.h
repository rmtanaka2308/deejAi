#pragma once
#include <array>
#include <cstdint>
#include <vector>

namespace deejai
{
// Last stage of the master. Keeps the true peak below -1 dBTP with one gain for both channels.
// It must look ahead to turn the volume down before a peak, so sound leaves it exactly
// lookAhead frames after it enters.
class MasterLimiter
{
  public:
    // Neighbours needed on each side to rebuild the wave between two samples. With fewer, noise
    // above 20 kHz would read too low.
    static constexpr int neighbours = 24;
    // The gain falls in 0.75 ms at 48 kHz, short enough for the peak itself to mask it.
    static constexpr int attack = 36;
    static constexpr int lookAhead = attack + neighbours;

    // Allocates. Everything else is safe on the audio thread.
    explicit MasterLimiter(int sampleRate = 48000);

    // Reads and writes the same number of frames. Input and output may be the same buffer.
    void process(const float *const *in, int frames, float *const *out) noexcept;

    // Call before the first frame that follows a cut in the sound. The next frames, which carry
    // the transition, and what comes after them do not inherit the gain reduction of the old
    // sound. Writes the last frame of each channel at the level it will be heard, where a tail
    // must start.
    void splice(int frames, float *heard) noexcept;

  private:
    // Sound starts to be turned down here, 0.15 dB under -1 dBTP to cover the detector's error...
    static constexpr float threshold = 0.8759917f;
    // ...and settles a little lower when it is clearly louder, because dense bright sound is the
    // hardest to measure. Sound that already settled also has room to be cut without more reduction.
    static constexpr float target = 0.8511380f; // -1.4 dBTP
    static constexpr int ring = 128, unity = 1 << 30;
    static_assert(ring >= lookAhead + 2 * neighbours);

    struct Channel
    {
        // Mirrored so that any run of neighbours is contiguous. Frames that already left hold
        // what was heard, so a splice measures the wave the listener gets.
        std::array<float, 2 * ring> wave{};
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
    std::uint32_t first = 0, last = 1;
    int hold = 0;
    double recovery = 0;

    // Whole numbers keep the running sum exact, so silence and quiet music get exactly 1.
    std::array<std::int32_t, attack + 1> steps{};
    std::int64_t sum = 0;
    double gain = 1;
    // Starts as if silence had been playing.
    std::int64_t written = lookAhead, spliceEnd = 0;

    float between(const Channel &, std::int64_t frame) const noexcept;
    void measure(std::int64_t frame) noexcept;
    void settle(std::int64_t frame) noexcept;
    void release() noexcept;
};
} // namespace deejai
