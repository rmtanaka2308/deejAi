#pragma once

#include <span>
#include <vector>

namespace deejai::media::detail
{
constexpr int modelRate = 22050;
constexpr int framesPerSecond = 50;
constexpr int bands = 128;
std::vector<float> logMel(std::span<const float> mono);
} // namespace deejai::media::detail
