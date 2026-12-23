#pragma once
#include "PlaybackTransport.h"
#include <atomic>
#include <cmath>
#include <stdexcept>
#include <tracktion_engine/tracktion_engine.h>

namespace deejai
{
class PlaybackGain final : public tracktion::Plugin
{
    const PlaybackTransport &transport;
    // The entire channel snapshot fits in one word. No ownership crosses the audio boundary.
    static_assert(std::atomic<float>::is_always_lock_free);
    std::atomic<float> level{1.0f};
    juce::SmoothedValue<float> ramp{1.0f};

  public:
    static constexpr auto type = "deejaiGain";

    PlaybackGain(tracktion::PluginCreationInfo info, const PlaybackTransport &clock) : Plugin(info), transport(clock)
    {
    }
    ~PlaybackGain() override
    {
        notifyListenersOfDeletion();
    }

    // Message thread. Only the first insertion changes the graph.
    static void publish(tracktion::PluginList &list, double db)
    {
        auto *plugin = list.findFirstPluginOfType<PlaybackGain>();
        if (!plugin)
        {
            juce::ValueTree state(tracktion::IDs::PLUGIN);
            state.setProperty(tracktion::IDs::type, type, nullptr);
            const auto inserted = list.insertPlugin(state, -1);
            plugin = dynamic_cast<PlaybackGain *>(inserted.get());
            if (!plugin)
                throw std::runtime_error("Cannot insert playback gain");
        }
        const float gain = db <= kMinVolumeDb ? 0.0f : static_cast<float>(std::pow(10.0, db / 20.0));
        plugin->level.store(gain, std::memory_order_relaxed);
    }

    void initialise(const tracktion::PluginInitialisationInfo &info) override
    {
        ramp.reset(info.sampleRate, 0.004);
        ramp.setCurrentAndTargetValue(level.load(std::memory_order_relaxed));
    }
    void deinitialise() override
    {
    }

    void applyToBuffer(const tracktion::PluginRenderContext &context) noexcept override
    {
        auto *buffer = context.destBuffer;
        if (!buffer)
            return;
        const float gain = level.load(std::memory_order_relaxed);
        const int start = context.bufferStartSample, frames = context.bufferNumSamples;
        // Offline renders share the plugin but never consume the live ramp or transport.
        if (context.isRendering)
        {
            buffer->applyGain(start, frames, gain);
            return;
        }
        // On a jump the transport already crossfades the old tail with the new attack.
        if (transport.starting() || !context.isPlaying)
            ramp.setCurrentAndTargetValue(gain);
        else
            ramp.setTargetValue(gain);

        int i = 0;
        for (; i < frames && ramp.isSmoothing(); ++i)
        {
            const auto value = ramp.getNextValue();
            for (int channel = 0; channel < buffer->getNumChannels(); ++channel)
                buffer->getWritePointer(channel)[start + i] *= value;
        }
        if (i < frames)
            buffer->applyGain(start + i, frames - i, gain);
    }

    bool shouldMeasureCpuUsage() const noexcept override
    {
        return false;
    }
    BusLayout getBusses() const override
    {
        return BusLayout::singlePassThrough();
    }
    int getNumOutputChannelsGivenInputs(int inputs) override
    {
        return inputs;
    }
    juce::String getName() const override
    {
        return "Volume";
    }
    juce::String getPluginType() override
    {
        return type;
    }
    juce::String getSelectableDescription() override
    {
        return getName();
    }
};
} // namespace deejai
