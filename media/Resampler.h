#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace deejai::media::detail
{
// Reads a stream of audio at a fixed step that is not a whole number: output frame n is what the input has at n * step.
// Heard at the same rate, that changes speed and pitch together, like a record. Only for steps close to 1.
class Resampler
{
  public:
    // firstInput is the position of the first frame that push() will give, zero or before.
    Resampler(std::size_t channels, double step, std::int64_t firstInput);

    // How far the input must have been pushed, not included, before the next `frames` can be read.
    std::int64_t inputNeededFor(std::size_t frames) const noexcept;
    std::int64_t inputEnd() const noexcept;

    void push(const float *interleaved, std::size_t frames);

    // Writes the next frames, interleaved, and forgets the input that is behind them.
    void read(float *interleaved, std::size_t frames);

  private:
    std::size_t channels_;
    double step_;
    std::int64_t first_; // position of the oldest frame held
    std::int64_t position_ = 0;
    std::vector<float> filter_;
    std::vector<std::vector<float>> held_; // one per channel
};
} // namespace deejai::media::detail
