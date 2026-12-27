#pragma once

#include "Separation.h"

#include <memory>
#include <span>

namespace deejai::separator
{
// The spectrum that the model takes and gives back, as in _spec and _ispec of HTDemucs: periodic Hann window of 4096,
// step of 1024, divided by the square root of 4096, mirrored at both ends and without the highest bin.
class SegmentSpectrum
{
  public:
    static constexpr int kWindow = 4096;
    static constexpr int kStep = 1024;
    static constexpr int kBins = 2048;
    static constexpr int kColumns = 336;
    static constexpr std::size_t kValues = std::size_t{kBins} * kColumns;

    SegmentSpectrum();
    ~SegmentSpectrum();

    // One channel of kSegmentFrames. Each part has kBins rows of kColumns.
    void forward(std::span<const float> samples, std::span<float> real, std::span<float> imaginary);

    // Adds the sound to what is already in samples. The first and last 1536 frames come back quieter than they were,
    // as in the original, which has no columns beyond the ends. The model learned with that.
    void addInverse(std::span<const float> real, std::span<const float> imaginary, std::span<float> samples);

  private:
    struct Plans;
    std::unique_ptr<Plans> plans_;
};
} // namespace deejai::separator
