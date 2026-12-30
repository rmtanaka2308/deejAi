#pragma once

#include "StemSeparator.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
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
    // only the program notices that they have something else inside. missing() calls weightsUnusable, on its thread,
    // when they are there but are not those of the model or cannot be read, unless another program holds them.
    SeparatorProgram(std::filesystem::path program, std::filesystem::path weights, std::string weightsSha256 = {},
                     std::function<void()> weightsUnusable = {});

    SeparatorIdentity identity() const override;
    // Opens the program and reads the weights whole. Memory that is too little only shows up in separate().
    std::optional<SeparationError> missing(const std::function<void()> &poll) const override;
    SeparationResult separate(const SeparationRequest &request) override;

  private:
    struct VerifiedStamp
    {
        std::uintmax_t programSize = 0;
        std::filesystem::file_time_type programTime{};
        std::uintmax_t weightsSize = 0;
        std::filesystem::file_time_type weightsTime{};
        bool operator==(const VerifiedStamp &) const = default;
    };
    std::optional<VerifiedStamp> currentStamp() const;

    const std::filesystem::path program_, weights_;
    const std::string weightsSha256_;
    const std::function<void()> weightsUnusable_;
    mutable std::mutex verifiedMutex_;
    mutable std::optional<VerifiedStamp> verified_;
};
} // namespace deejai::media
