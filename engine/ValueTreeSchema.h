#pragma once

#include "ProjectModel.h"

#include <cstddef>
#include <cstdint>
#include <juce_data_structures/juce_data_structures.h>
#include <utility>

namespace deejai::schema
{
inline const juce::Identifier kProject("Project");
inline const juce::Identifier kMediaList("MediaList");
inline const juce::Identifier kMedia("Media");
inline const juce::Identifier kTracks("Tracks");
inline const juce::Identifier kTrack("Track");
inline const juce::Identifier kBuses("Buses");
inline const juce::Identifier kBus("Bus");
inline const juce::Identifier kMaster("Master");
inline const juce::Identifier kEffects("Effects");
inline const juce::Identifier kEffect("Effect");
inline const juce::Identifier kParams("Params");
inline const juce::Identifier kParam("Param");
inline const juce::Identifier kClips("Clips");
inline const juce::Identifier kClip("Clip");

inline const juce::Identifier kFormatVersion("formatVersion");
inline const juce::Identifier kId("id");
inline const juce::Identifier kName("name");
inline const juce::Identifier kSampleRate("sampleRate");
inline const juce::Identifier kBpm("bpm");
inline const juce::Identifier kTimeSigNumerator("timeSigNumerator");
inline const juce::Identifier kTimeSigDenominator("timeSigDenominator");

inline const juce::Identifier kPath("path");
inline const juce::Identifier kHash("hash");
inline const juce::Identifier kDurationSamples("durationSamples");

inline const juce::Identifier kVolumeDb("volumeDb");
inline const juce::Identifier kPan("pan");
inline const juce::Identifier kMute("mute");
inline const juce::Identifier kSolo("solo");
inline const juce::Identifier kOutput("output");

inline const juce::Identifier kType("type");
inline const juce::Identifier kValue("value");

inline const juce::Identifier kMediaId("mediaId");
inline const juce::Identifier kStartBeat("startBeat");
inline const juce::Identifier kLengthSamples("lengthSamples");
inline const juce::Identifier kSourceOffsetSamples("sourceOffsetSamples");
inline const juce::Identifier kFadeInBeats("fadeInBeats");
inline const juce::Identifier kFadeOutBeats("fadeOutBeats");

inline juce::String toJuceString(std::string_view sv)
{
    return juce::String::fromUTF8(sv.data(), static_cast<int>(sv.size()));
}

inline std::string toStdString(const juce::var &value)
{
    return value.toString().toStdString();
}

// On LP64 platforms (Linux/macOS), std::int64_t is `long` while juce::int64 is
// `long long`, making direct static_cast<std::int64_t>(var) ambiguous.
inline std::int64_t toInt64(const juce::var &value) noexcept
{
    return static_cast<std::int64_t>(static_cast<juce::int64>(value));
}

inline juce::ValueTree createProjectTree(const ProjectInit &init)
{
    juce::ValueTree root(kProject);
    root.setProperty(kFormatVersion, deejai::kFormatVersion, nullptr);
    root.setProperty(kId, toJuceString(init.id), nullptr);
    root.setProperty(kName, toJuceString(init.name), nullptr);
    root.setProperty(kSampleRate, init.sampleRate, nullptr);
    root.setProperty(kBpm, quantizeDouble(init.bpm), nullptr);
    root.setProperty(kTimeSigNumerator, init.timeSignature.numerator, nullptr);
    root.setProperty(kTimeSigDenominator, init.timeSignature.denominator, nullptr);

    root.appendChild(juce::ValueTree(kMediaList), nullptr);
    root.appendChild(juce::ValueTree(kTracks), nullptr);
    root.appendChild(juce::ValueTree(kBuses), nullptr);

    juce::ValueTree master(kMaster);
    master.setProperty(kVolumeDb, 0.0, nullptr);
    master.appendChild(juce::ValueTree(kEffects), nullptr);
    root.appendChild(master, nullptr);

    return root;
}

inline Effect readEffect(const juce::ValueTree &effectTree)
{
    Effect fx;
    fx.id = toStdString(effectTree[kId]);
    fx.type = toStdString(effectTree[kType]);
    const auto paramsTree = effectTree.getChildWithName(kParams);
    for (int i = 0; i < paramsTree.getNumChildren(); ++i)
    {
        const auto paramTree = paramsTree.getChild(i);
        fx.params.emplace(toStdString(paramTree[kName]), quantizeDouble(static_cast<double>(paramTree[kValue])));
    }
    return fx;
}

inline std::vector<Effect> readEffects(const juce::ValueTree &effectsTree)
{
    std::vector<Effect> effects;
    effects.reserve(static_cast<std::size_t>(effectsTree.getNumChildren()));
    for (int i = 0; i < effectsTree.getNumChildren(); ++i)
        effects.push_back(readEffect(effectsTree.getChild(i)));
    return effects;
}

inline Mixer readMixer(const juce::ValueTree &tree)
{
    Mixer mixer;
    mixer.volumeDb = quantizeDouble(static_cast<double>(tree[kVolumeDb]));
    mixer.pan = quantizeDouble(static_cast<double>(tree[kPan]));
    mixer.mute = static_cast<bool>(tree[kMute]);
    mixer.solo = static_cast<bool>(tree[kSolo]);
    mixer.output = toStdString(tree[kOutput]);
    return mixer;
}

inline Clip readClip(const juce::ValueTree &clipTree)
{
    Clip clip;
    clip.id = toStdString(clipTree[kId]);
    clip.mediaId = toStdString(clipTree[kMediaId]);
    clip.startBeat = quantizeDouble(static_cast<double>(clipTree[kStartBeat]));
    clip.lengthSamples = toInt64(clipTree[kLengthSamples]);
    clip.sourceOffsetSamples = toInt64(clipTree[kSourceOffsetSamples]);
    clip.fadeInBeats = quantizeDouble(static_cast<double>(clipTree[kFadeInBeats]));
    clip.fadeOutBeats = quantizeDouble(static_cast<double>(clipTree[kFadeOutBeats]));
    return clip;
}

inline ProjectSnapshot readSnapshot(const juce::ValueTree &root)
{
    ProjectSnapshot snap;
    snap.formatVersion = static_cast<int>(root[kFormatVersion]);
    snap.id = toStdString(root[kId]);
    snap.name = toStdString(root[kName]);
    snap.sampleRate = static_cast<int>(root[kSampleRate]);
    snap.tempo.bpm = quantizeDouble(static_cast<double>(root[kBpm]));
    snap.tempo.timeSignature.numerator = static_cast<int>(root[kTimeSigNumerator]);
    snap.tempo.timeSignature.denominator = static_cast<int>(root[kTimeSigDenominator]);

    const auto mediaList = root.getChildWithName(kMediaList);
    snap.media.reserve(static_cast<std::size_t>(mediaList.getNumChildren()));
    for (int i = 0; i < mediaList.getNumChildren(); ++i)
    {
        const auto m = mediaList.getChild(i);
        MediaItem item;
        item.id = toStdString(m[kId]);
        item.path = toStdString(m[kPath]);
        item.hash = toStdString(m[kHash]);
        item.durationSamples = toInt64(m[kDurationSamples]);
        snap.media.push_back(std::move(item));
    }

    const auto tracks = root.getChildWithName(kTracks);
    snap.tracks.reserve(static_cast<std::size_t>(tracks.getNumChildren()));
    for (int i = 0; i < tracks.getNumChildren(); ++i)
    {
        const auto t = tracks.getChild(i);
        Track track;
        track.id = toStdString(t[kId]);
        track.name = toStdString(t[kName]);
        track.mixer = readMixer(t);
        track.effects = readEffects(t.getChildWithName(kEffects));
        const auto clips = t.getChildWithName(kClips);
        track.clips.reserve(static_cast<std::size_t>(clips.getNumChildren()));
        for (int c = 0; c < clips.getNumChildren(); ++c)
            track.clips.push_back(readClip(clips.getChild(c)));
        snap.tracks.push_back(std::move(track));
    }

    const auto buses = root.getChildWithName(kBuses);
    snap.buses.reserve(static_cast<std::size_t>(buses.getNumChildren()));
    for (int i = 0; i < buses.getNumChildren(); ++i)
    {
        const auto b = buses.getChild(i);
        Bus bus;
        bus.id = toStdString(b[kId]);
        bus.name = toStdString(b[kName]);
        bus.mixer = readMixer(b);
        bus.effects = readEffects(b.getChildWithName(kEffects));
        snap.buses.push_back(std::move(bus));
    }

    const auto master = root.getChildWithName(kMaster);
    snap.master.volumeDb = quantizeDouble(static_cast<double>(master[kVolumeDb]));
    snap.master.effects = readEffects(master.getChildWithName(kEffects));

    return snap;
}
} // namespace deejai::schema
