#pragma once

#include <cstdint>
#include <filesystem>
#include <map>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace deejai::separator
{
struct Tensor
{
    std::vector<std::int64_t> shape;
    std::vector<float> values;
};

enum class CheckpointProblem
{
    Missing,
    // Not the file that was asked for. Nothing in it was interpreted.
    WrongHash,
    TooLarge,
    Damaged,
    // It uses an opcode or a name outside the closed list of ADR 0015.
    Forbidden,
};

class CheckpointError : public std::runtime_error
{
  public:
    CheckpointError(CheckpointProblem problem, const std::string &message)
        : std::runtime_error(message), problem_(problem)
    {
    }

    CheckpointProblem problem() const noexcept
    {
        return problem_;
    }

  private:
    CheckpointProblem problem_;
};

// The official file has 84 MB and 42 million values in 533 tensors.
struct CheckpointLimits
{
    std::uint64_t fileBytes = 100'000'000;
    std::uint64_t pickleBytes = 1'000'000;
    std::uint64_t values = 50'000'000;
};

// Reads the half-precision tensors under "state" in a PyTorch checkpoint, which is a ZIP with a pickle inside. The
// pickle is only read, never run: the names in it create nothing, and anything outside the closed list of opcodes and
// names is refused. The SHA-256, in lowercase hex, is checked over the same bytes and before anything else.
//
// Throws CheckpointError and std::bad_alloc, and nothing else.
std::map<std::string, Tensor> parseCheckpoint(std::span<const std::uint8_t> bytes, std::string_view sha256,
                                              const CheckpointLimits &limits = {});

// The same for a file, which it reads into memory once.
std::map<std::string, Tensor> readCheckpoint(const std::filesystem::path &path, std::string_view sha256,
                                             const CheckpointLimits &limits = {});
} // namespace deejai::separator
