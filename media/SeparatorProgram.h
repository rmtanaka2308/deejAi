#pragma once

#include "StemSeparator.h"

#include <filesystem>

namespace deejai::media
{
// Separates in another process, so that its memory and its faults stay out of the sound (ADR 0015). The process ends
// with a cancellation, without being asked, and also when this one dies.
class SeparatorProgram final : public StemSeparator
{
  public:
    // Both may be missing, also later: then separate() says Unavailable. See separator/Program.h for the program.
    SeparatorProgram(std::filesystem::path program, std::filesystem::path weights);

    SeparatorIdentity identity() const override;
    SeparationResult separate(const SeparationRequest &request) override;

  private:
    const std::filesystem::path program_, weights_;
};
} // namespace deejai::media
