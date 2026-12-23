#pragma once
#include "MasterLimiter.h"
#include "PlaybackEngine.h"
#include "PlaybackTransport.h"
#include <cmath>
#include <set>
#include <tracktion_engine/tracktion_engine.h>

namespace deejai
{
inline double startSample(double startBeat, int rate, double bpm)
{
    return std::round(startBeat * (60.0 * rate) / bpm);
}

struct PlaybackEngine::Impl
{
    struct Source
    {
        juce::File file;
        MediaStatus status;
    };
    struct FileState
    {
        std::map<Id, std::string> hashes;
        juce::Time modified;
        MediaStatus status;
    };
    struct Instance
    {
        tracktion::WaveAudioClip::Ptr wave;
        Clip model;
        Id track;
        juce::File file;
    };
    struct Workspace
    {
        juce::File folder =
            juce::File::getSpecialLocation(juce::File::tempDirectory).getChildFile(juce::Uuid().toString());
        Workspace();
        ~Workspace();
    };

    struct MediaPlan
    {
        bool unchanged = false;
        std::map<juce::File, FileState> next;
        std::map<Id, Source> nextSources;
        std::set<juce::File> invalidated;
        std::set<juce::File> removed;
    };

    ResolvePath resolve;
    const int block;
    juce::ScopedJuceInitialiser_GUI gui;
    Workspace workspace;
    PlaybackTransport transport;
    tracktion::Engine engine;
    tracktion::HostedAudioDeviceInterface &hosted;
    juce::MidiBuffer midi;
    MasterLimiter limiter;
    std::unique_ptr<tracktion::Edit> edit;
    int rate = 0;
    Id project;
    Tempo tempo;
    bool rebuild = false;
    std::optional<std::vector<MediaItem>> media;
    std::map<Id, Source> sources;
    std::map<juce::File, FileState> files;
    std::map<Id, tracktion::AudioTrack::Ptr> tracks;
    std::map<Id, Instance> clips;
    std::set<juce::File> liveFiles;

    Impl(ResolvePath, int);
    ~Impl();
    void open(const ProjectSnapshot &);
    MediaPlan planMedia(const ProjectSnapshot &, const std::vector<Id> &);
    void commitMedia(MediaPlan &&, const ProjectSnapshot &);
    void sync(const ProjectSnapshot &);
    void updateClip(const Clip &, const Id &, bool);
};
} // namespace deejai
