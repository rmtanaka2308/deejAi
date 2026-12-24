#pragma once
#include <juce_audio_devices/juce_audio_devices.h>
#include <utility>

namespace deejai
{
// A sound device that goes on with the clock, like a real one, and throws the sound away.
class SilentDevice final : public juce::AudioIODevice, private juce::HighResolutionTimer
{
  public:
    static constexpr auto title = "Mudo";

    SilentDevice() : AudioIODevice(title, title)
    {
    }
    ~SilentDevice() override
    {
        close();
    }

    juce::StringArray getOutputChannelNames() override
    {
        return {"1", "2"};
    }
    juce::StringArray getInputChannelNames() override
    {
        return {};
    }
    juce::Array<double> getAvailableSampleRates() override
    {
        return {rate};
    }
    juce::Array<int> getAvailableBufferSizes() override
    {
        return {block};
    }
    int getDefaultBufferSize() override
    {
        return block;
    }
    juce::String open(const juce::BigInteger &, const juce::BigInteger &, double, int) override
    {
        opened = true;
        return {};
    }
    void close() override
    {
        stop();
        opened = false;
    }
    bool isOpen() override
    {
        return opened;
    }
    void start(juce::AudioIODeviceCallback *next) override
    {
        stop();
        if (next == nullptr)
            return;
        next->audioDeviceAboutToStart(this);
        callback = next;
        played = 0;
        startedAt = juce::Time::getMillisecondCounterHiRes();
        startTimer(5);
    }
    // stopTimer() waits for a block that is still being asked for.
    void stop() override
    {
        stopTimer();
        if (auto *last = std::exchange(callback, nullptr))
            last->audioDeviceStopped();
    }
    bool isPlaying() override
    {
        return callback != nullptr;
    }
    juce::String getLastError() override
    {
        return {};
    }
    int getCurrentBufferSizeSamples() override
    {
        return block;
    }
    double getCurrentSampleRate() override
    {
        return rate;
    }
    int getCurrentBitDepth() override
    {
        return 32;
    }
    juce::BigInteger getActiveOutputChannels() const override
    {
        juce::BigInteger both;
        both.setRange(0, 2, true);
        return both;
    }
    juce::BigInteger getActiveInputChannels() const override
    {
        return {};
    }
    int getOutputLatencyInSamples() override
    {
        return block;
    }
    int getInputLatencyInSamples() override
    {
        return 0;
    }

  private:
    static constexpr double rate = 48000;
    static constexpr int block = 480;

    void hiResTimerCallback() override
    {
        const auto passed = (juce::Time::getMillisecondCounterHiRes() - startedAt) / 1000 * rate;
        // After a long stop of the computer, the sound goes on from where it was.
        if (passed - played > rate / 2)
            played = passed;
        for (; played + block <= passed; played += block)
            callback->audioDeviceIOCallbackWithContext(nullptr, 0, sound.getArrayOfWritePointers(), 2, block, {});
    }

    juce::AudioBuffer<float> sound{2, block};
    juce::AudioIODeviceCallback *callback = nullptr;
    double startedAt = 0, played = 0;
    bool opened = false;
};

// The only device of the computer.
class SilentDevices final : public juce::AudioDeviceManager
{
    struct Type final : juce::AudioIODeviceType
    {
        Type() : AudioIODeviceType(SilentDevice::title)
        {
        }
        void scanForDevices() override
        {
        }
        juce::StringArray getDeviceNames(bool input) const override
        {
            return input ? juce::StringArray{} : juce::StringArray{SilentDevice::title};
        }
        int getDefaultDeviceIndex(bool input) const override
        {
            return input ? -1 : 0;
        }
        int getIndexOfDevice(juce::AudioIODevice *device, bool input) const override
        {
            return device == nullptr || input ? -1 : 0;
        }
        bool hasSeparateInputsAndOutputs() const override
        {
            return true;
        }
        juce::AudioIODevice *createDevice(const juce::String &, const juce::String &) override
        {
            return new SilentDevice;
        }
    };

    void createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType> &types) override
    {
        types.add(new Type);
    }
};
} // namespace deejai
