#pragma once

#include <cstdint>
#include <random>
#include <vector>

namespace deejai::separator::test
{
struct Song
{
    int sampleRate = 44100;
    int channels = 2;
    std::vector<float> samples; // interleaved

    std::int64_t frames() const
    {
        return static_cast<std::int64_t>(samples.size()) / channels;
    }
};

// The same on every system, between -0.5 and 0.5.
inline Song noise(std::int64_t frames, int channels, std::uint32_t seed = 1)
{
    std::mt19937 random(seed);
    Song song;
    song.channels = channels;
    song.samples.resize(static_cast<std::size_t>(frames * channels));
    for (auto &sample : song.samples)
        sample = static_cast<float>(random() / 4294967296.0 - 0.5);
    return song;
}

// How much of the song goes to each stem of the false model, in the order of the model.
inline constexpr float kGains[] = {0.5f, 0.25f, -0.125f, 2.0f};
} // namespace deejai::separator::test
