#pragma once
#include "AudioHandoff.h"
#include "AutomationLine.h"
#include "Equalizer.h"
#include "PlaybackTransport.h"
#include <cmath>
#include <stdexcept>
#include <tracktion_engine/tracktion_engine.h>

namespace deejai
{
// The EQ and then the volume of one channel, a track or the master. One plugin does both, so an EQ adds no node to
// the graph and changing it never rebuilds the graph.
class PlaybackGain final : public tracktion::Plugin
{
    // The filters of one EQ. The audio thread changes them in place, but only ever reaches them through a level.
    // The levels share them, so they are born and freed on the message thread, with the last level that has them.
    struct LiveEq
    {
        Equalizer filters;
        // The version whose settings left the sound untouched in the last block, or zero.
        std::atomic<std::uint64_t> flatAt{0};
    };
    struct Eq
    {
        EqSettings settings;
        std::shared_ptr<LiveEq> live;
        // A removed EQ goes flat first, because cutting it would click. This is the version that removed it.
        std::uint64_t removedAt = 0;
    };
    // Everything that sets the sound of one channel. Immutable, so a block never mixes two edits.
    struct Level
    {
        std::vector<AutomationPoint> curve;
        double volumeDb;
        std::uint64_t version;
        std::vector<Eq> eqs{};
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
    int fadeLength = 1, eqFadeLength = 1;
    std::uint64_t heard = 0;
    Fade live;
    // Filters of the current offline render, one for each EQ of the latest level.
    std::vector<Equalizer> offline;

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

    // The filters of each EQ stay with its id, so an edit continues from what is being heard.
    std::vector<Eq> nextEqs(std::vector<EqSettings> wanted, const Level &latest) const
    {
        std::vector<Eq> next;
        for (auto &settings : wanted)
        {
            const auto old = std::find_if(latest.eqs.begin(), latest.eqs.end(),
                                          [&](const Eq &eq) { return eq.settings.id == settings.id; });
            next.push_back({std::move(settings), old != latest.eqs.end() ? old->live : std::make_shared<LiveEq>()});
        }
        for (const auto &old : latest.eqs)
        {
            if (std::any_of(next.begin(), next.end(), [&](const Eq &eq) { return eq.live == old.live; }))
                continue;
            const auto removedAt = old.removedAt != 0 ? old.removedAt : latest.version + 1;
            if (old.live->flatAt.load() < removedAt)
                next.push_back({EqSettings{old.settings.id, {}, old.settings.lowCorner, old.settings.highCorner},
                                old.live, removedAt});
        }
        std::sort(next.begin(), next.end(), [](const Eq &a, const Eq &b) { return a.settings.id < b.settings.id; });
        return next;
    }

    void setLevel(double volumeDb, const std::vector<Effect> &effects, const std::vector<AutomationCurve> &automation,
                  double sampleRate)
    {
        static const std::vector<AutomationPoint> flat{{0, 0}}, silent{{0, kMinVolumeDb}};
        const auto *curve = &flat;
        for (const auto &candidate : automation)
            if (candidate.param == "volumeDb")
                curve = &candidate.points;
        if (volumeDb <= kMinVolumeDb)
            curve = &silent;
        const auto &latest = levels.latest();
        auto eqs = nextEqs(readEqs(effects, automation, sampleRate), latest);
        // Every edit in the project comes through here. Most leave this channel alone.
        if (latest.volumeDb == volumeDb && latest.curve == *curve &&
            std::equal(eqs.begin(), eqs.end(), latest.eqs.begin(), latest.eqs.end(),
                       [](const Eq &a, const Eq &b) { return a.settings == b.settings && a.removedAt == b.removedAt; }))
            levels.collect();
        else
            levels.publish({*curve, volumeDb, latest.version + 1, std::move(eqs)});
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
    static void publish(tracktion::PluginList &list, double volumeDb, const std::vector<Effect> &effects,
                        const std::vector<AutomationCurve> &automation, double sampleRate)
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
        plugin->setLevel(volumeDb, effects, automation, sampleRate);
    }

    // Message thread, before each offline render. It gets filters of its own, so it neither hears nor disturbs
    // the live ones, and two renders of the same range are equal.
    static void beginRender(tracktion::PluginList &list)
    {
        if (auto *plugin = list.findFirstPluginOfType<PlaybackGain>())
            plugin->offline = std::vector<Equalizer>(plugin->levels.latest().eqs.size());
    }

    void initialise(const tracktion::PluginInitialisationInfo &info) override
    {
        rate = info.sampleRate;
        fadeLength = std::max(1, static_cast<int>(rate * 0.004));
        // In 4 ms, a corner that crosses its whole range would click.
        eqFadeLength = std::max(1, static_cast<int>(rate * 0.02));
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

        const Equalizer::Block block{context.destBuffer->getArrayOfWritePointers(),
                                     std::min(context.destBuffer->getNumChannels(), 2),
                                     context.bufferStartSample,
                                     context.bufferNumSamples,
                                     position,
                                     samplesPerBeat,
                                     eqFadeLength};

        // Offline renders share the plugin but never touch the live fade. The message thread waits for them.
        if (context.isRendering)
        {
            const auto &eqs = levels.latest().eqs;
            for (std::size_t i = 0; i < std::min(eqs.size(), offline.size()); ++i)
                offline.data()[i].process(eqs.data()[i].settings, false, block);
            Fade none;
            apply(levels.latest(), context, position, samplesPerBeat, none);
            return;
        }

        const AudioHandoff<Level>::Reading reading(levels);
        const auto &level = *reading;
        // Tracktion also starts over inside a sound that goes on, as when a file is replaced, and calls initialise().
        // The filters must not start over there: until they learn the bass again, it would come back at once.
        const bool cut = transport.starting() || !context.isPlaying;
        for (std::size_t i = 0; i < level.eqs.size(); ++i)
        {
            const auto &eq = level.eqs.data()[i];
            if (cut)
                eq.live->filters.reset();
            const bool flat = eq.live->filters.process(eq.settings, heard != level.version, block);
            eq.live->flatAt.store(flat ? level.version : 0);
        }
        if (cut || heard == 0)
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
