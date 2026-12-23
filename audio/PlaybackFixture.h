#pragma once
// Shared by the sources of playback_tests.
#include "PlaybackImpl.h"
#include <chrono>

namespace deejai
{
struct PlaybackTestAccess
{
    static auto &get(PlaybackEngine &engine)
    {
        return *engine.impl;
    }
};
} // namespace deejai

namespace deejai::playback_test
{
inline constexpr int rate = 48000, block = 256;
inline constexpr int length = rate * 8;
// Live sound leaves the engine this many samples after the graph makes it.
inline constexpr int delay = MasterLimiter::lookAhead;

inline std::filesystem::path toPath(const juce::File &file)
{
    const auto *utf8 = file.getFullPathName().toRawUTF8();
    return std::filesystem::path(reinterpret_cast<const char8_t *>(utf8));
}

struct Fixture
{
    juce::ScopedJuceInitialiser_GUI gui;
    juce::TemporaryFile file{".wav"};
    PlaybackEngine::ResolvePath resolve = [this](const std::string &path) {
        return toPath(file.getFile().getSiblingFile(path));
    };
    PlaybackEngine engine{resolve};
    ProjectSnapshot project;
    Id media = generateId(), first = generateId(), second = generateId();
    Fixture()
    {
        project.id = generateId();
        project.media.push_back({media, file.getFile().getFileName().toStdString(), "sha256:a", length});
        project.tracks.push_back({generateId(), "A", {}, {}, {{first, media, 0, length}}});
    }
};

inline void pump(int ms)
{
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
}

template <class Pred> bool waitUntil(Pred &&pred, int timeoutMs = 5000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (!pred())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        pump(10);
    }
    return true;
}
} // namespace deejai::playback_test
