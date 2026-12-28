#pragma once

#include "StemSeparator.h"

#include <filesystem>
#include <functional>
#include <optional>
#include <string>

namespace deejai::media
{
// Separates in another process, so that its memory and its faults stay out of the sound (ADR 0015). The process ends
// with a cancellation, without being asked, and also when this one dies.
class SeparatorProgram final : public StemSeparator
{
  public:
    // Both may be missing, also later. See separator/Program.h for the program. Without the SHA-256 of the weights,
    // only the program notices that they have something else inside. missing() calls weightsUnreadable, on its thread,
    // when they are there and cannot be read, and not because another program holds them.
    SeparatorProgram(std::filesystem::path program, std::filesystem::path weights, std::string weightsSha256 = {},
                     std::function<void()> weightsUnreadable = {});

    SeparatorIdentity identity() const override;
    // Opens the program and reads the weights whole, and deletes them if they are not those of the model. Memory that
    // is too little only shows up in separate().
    std::optional<SeparationError> missing(const std::function<void()> &poll) const override;
    SeparationResult separate(const SeparationRequest &request) override;

  private:
    const std::filesystem::path program_, weights_;
    const std::string weightsSha256_;
    const std::function<void()> weightsUnreadable_;
};
} // namespace deejai::media
