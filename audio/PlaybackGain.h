#pragma once
#include "AudioHandoff.h"
#include "AutomationLine.h"
#include "PlaybackTransport.h"
#include <cmath>
#include <stdexcept>
#include <tracktion_engine/tracktion_engine.h>

namespace deejai
{
class PlaybackGain final : public tracktion::Plugin
{
    // Everything that sets the gain of one channel. Immutable, so a block never mixes two edits.
    struct Level
    {
        std::vector<AutomationPoint> curve;
        double volumeDb;
        std::uint64_t version;
    };
    // A straight line in dB is a constant ratio between neighbouring samples.
    struct GainLine
    {
        double gain;
        double ratio;
        int length;
    };
    // Leads from the last gain heard to the curve after an edit. `target` is where the curve was at that sample.
    struct Fade
    {
        double from = 0, last = 0, target = 0;
        int remaining = 0;
    };

    const PlaybackTransport &transport;
    AudioHandoff<Level> levels{Level{{{0, 0}}, 0, 1}};

    // Set before the graph runs. After that only the live graph touches `heard` and `live`.
    double rate = 0;
    int fadeLength = 1;
    std::uint64_t heard = 0;
    Fade live;

    static GainLine gainAt(const Level &level, std::int64_t sample, double samplesPerBeat) noexcept
    {
        const auto line = automationAt(level.curve, sample, samplesPerBeat);
        // The floor is exact silence, whatever the fixed volume adds. A sloped line leaves it on the next sample.
        if (line.value <= kMinVolumeDb)
            return {0, 1, line.perSample == 0 ? line.length : 1};
        return {std::pow(10.0, (line.value + level.volumeDb) / 20.0),
                line.perSample == 0 ? 1.0 : std::pow(10.0, line.perSample / 20.0), line.length};
    }

    void apply(const Level &level, const tracktion::PluginRenderContext &context, std::int64_t position,
               double samplesPerBeat, Fade &fade) const noexcept
    {
        auto &buffer = *context.destBuffer;
        for (int done = 0; done < context.bufferNumSamples;)
        {
            const auto line = gainAt(level, position + done, samplesPerBeat);
            const int start = context.bufferStartSample + done;
            const int count = std::min(line.length, context.bufferNumSamples - done);
            done += count;
            if (line.ratio == 1 && fade.remaining == 0)
            {
                buffer.applyGain(start, count, static_cast<float>(line.gain));
                fade.last = fade.target = line.gain;
                continue;
            }
            auto *const *channels = buffer.getArrayOfWritePointers();
            double gain = line.gain;
            for (int i = start; i < start + count; ++i, gain *= line.ratio)
            {
                fade.last = fade.target = gain;
                if (fade.remaining > 0)
                    fade.last = fade.from + (gain - fade.from) * (1 - double(--fade.remaining) / fadeLength);
                for (int channel = 0; channel < buffer.getNumChannels(); ++channel)
                    channels[channel][i] *= static_cast<float>(fade.last);
            }
        }
    }

    void setLevel(double volumeDb, const std::vector<AutomationCurve> &automation)
    {
        static const std::vector<AutomationPoint> flat{{0, 0}}, silent{{0, kMinVolumeDb}};
        const auto *curve = &flat;
        for (const auto &candidate : automation)
            if (candidate.param == "volumeDb")
                curve = &candidate.points;
        if (volumeDb <= kMinVolumeDb)
            curve = &silent;
        const auto &latest = levels.latest();
        // Every edit in the project comes through here. Most leave this channel alone.
        if (latest.volumeDb == volumeDb && latest.curve == *curve)
            levels.collect();
        else
            levels.publish({*curve, volumeDb, latest.version + 1});
    }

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
    static void publish(tracktion::PluginList &list, double volumeDb, const std::vector<AutomationCurve> &automation)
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
        plugin->setLevel(volumeDb, automation);
    }

    void initialise(const tracktion::PluginInitialisationInfo &info) override
    {
        rate = info.sampleRate;
        fadeLength = std::max(1, static_cast<int>(rate * 0.004));
        heard = 0;
    }
    void deinitialise() override
    {
    }

    void applyToBuffer(const tracktion::PluginRenderContext &context) noexcept override
    {
        if (!context.destBuffer)
            return;
        const auto start = context.editTime.getStart();
        const auto position = tracktion::toSamples(start, rate);
        // Tracktion swaps its tempo between blocks and moves the playhead to the same beat in the next one.
        // Reading the tempo it is playing, not a copy of ours, keeps the curve on that beat too.
        const double samplesPerBeat = 60.0 * rate / edit.tempoSequence.getInternalSequence().getBpmAt(start);

        // Offline renders share the plugin but never touch the live fade. The message thread waits for them.
        if (context.isRendering)
        {
            Fade none;
            apply(levels.latest(), context, position, samplesPerBeat, none);
            return;
        }

        const AudioHandoff<Level>::Reading reading(levels);
        const auto &level = *reading;
        if (heard == 0 || transport.starting() || !context.isPlaying)
        {
            // On a jump the transport already crossfades the old tail with the new attack.
            live.remaining = 0;
        }
        else if (heard != level.version)
        {
            // An edit elsewhere on the curve changes nothing here: it must not smooth what was drawn, nor
            // restart a ramp in progress. So compare with the old curve, not with the gain heard.
            const double expected = gainAt(level, position - 1, samplesPerBeat).gain;
            if (std::abs(live.target - expected) > 1e-6)
            {
                live.from = live.last;
                live.remaining = fadeLength;
            }
        }
        heard = level.version;
        apply(level, context, position, samplesPerBeat, live);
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
