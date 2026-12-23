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
    // The graph can deliver a whole block and the limiter's look-ahead in one pass.
    const int capacity;
    // Limited sound and its true peaks. It keeps up to one look-ahead between blocks when a
    // pass was enlarged for a jump that the graph had not received yet.
    juce::AudioBuffer<float> graph, limited, peaks;
    int available = 0;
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

    // Up to one prepared block of output. The message thread may act between any two steps,
    // so tests drive the same steps by hand.
    struct Chunk
    {
        float *channels[2];
        int frames;
        // Size of the next graph pass.
        int wanted;
    };

    Impl(ResolvePath, int);
    ~Impl();
    void open(const ProjectSnapshot &);
    MediaPlan planMedia(const ProjectSnapshot &, const std::vector<Id> &);
    void commitMedia(MediaPlan &&, const ProjectSnapshot &);
    void sync(const ProjectSnapshot &);
    void updateClip(const Clip &, const Id &, bool);
    Chunk begin(float *left, float *right, int frames) noexcept;
    bool pass(Chunk &) noexcept;
    void finish(const Chunk &) noexcept;
};
} // namespace deejai
