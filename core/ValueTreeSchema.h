#pragma once

#include "ProjectModel.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <juce_data_structures/juce_data_structures.h>
#include <optional>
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
inline const juce::Identifier kAutomation("Automation");
inline const juce::Identifier kCurve("Curve");
inline const juce::Identifier kTransitions("Transitions");
inline const juce::Identifier kTransition("Transition");
inline const juce::Identifier kQueueShuffle("queueShuffle");
inline const juce::Identifier kQueue("Queue");
inline const juce::Identifier kQueueEntry("QueueEntry");
inline const juce::Identifier kMashup("Mashup");
inline const juce::Identifier kVoice("Voice");
inline const juce::Identifier kBase("Base");

inline const juce::Identifier kFormatVersion("formatVersion");
inline const juce::Identifier kId("id");
inline const juce::Identifier kName("name");
inline const juce::Identifier kSampleRate("sampleRate");
inline const juce::Identifier kBpm("bpm");
inline const juce::Identifier kTimeSigNumerator("timeSigNumerator");
inline const juce::Identifier kTimeSigDenominator("timeSigDenominator");

inline const juce::Identifier kPath("path");
inline const juce::Identifier kHash("hash");
inline const juce::Identifier kTitle("title");
inline const juce::Identifier kArtist("artist");
inline const juce::Identifier kDurationSamples("durationSamples");

inline const juce::Identifier kStartSample("startSample");
inline const juce::Identifier kEndSample("endSample");
inline const juce::Identifier kVoiceSpeed("voiceSpeed");
inline const juce::Identifier kVoiceSemitones("voiceSemitones");
inline const juce::Identifier kVoiceVolumeDb("voiceVolumeDb");
inline const juce::Identifier kBaseVolumeDb("baseVolumeDb");
inline const juce::Identifier kBridge("bridge");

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
inline const juce::Identifier kSpeed("speed");
inline const juce::Identifier kPitchSemitones("pitchSemitones");
inline const juce::Identifier kStemLevels("stemLevels");

inline const juce::Identifier kFromClipId("fromClipId");
inline const juce::Identifier kToClipId("toClipId");
inline const juce::Identifier kLengthBeats("lengthBeats");

inline const juce::Identifier kFileName("fileName");
inline const juce::Identifier kFixed("fixed");
// Of the chosen transition of a queue entry, all three or none.
inline const juce::Identifier kChosenType("chosenType");
inline const juce::Identifier kChosenBeats("chosenBeats");
inline const juce::Identifier kPreviousEntryId("previousEntryId");
inline const juce::Identifier kClipId("clipId");
inline const juce::Identifier kReplacesEntryId("replacesEntryId");

inline const juce::Identifier kParamName("param");
inline const juce::Identifier kPoints("points");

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

// The points of a curve are one immutable value, shared by the tree and its copies.
// Copying the tree to stage a command group therefore never copies them. The undo history
// keeps only the points that changed, not versions of this value.
struct AutomationPoints final : juce::ReferenceCountedObject
{
    explicit AutomationPoints(std::vector<AutomationPoint> points) : values(std::move(points))
    {
    }

    const std::vector<AutomationPoint> values;
};

inline juce::var toPointsVar(std::vector<AutomationPoint> points)
{
    return juce::var(new AutomationPoints(std::move(points)));
}

inline const std::vector<AutomationPoint> &readPoints(const juce::ValueTree &curve)
{
    return static_cast<const AutomationPoints *>(curve[kPoints].getObject())->values;
}

// Same immutable sharing as AutomationPoints so split_clip, duplicate_clip and command staging never deep-copy points.
struct StemLevelsValue final : juce::ReferenceCountedObject
{
    explicit StemLevelsValue(StemLevels levels) : values(std::move(levels))
    {
    }

    const StemLevels values;
};

inline juce::var toStemLevelsVar(StemLevels levels)
{
    return juce::var(new StemLevelsValue(std::move(levels)));
}

inline StemLevels readStemLevels(const juce::ValueTree &clipTree)
{
    const auto value = clipTree[kStemLevels];
    if (!value.isObject())
        return {};
    return static_cast<const StemLevelsValue *>(value.getObject())->values;
}

inline juce::ValueTree createCurveTree(std::string_view param, std::vector<AutomationPoint> points)
{
    juce::ValueTree curve(kCurve);
    curve.setProperty(kParamName, toJuceString(param), nullptr);
    curve.setProperty(kPoints, toPointsVar(std::move(points)), nullptr);
    return curve;
}

inline juce::ValueTree createAutomationTree(const std::vector<AutomationCurve> &curves)
{
    juce::ValueTree automation(kAutomation);
    for (const auto &curve : curves)
        automation.appendChild(createCurveTree(curve.param, curve.points), nullptr);
    return automation;
}

inline std::vector<AutomationCurve> readAutomation(const juce::ValueTree &channel)
{
    const auto automation = channel.getChildWithName(kAutomation);
    std::vector<AutomationCurve> curves;
    curves.reserve(static_cast<std::size_t>(automation.getNumChildren()));
    for (const auto &curve : automation)
    {
        // A cleared curve leaves its node behind without points.
        if (!readPoints(curve).empty())
            curves.push_back({toStdString(curve[kParamName]), readPoints(curve)});
    }
    // The nodes are in an order that depends on edits already undone or cleared, and equal projects must
    // read, compare and save the same.
    std::sort(curves.begin(), curves.end(),
              [](const AutomationCurve &a, const AutomationCurve &b) { return a.param < b.param; });
    return curves;
}

inline void writeTransition(juce::ValueTree &tree, const Transition &transition, juce::UndoManager *um)
{
    tree.setProperty(kId, toJuceString(transition.id), um);
    tree.setProperty(kType, static_cast<int>(transition.type), um);
    tree.setProperty(kFromClipId, toJuceString(transition.fromClipId), um);
    tree.setProperty(kToClipId, toJuceString(transition.toClipId), um);
    tree.setProperty(kLengthBeats, quantizeDouble(transition.lengthBeats), um);
}

inline Transition readTransition(const juce::ValueTree &tree)
{
    return {toStdString(tree[kId]), static_cast<TransitionType>(static_cast<int>(tree[kType])),
            toStdString(tree[kFromClipId]), toStdString(tree[kToClipId]),
            quantizeDouble(static_cast<double>(tree[kLengthBeats]))};
}

inline void writeOptionalId(juce::ValueTree &tree, const juce::Identifier &name, const std::optional<Id> &id,
                            juce::UndoManager *um)
{
    if (id)
        tree.setProperty(name, toJuceString(*id), um);
    else
        tree.removeProperty(name, um);
}

inline std::optional<Id> readOptionalId(const juce::ValueTree &tree, const juce::Identifier &name)
{
    return tree.hasProperty(name) ? std::optional(toStdString(tree[name])) : std::nullopt;
}

inline void writeChosenTransition(juce::ValueTree &entry, const std::optional<ChosenTransition> &choice,
                                  juce::UndoManager *um)
{
    if (choice)
    {
        entry.setProperty(kChosenType, static_cast<int>(choice->type), um);
        entry.setProperty(kChosenBeats, quantizeDouble(choice->beats), um);
        entry.setProperty(kPreviousEntryId, toJuceString(choice->previousEntryId), um);
        return;
    }
    for (const auto &name : {kChosenType, kChosenBeats, kPreviousEntryId})
        entry.removeProperty(name, um);
}

inline std::optional<ChosenTransition> readChosenTransition(const juce::ValueTree &entry)
{
    if (!entry.hasProperty(kPreviousEntryId))
        return std::nullopt;
    return ChosenTransition{static_cast<TransitionType>(static_cast<int>(entry[kChosenType])),
                            quantizeDouble(static_cast<double>(entry[kChosenBeats])),
                            toStdString(entry[kPreviousEntryId])};
}

inline juce::ValueTree createQueueEntryTree(const QueueEntry &entry)
{
    juce::ValueTree tree(kQueueEntry);
    tree.setProperty(kId, toJuceString(entry.id), nullptr);
    tree.setProperty(kFileName, toJuceString(entry.fileName), nullptr);
    tree.setProperty(kFixed, entry.fixed, nullptr);
    writeOptionalId(tree, kMediaId, entry.mediaId, nullptr);
    writeOptionalId(tree, kClipId, entry.clipId, nullptr);
    writeOptionalId(tree, kReplacesEntryId, entry.replacesEntryId, nullptr);
    writeChosenTransition(tree, entry.chosenTransition, nullptr);
    return tree;
}

inline QueueEntry readQueueEntry(const juce::ValueTree &tree)
{
    return {toStdString(tree[kId]),
            toStdString(tree[kFileName]),
            static_cast<bool>(tree[kFixed]),
            readOptionalId(tree, kMediaId),
            readOptionalId(tree, kClipId),
            readChosenTransition(tree),
            readOptionalId(tree, kReplacesEntryId)};
}

inline juce::ValueTree createExcerptTree(const juce::Identifier &part, const MashupExcerpt &excerpt)
{
    juce::ValueTree tree(part);
    tree.setProperty(kMediaId, toJuceString(excerpt.mediaId), nullptr);
    tree.setProperty(kStartSample, static_cast<juce::int64>(excerpt.startSample), nullptr);
    tree.setProperty(kEndSample, static_cast<juce::int64>(excerpt.endSample), nullptr);
    return tree;
}

inline MashupExcerpt readExcerpt(const juce::ValueTree &tree)
{
    return {toStdString(tree[kMediaId]), toInt64(tree[kStartSample]), toInt64(tree[kEndSample])};
}

inline juce::ValueTree createMediaTree(const MediaItem &item)
{
    juce::ValueTree media(kMedia);
    media.setProperty(kId, toJuceString(item.id), nullptr);
    media.setProperty(kPath, toJuceString(item.path), nullptr);
    media.setProperty(kHash, toJuceString(item.hash), nullptr);
    media.setProperty(kTitle, toJuceString(item.title), nullptr);
    media.setProperty(kArtist, toJuceString(item.artist), nullptr);
    media.setProperty(kDurationSamples, static_cast<juce::int64>(item.durationSamples), nullptr);
    if (const auto &recipe = item.mashup)
    {
        juce::ValueTree mashup(kMashup);
        mashup.appendChild(createExcerptTree(kVoice, recipe->voice), nullptr);
        mashup.appendChild(createExcerptTree(kBase, recipe->base), nullptr);
        mashup.setProperty(kVoiceSpeed, quantizeDouble(recipe->voiceSpeed), nullptr);
        mashup.setProperty(kVoiceSemitones, recipe->voiceSemitones, nullptr);
        mashup.setProperty(kVoiceVolumeDb, quantizeDouble(recipe->voiceVolumeDb), nullptr);
        mashup.setProperty(kBaseVolumeDb, quantizeDouble(recipe->baseVolumeDb), nullptr);
        mashup.setProperty(kBridge, recipe->bridge, nullptr);
        media.appendChild(mashup, nullptr);
    }
    return media;
}

inline juce::ValueTree createProjectTree(const ProjectInit &init)
{
    juce::ValueTree root(kProject);
    root.setProperty(kFormatVersion, deejai::kFormatVersion, nullptr);
    root.setProperty(kId, toJuceString(init.id), nullptr);
    root.setProperty(kName, toJuceString(init.name), nullptr);
    root.setProperty(kSampleRate, init.sampleRate, nullptr);
    root.setProperty(kQueueShuffle, false, nullptr);
    root.setProperty(kBpm, quantizeDouble(init.bpm), nullptr);
    root.setProperty(kTimeSigNumerator, init.timeSignature.numerator, nullptr);
    root.setProperty(kTimeSigDenominator, init.timeSignature.denominator, nullptr);

    root.appendChild(juce::ValueTree(kMediaList), nullptr);
    root.appendChild(juce::ValueTree(kTracks), nullptr);
    root.appendChild(juce::ValueTree(kBuses), nullptr);

    juce::ValueTree master(kMaster);
    master.setProperty(kVolumeDb, 0.0, nullptr);
    master.appendChild(juce::ValueTree(kEffects), nullptr);
    master.appendChild(juce::ValueTree(kAutomation), nullptr);
    root.appendChild(master, nullptr);
    root.appendChild(juce::ValueTree(kTransitions), nullptr);
    root.appendChild(juce::ValueTree(kQueue), nullptr);

    return root;
}

inline juce::ValueTree createEffectsTree(const std::vector<Effect> &effects)
{
    juce::ValueTree effectsTree(kEffects);
    for (const auto &effect : effects)
    {
        juce::ValueTree fx(kEffect);
        fx.setProperty(kId, toJuceString(effect.id), nullptr);
        fx.setProperty(kType, toJuceString(effect.type), nullptr);

        std::map<std::string, double> resolvedParams;
        if (const auto *spec = findEffectType(effect.type); spec != nullptr)
        {
            for (const auto &param : spec->params)
                resolvedParams.emplace(std::string(param.name), quantizeDouble(param.defaultValue));
        }
        for (const auto &[name, value] : effect.params)
            resolvedParams[name] = quantizeDouble(value);

        juce::ValueTree paramsTree(kParams);
        for (const auto &[name, value] : resolvedParams)
        {
            juce::ValueTree paramTree(kParam);
            paramTree.setProperty(kName, toJuceString(name), nullptr);
            paramTree.setProperty(kValue, value, nullptr);
            paramsTree.appendChild(paramTree, nullptr);
        }
        fx.appendChild(paramsTree, nullptr);
        effectsTree.appendChild(fx, nullptr);
    }
    return effectsTree;
}

inline void writeMixerProperties(juce::ValueTree &tree, const Mixer &mixer)
{
    tree.setProperty(kVolumeDb, quantizeDouble(mixer.volumeDb), nullptr);
    tree.setProperty(kPan, quantizeDouble(mixer.pan), nullptr);
    tree.setProperty(kMute, mixer.mute, nullptr);
    tree.setProperty(kSolo, mixer.solo, nullptr);
    tree.setProperty(kOutput, toJuceString(mixer.output), nullptr);
}

inline juce::ValueTree createProjectTreeFromSnapshot(const ProjectSnapshot &snap)
{
    juce::ValueTree root(kProject);
    root.setProperty(kFormatVersion, snap.formatVersion, nullptr);
    root.setProperty(kId, toJuceString(snap.id), nullptr);
    root.setProperty(kName, toJuceString(snap.name), nullptr);
    root.setProperty(kSampleRate, snap.sampleRate, nullptr);
    root.setProperty(kQueueShuffle, snap.queueShuffle, nullptr);
    root.setProperty(kBpm, quantizeDouble(snap.tempo.bpm), nullptr);
    root.setProperty(kTimeSigNumerator, snap.tempo.timeSignature.numerator, nullptr);
    root.setProperty(kTimeSigDenominator, snap.tempo.timeSignature.denominator, nullptr);

    juce::ValueTree mediaList(kMediaList);
    for (const auto &item : snap.media)
        mediaList.appendChild(createMediaTree(item), nullptr);
    root.appendChild(mediaList, nullptr);

    juce::ValueTree tracks(kTracks);
    for (const auto &track : snap.tracks)
    {
        juce::ValueTree trackTree(kTrack);
        trackTree.setProperty(kId, toJuceString(track.id), nullptr);
        trackTree.setProperty(kName, toJuceString(track.name), nullptr);
        writeMixerProperties(trackTree, track.mixer);
        trackTree.appendChild(createEffectsTree(track.effects), nullptr);

        juce::ValueTree clips(kClips);
        for (const auto &clip : track.clips)
        {
            juce::ValueTree clipTree(kClip);
            clipTree.setProperty(kId, toJuceString(clip.id), nullptr);
            clipTree.setProperty(kMediaId, toJuceString(clip.mediaId), nullptr);
            clipTree.setProperty(kStartBeat, quantizeDouble(clip.startBeat), nullptr);
            clipTree.setProperty(kLengthSamples, static_cast<juce::int64>(clip.lengthSamples), nullptr);
            clipTree.setProperty(kSourceOffsetSamples, static_cast<juce::int64>(clip.sourceOffsetSamples), nullptr);
            clipTree.setProperty(kFadeInBeats, quantizeDouble(clip.fadeInBeats), nullptr);
            clipTree.setProperty(kFadeOutBeats, quantizeDouble(clip.fadeOutBeats), nullptr);
            clipTree.setProperty(kSpeed, quantizeDouble(clip.speed), nullptr);
            clipTree.setProperty(kPitchSemitones, clip.pitchSemitones, nullptr);
            if (!clip.stemLevels.empty())
                clipTree.setProperty(kStemLevels, toStemLevelsVar(clip.stemLevels), nullptr);
            clips.appendChild(clipTree, nullptr);
        }
        trackTree.appendChild(clips, nullptr);
        trackTree.appendChild(createAutomationTree(track.automation), nullptr);
        tracks.appendChild(trackTree, nullptr);
    }
    root.appendChild(tracks, nullptr);

    juce::ValueTree buses(kBuses);
    for (const auto &bus : snap.buses)
    {
        juce::ValueTree busTree(kBus);
        busTree.setProperty(kId, toJuceString(bus.id), nullptr);
        busTree.setProperty(kName, toJuceString(bus.name), nullptr);
        writeMixerProperties(busTree, bus.mixer);
        busTree.appendChild(createEffectsTree(bus.effects), nullptr);
        buses.appendChild(busTree, nullptr);
    }
    root.appendChild(buses, nullptr);

    juce::ValueTree master(kMaster);
    master.setProperty(kVolumeDb, quantizeDouble(snap.master.volumeDb), nullptr);
    master.appendChild(createEffectsTree(snap.master.effects), nullptr);
    master.appendChild(createAutomationTree(snap.master.automation), nullptr);
    root.appendChild(master, nullptr);

    juce::ValueTree transitions(kTransitions);
    for (const auto &transition : snap.transitions)
    {
        juce::ValueTree tree(kTransition);
        writeTransition(tree, transition, nullptr);
        transitions.appendChild(tree, nullptr);
    }
    root.appendChild(transitions, nullptr);

    juce::ValueTree queue(kQueue);
    for (const auto &entry : snap.queue)
        queue.appendChild(createQueueEntryTree(entry), nullptr);
    root.appendChild(queue, nullptr);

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
    clip.speed = quantizeDouble(static_cast<double>(clipTree[kSpeed]));
    clip.pitchSemitones = static_cast<int>(clipTree[kPitchSemitones]);
    clip.stemLevels = readStemLevels(clipTree);
    return clip;
}

inline std::optional<MashupRecipe> readMashup(const juce::ValueTree &mediaTree)
{
    const auto mashup = mediaTree.getChildWithName(kMashup);
    if (!mashup.isValid())
        return std::nullopt;
    return MashupRecipe{readExcerpt(mashup.getChildWithName(kVoice)),
                        readExcerpt(mashup.getChildWithName(kBase)),
                        quantizeDouble(static_cast<double>(mashup[kVoiceSpeed])),
                        static_cast<int>(mashup[kVoiceSemitones]),
                        quantizeDouble(static_cast<double>(mashup[kVoiceVolumeDb])),
                        quantizeDouble(static_cast<double>(mashup[kBaseVolumeDb])),
                        static_cast<bool>(mashup[kBridge])};
}

inline MediaItem readMedia(const juce::ValueTree &mediaTree)
{
    MediaItem item;
    item.id = toStdString(mediaTree[kId]);
    item.path = toStdString(mediaTree[kPath]);
    item.hash = toStdString(mediaTree[kHash]);
    item.title = toStdString(mediaTree[kTitle]);
    item.artist = toStdString(mediaTree[kArtist]);
    item.durationSamples = toInt64(mediaTree[kDurationSamples]);
    item.mashup = readMashup(mediaTree);
    return item;
}

inline Tempo readTempo(const juce::ValueTree &root)
{
    Tempo tempo;
    tempo.bpm = quantizeDouble(static_cast<double>(root[kBpm]));
    tempo.timeSignature.numerator = static_cast<int>(root[kTimeSigNumerator]);
    tempo.timeSignature.denominator = static_cast<int>(root[kTimeSigDenominator]);
    return tempo;
}

inline ProjectSnapshot readSnapshot(const juce::ValueTree &root)
{
    ProjectSnapshot snap;
    snap.formatVersion = static_cast<int>(root[kFormatVersion]);
    snap.id = toStdString(root[kId]);
    snap.name = toStdString(root[kName]);
    snap.sampleRate = static_cast<int>(root[kSampleRate]);
    snap.queueShuffle = static_cast<bool>(root[kQueueShuffle]);
    snap.tempo = readTempo(root);

    const auto mediaList = root.getChildWithName(kMediaList);
    snap.media.reserve(static_cast<std::size_t>(mediaList.getNumChildren()));
    for (int i = 0; i < mediaList.getNumChildren(); ++i)
        snap.media.push_back(readMedia(mediaList.getChild(i)));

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
        track.automation = readAutomation(t);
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
    snap.master.automation = readAutomation(master);

    const auto transitions = root.getChildWithName(kTransitions);
    snap.transitions.reserve(static_cast<std::size_t>(transitions.getNumChildren()));
    for (const auto &transition : transitions)
        snap.transitions.push_back(readTransition(transition));

    const auto queue = root.getChildWithName(kQueue);
    snap.queue.reserve(static_cast<std::size_t>(queue.getNumChildren()));
    for (const auto &entry : queue)
        snap.queue.push_back(readQueueEntry(entry));

    return snap;
}
} // namespace deejai::schema
