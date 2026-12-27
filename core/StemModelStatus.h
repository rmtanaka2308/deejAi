#pragma once

#include "ProjectModel.h"

#include <cstdint>

namespace deejai
{
// The model that separates voice and instruments (RF-21). It is not part of the app: the person accepts its terms and
// downloads it once in each computer.
struct StemModelStatus
{
    enum class State
    {
        Missing,
        Downloading,
        Ready,
    };
    State state = State::Missing;
    // Whether the person ever accepted. Then nobody asks again, not even after a download that did not end.
    bool accepted = false;
    std::uint64_t downloadBytes = 0;
    // Only while downloading.
    Id jobId{};

    bool operator==(const StemModelStatus &) const = default;
};
} // namespace deejai
