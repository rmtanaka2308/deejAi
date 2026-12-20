#pragma once
#include "PlaybackEngine.h"
#include <tracktion_engine/tracktion_engine.h>

namespace deejai
{
struct PlaybackEngine::Impl
{
    struct Source
    {
        juce::File file;
        MediaStatus status;
    };
    struct FileState
    {
        std::string hash;
        juce::Time modified;
        int rate;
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

    ResolvePath resolve;
    const int block;
    juce::ScopedJuceInitialiser_GUI gui;
    Workspace workspace;
    tracktion::Engine engine;
    tracktion::HostedAudioDeviceInterface &hosted;
    juce::MidiBuffer midi;
    std::unique_ptr<tracktion::Edit> edit;
    int rate = 0;
    Id project;
    Tempo tempo;
    std::map<Id, Source> sources;
    std::map<juce::File, FileState> files;
    std::map<Id, tracktion::AudioTrack::Ptr> tracks;
    std::map<Id, Instance> clips;

    Impl(ResolvePath, int);
    ~Impl();
    void open(const ProjectSnapshot &);
    void updateMedia(const ProjectSnapshot &, const std::vector<Id> &);
    void sync(const ProjectSnapshot &);
    void updateClip(const Clip &, const Id &, bool);
};
} // namespace deejai
