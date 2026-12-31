#pragma once
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

namespace juce
{
class AudioDeviceManager;
}

namespace deejai
{
class PlaybackEngine;

// Lock-free SPSC stereo ring buffer tap for mirroring post-gain main output to CueOutput.
// Producer: main AudioOutput audio callback. Consumer: CueOutput audio callback.
// Zero allocations, zero locks.
class AudioMirrorTap
{
  public:
    static constexpr std::uint32_t kCapacity = 8192;
    static constexpr std::uint32_t kMask = kCapacity - 1;
    static_assert((kCapacity & kMask) == 0, "kCapacity must be a power of two");
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
    static_assert(std::atomic<double>::is_always_lock_free);
    static_assert(std::atomic<bool>::is_always_lock_free);

    void setEnabled(bool on) noexcept
    {
        enabled_.store(on, std::memory_order_release);
    }

    bool isEnabled() const noexcept
    {
        return enabled_.load(std::memory_order_acquire);
    }

    void setSampleRate(double rate) noexcept
    {
        sampleRate_.store(rate, std::memory_order_release);
    }

    double sampleRate() const noexcept
    {
        return sampleRate_.load(std::memory_order_acquire);
    }

    // Producer (main audio thread) only. Never allocates or locks.
    // If right is null, left is duplicated to both channels (mono source).
    void write(const float *left, const float *right, int frames) noexcept
    {
        if (frames <= 0 || !enabled_.load(std::memory_order_acquire))
            return;
        const auto w = writePos_.load(std::memory_order_relaxed);
        const auto r = readPos_.load(std::memory_order_acquire);
        const std::uint64_t used = w >= r ? (w - r) : 0;
        const std::uint64_t freeSpace = used < kCapacity ? (kCapacity - used) : 0;
        const std::uint64_t count = std::min<std::uint64_t>(static_cast<std::uint64_t>(frames), freeSpace);
        for (std::uint64_t i = 0; i < count; ++i)
        {
            const std::uint32_t slot = static_cast<std::uint32_t>((w + i) & kMask);
            const float lSample = left ? left[i] : 0.0f;
            const float rSample = right ? right[i] : lSample;
            left_[slot] = lSample;
            right_[slot] = rSample;
        }
        writePos_.store(w + count, std::memory_order_release);
    }

    // Consumer (cue audio thread) only. Never allocates or locks.
    int read(float *outLeft, float *outRight, int frames) noexcept
    {
        if (frames <= 0)
            return 0;
        const auto r = readPos_.load(std::memory_order_relaxed);
        const auto w = writePos_.load(std::memory_order_acquire);
        const std::uint64_t avail = w >= r ? (w - r) : 0;
        const std::uint64_t count = std::min<std::uint64_t>(static_cast<std::uint64_t>(frames), avail);
        for (std::uint64_t i = 0; i < count; ++i)
        {
            const std::uint32_t slot = static_cast<std::uint32_t>((r + i) & kMask);
            if (outLeft)
                outLeft[i] = left_[slot];
            if (outRight)
                outRight[i] = right_[slot];
        }
        readPos_.store(r + count, std::memory_order_release);
        return static_cast<int>(count);
    }

    // Consumer (cue audio thread) only.
    std::uint64_t available() const noexcept
    {
        const auto w = writePos_.load(std::memory_order_acquire);
        const auto r = readPos_.load(std::memory_order_relaxed);
        return w >= r ? (w - r) : 0;
    }

    // Consumer (cue audio thread) only. Advances readPos by up to count available frames.
    void discard(std::uint64_t count) noexcept
    {
        const auto r = readPos_.load(std::memory_order_relaxed);
        const auto w = writePos_.load(std::memory_order_acquire);
        const std::uint64_t avail = w >= r ? (w - r) : 0;
        readPos_.store(r + std::min(count, avail), std::memory_order_release);
    }

  private:
    std::array<float, kCapacity> left_{};
    std::array<float, kCapacity> right_{};
    std::atomic<std::uint64_t> writePos_{0};
    std::atomic<std::uint64_t> readPos_{0};
    std::atomic<double> sampleRate_{48000.0};
    std::atomic<bool> enabled_{false};
};

// Message thread only. Apply the project first. Both objects must outlive the output.
// The manager is dedicated to this output. Destroy the output before changing projects.
class AudioOutput
{
  public:
    AudioOutput(PlaybackEngine &, juce::AudioDeviceManager &);
    ~AudioOutput();
    bool openDefault();
    // Lists available output device names from the current JUCE device type.
    std::vector<std::string> outputDevices() const;
    // Empty string selects the system default output device; otherwise selects the named device and reopens cleanly.
    bool setDevice(const std::string &name);
    // Configured output device name, or "" when following the system default.
    std::string currentDevice() const;
    // True while a device is attached and running. It reopens on its own after a device appears.
    bool isOpen() const;
    // Waits for silence to reach the ear. Stop the engine first, call listenForSilence() once, and then ask isSilent()
    // until it says yes: from there on, closing the device cuts no sound. Without a device it is silent at once.
    void listenForSilence();
    bool isSilent() const;
    // The volume of this output, linear, from 0 (silence) to 1 (the sound of the project, untouched), which is also how
    // it starts. The sound gets there in about 20 ms. Without a device, the next one starts there at once.
    void setGain(float gain);
    // Lock-free post-gain stereo output tap for CueOutput mirroring.
    AudioMirrorTap &mirrorTap() noexcept;
    const AudioMirrorTap &mirrorTap() const noexcept;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl;
};
} // namespace deejai
