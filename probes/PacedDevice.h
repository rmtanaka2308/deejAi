#pragma once
// Plays the part of the sound card: one callback per period, on its own thread.
#include <chrono>
#include <functional>
#include <juce_audio_basics/juce_audio_basics.h>
#include <memory>
#include <string>

struct PacedDeviceOptions
{
    int sampleRate = 48000;
    int blockSize = 256;
    // Windows: MMCSS "Pro Audio", as WASAPI does in the app. When refused, the device still runs.
    bool audioPriority = true;
    // Only a test changes it, to see the device run without MMCSS.
    std::wstring priorityLibrary = L"avrt.dll";
    // Runs when the block is due, before its start is noted. The block meter uses it to cause a late start.
    std::function<void()> beforeStart;
};

struct BlockTiming
{
    using Clock = std::chrono::steady_clock;
    Clock::time_point due;
    Clock::time_point start;
    // Whole periods lost since the previous block.
    int missedPeriods = 0;
};

class PacedDevice
{
  public:
    using Callback = std::function<void(juce::AudioBuffer<float> &, juce::MidiBuffer &, const BlockTiming &)>;

    PacedDevice(PacedDeviceOptions options, Callback callback);
    // Waits for the block in progress.
    ~PacedDevice();

    // Known once the first callback has run.
    bool audioPriorityActive() const noexcept;

  private:
    struct State;
    std::unique_ptr<State> state;
};
