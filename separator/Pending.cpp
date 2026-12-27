// Only what the acceptance tests need to link. Each part is replaced by its own file (#435).
#include "Checkpoint.h"
#include "Program.h"
#include "SegmentSpectrum.h"

#include <ostream>

namespace deejai::separator
{
struct SegmentSpectrum::Plans
{
};

SegmentSpectrum::SegmentSpectrum() = default;
SegmentSpectrum::~SegmentSpectrum() = default;

void SegmentSpectrum::forward(std::span<const float>, std::span<float>, std::span<float>)
{
    throw std::logic_error("Not written yet");
}

void SegmentSpectrum::addInverse(std::span<const float>, std::span<const float>, std::span<float>)
{
    throw std::logic_error("Not written yet");
}

std::map<std::string, Tensor> readCheckpoint(const std::filesystem::path &, std::string_view, const CheckpointLimits &)
{
    throw std::logic_error("Not written yet");
}

void separate(std::int64_t, int, const ReadFrames &, SegmentModel &, const WriteFrames &,
              const std::function<void(double)> &)
{
    throw std::logic_error("Not written yet");
}

std::vector<std::string> programArguments(int argc, char **argv)
{
    return {argv + 1, argv + argc};
}

ExitCode runSeparator(std::span<const std::string>, const ProgramOptions &, std::ostream &output)
{
    output << "{\"type\":\"error\",\"code\":\"failed\",\"message\":\"Not written yet\"}" << std::endl;
    return ExitCode::Failed;
}
} // namespace deejai::separator
