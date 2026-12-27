#pragma once
#include "ClipTime.h"
#include "MasterLimiter.h"
#include "PlaybackEngine.h"
#include "PlaybackTransport.h"
#include <set>
#include <tracktion_engine/tracktion_engine.h>

namespace deejai
{
class PlaybackSession;

// Test-only access to the engine owned by a PlaybackSession.
struct PlaybackSessionTestAccess
{
    static PlaybackEngine &engine(PlaybackSession &);
};

struct PlaybackEngine::Impl
{
    struct Source
    {
        juce::File file;
        MediaStatus status;
        // Only for stretched files.
        std::shared_ptr<const void> inUse;
    };
    using SongAtSpeed = std::pair<Id, double>;
    // A file that Tracktion may have open. It opens them by itself, and closes them seconds after the last reader.
    struct OpenFile
    {
        std::shared_ptr<const void> inUse;
        // From the first to the last place where a graph that still exists may play it. Empty when only the file itself
        // is still open.
        std::optional<HeardRange> played;
        // Consecutive checks that found it closed.
        int closedChecks = 0;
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
    FindStretched findStretched;
    const int block;
    const MissingFiles missingFiles;
    juce::ScopedJuceInitialiser_GUI gui;
    Workspace workspace;
    PlaybackTransport transport;
    // Before the engine, which closes the files when it is destroyed. Only then is each one no longer in use.
    std::map<SongAtSpeed, Source> stretched;
    std::map<juce::File, OpenFile> opened;
    tracktion::Engine engine;
    // Destroyed after the edit and before the engine, which owns the pool and its threads.
    struct PoolCloser
    {
        struct ExitJob;
        tracktion::BackgroundJobManager &jobs;
        std::vector<ExitJob> exits;
        explicit PoolCloser(tracktion::Engine &);
        ~PoolCloser();
    } poolCloser{engine};
    tracktion::HostedAudioDeviceInterface &hosted;
    juce::MidiBuffer midi;
    MasterLimiter limiter;
    std::unique_ptr<tracktion::Edit> edit;
    int rate = 0;
    Id project;
    Tempo tempo;
    bool rebuild = false;
    // The graph that plays may still be the one from before the last edit. Stays on until closeUnused().
    bool isGraphLate = false;
    std::optional<std::vector<MediaItem>> media;
    std::map<Id, Source> sources;
    std::map<juce::File, FileState> files;
    // Deleted during playback, plus missing at open if the session opted in. Each edit checks for their return.
    std::set<juce::File> gone;
    std::map<Id, tracktion::AudioTrack::Ptr> tracks;
    std::map<Id, Instance> clips;
    // Tracktion closes a file that nobody has read for 2 s, unless one of its readers is alive.
    using OpenReaders = std::vector<tracktion::AudioFileCache::Reader::Ptr>;
    // From the last edit until its graph has readers of its own. On a busy machine, that can take longer than the 2 s,
    // and a song would have silent blocks (#277, #308). After the engine, so that they go before it.
    OpenReaders held;
    // Runs after an edit, until no file waits to be closed. The last member, so that it stops before all the others go.
    int closerTicks = 0;
    juce::TimedCallback closer{[this] { closeUnused(); }};

    Impl(ResolvePath, int, FindStretched, MissingFiles);
    ~Impl();
    void open(const ProjectSnapshot &);
    MediaPlan planMedia(const ProjectSnapshot &, const std::vector<Id> &);
    // The readers of the files that the clips play now, without the ones that the plan replaces or removes.
    [[nodiscard]] OpenReaders holdPlayed(const MediaPlan &);
    // Returns the readers of the files that it opened again.
    [[nodiscard]] OpenReaders commitMedia(MediaPlan &&, const ProjectSnapshot &, bool closeRemoved);
    std::map<SongAtSpeed, Source> planStretched(const ProjectSnapshot &) const;
    // Returns the readers of all the files that are ready.
    [[nodiscard]] OpenReaders commitStretched(std::map<SongAtSpeed, Source> &&);
    // Returns the readers of the original files used by clips at speed 1.0.
    [[nodiscard]] OpenReaders holdOriginals(const ProjectSnapshot &);
    // Opens the file and adds its reader, which keeps it open. Waits for a slow one, and returns false if it no longer
    // exists.
    [[nodiscard]] bool map(const juce::File &, OpenReaders &);
    void markGone(const juce::File &);
    void buildGraphFor(std::int64_t sample);
    const Source &sourceOf(const Clip &) const;
    bool mayBeRead(const juce::File &, std::int64_t ahead) const;
    void notePlaces();
    void closeLater();
    void closeUnused();
    void sync(const ProjectSnapshot &);
    void updateClip(const Clip &, const Id &, bool);
};
} // namespace deejai
