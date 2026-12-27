#include "SeparatorProgram.h"

#include <utility>

namespace deejai::media
{
SeparatorProgram::SeparatorProgram(std::filesystem::path program, std::filesystem::path weights)
    : program_(std::move(program)), weights_(std::move(weights))
{
}

SeparatorIdentity SeparatorProgram::identity() const
{
    return {"htdemucs-955717e8", "1", 44100};
}

SeparationResult SeparatorProgram::separate(const SeparationRequest &)
{
    return {SeparationStatus::Error, SeparationError{SeparationErrorCode::Failed, "Not written yet (#483)"}};
}
} // namespace deejai::media
