#pragma once
#include <catch2/catch_test_macros.hpp>
#include <juce_audio_devices/juce_audio_devices.h>
#include <utility>

namespace
{
struct TestDevice final : juce::AudioIODevice
{
    TestDevice(const juce::String &name, int count) : AudioIODevice(name, "Test"), channels(count)
    {
    }
    const int channels;
    int size = 0, queries = 0;
    double hz = 0;
    juce::BigInteger active;
    juce::AudioIODeviceCallback *callback = nullptr;
    juce::StringArray getOutputChannelNames() override
    {
        juce::StringArray names;
        for (int i = 0; i < channels; ++i)
            names.add(juce::String(i + 1));
        return names;
    }
    juce::StringArray getInputChannelNames() override
    {
        return {};
    }
    juce::Array<double> getAvailableSampleRates() override
    {
        return getName() == "B" ? juce::Array<double>{44100.0} : juce::Array<double>{44100.0, 48000.0};
    }
    juce::Array<int> getAvailableBufferSizes() override
    {
        return {256, 512};
    }
    int getDefaultBufferSize() override
    {
        return 512;
    }
    juce::String open(const juce::BigInteger &, const juce::BigInteger &outputs, double frequency, int frames) override
    {
        if (!getAvailableSampleRates().contains(frequency) || !getAvailableBufferSizes().contains(frames))
            return "Unsupported format";
        hz = frequency;
        size = frames;
        active = outputs;
        active.setRange(channels, std::max(0, outputs.getHighestBit() + 1 - channels), false);
        return {};
    }
    void close() override
    {
        stop();
        size = 0;
    }
    bool isOpen() override
    {
        return size > 0;
    }
    void start(juce::AudioIODeviceCallback *next) override
    {
        stop();
        callback = next;
        if (callback)
            callback->audioDeviceAboutToStart(this);
    }
    void stop() override
    {
        if (auto *old = std::exchange(callback, nullptr))
            old->audioDeviceStopped();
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
        return size;
    }
    double getCurrentSampleRate() override
    {
        return hz;
    }
    int getCurrentBitDepth() override
    {
        return 32;
    }
    juce::BigInteger getActiveOutputChannels() const override
    {
        return active;
    }
    juce::BigInteger getActiveInputChannels() const override
    {
        return {};
    }
    int getOutputLatencyInSamples() override
    {
        ++queries;
        return getName() == "B" ? 91 : 317;
    }
    int getInputLatencyInSamples() override
    {
        return 0;
    }

    juce::AudioBuffer<float> deliver(int frames)
    {
        REQUIRE(callback);
        juce::AudioBuffer<float> out(active.countNumberOfSetBits(), frames);
        for (int ch = 0; ch < out.getNumChannels(); ++ch)
            std::fill_n(out.getWritePointer(ch), frames, 2.0f);
        const int before = queries;
        callback->audioDeviceIOCallbackWithContext(nullptr, 0, out.getArrayOfWritePointers(), out.getNumChannels(),
                                                   frames, {});
        REQUIRE(queries == before);
        return out;
    }
};

struct TestDeviceType final : juce::AudioIODeviceType
{
    TestDeviceType() : AudioIODeviceType("Test")
    {
    }
    juce::String current = "A";
    int channels = 2;
    void changeTo(juce::String name)
    {
        current = name;
        callDeviceChangeListeners();
    }
    void scanForDevices() override
    {
    }
    juce::StringArray getDeviceNames(bool input) const override
    {
        return input || current.isEmpty() ? juce::StringArray{} : juce::StringArray{current};
    }
    int getDefaultDeviceIndex(bool input) const override
    {
        return input || current.isEmpty() ? -1 : 0;
    }
    int getIndexOfDevice(juce::AudioIODevice *device, bool input) const override
    {
        return device ? getDeviceNames(input).indexOf(device->getName()) : -1;
    }
    bool hasSeparateInputsAndOutputs() const override
    {
        return true;
    }
    juce::AudioIODevice *createDevice(const juce::String &name, const juce::String &) override
    {
        return name.isNotEmpty() && name == current ? new TestDevice(name, channels) : nullptr;
    }
};

struct TestManager final : juce::AudioDeviceManager
{
    TestDeviceType *type = nullptr;
    void createAudioDeviceTypes(juce::OwnedArray<juce::AudioIODeviceType> &types) override
    {
        type = new TestDeviceType;
        types.add(type);
    }
    TestDevice &device()
    {
        auto *d = dynamic_cast<TestDevice *>(getCurrentAudioDevice());
        REQUIRE(d);
        return *d;
    }
};
} // namespace
