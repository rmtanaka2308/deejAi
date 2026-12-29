// Acceptance tests for #572 (RF-42, RF-39, RNF-02):
// Draft transition preview in the Sala editor before saving.
#include "ChoiceDesk.h"
#include "PlaybackEngine.h"
#include "Ruler.h"
#include "TransitionPreview.h"
#include <algorithm>
#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <cmath>
#include <juce_audio_formats/juce_audio_formats.h>
#include <optional>
#include <string>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::choice;
using enum TransitionType;

// Both preview and saved transition pass through the same mix::buildTransition + Tracktion clips,
// curves, EQ and MasterLimiter, so samples match within floating-point rounding.
constexpr float kRenderTolerance = 1e-4f;

struct FakePreviewBackend
{
    struct Call
    {
        room::PreviewRequest request;
        room::PreviewCallbacks callbacks;
        bool stopped = false;
    };
    std::vector<Call> calls;
    int clearCacheCalls = 0;
    bool returnEmptyHandle = false;

    room::PreviewTools tools()
    {
        return room::PreviewTools{
            .start = [this](const room::PreviewRequest &req, room::PreviewCallbacks cb) -> room::PreviewHandle {
                if (returnEmptyHandle)
                    return {};
                const auto index = calls.size();
                calls.push_back({req, std::move(cb), false});
                return room::PreviewHandle{[this, index] { calls[index].stopped = true; }};
            },
            .clearEditorCache = [this] { ++clearCacheCalls; },
        };
    }
};

struct PreviewDesk
{
    CommandBus bus;
    Clock clock;
    std::map<std::string, Tune> tunes;
    std::map<Id, std::string> names;
    FakePreviewBackend preview;
    bool automaticOrder;
    std::optional<std::size_t> mixedAhead;
    std::vector<std::function<void()>> calculations;
    bool holdOrder = false;

    struct Analyses final : SongAnalyses
    {
        explicit Analyses(const PreviewDesk &owner) : desk(owner)
        {
        }
        const PreviewDesk &desk;
        Status read(const Id &mediaId, const std::optional<Range> &) const override
        {
            Status status;
            if (const auto name = desk.names.find(mediaId); name != desk.names.end())
            {
                const auto &tune = desk.tunes.at(name->second);
                status.state = tune.failed ? State::Failed : tune.known ? State::Ready : State::Pending;
            }
            return status;
        }
    } analyses{*this};

    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<room::Room> room;

    explicit PreviewDesk(bool autoOrder = false, std::optional<std::size_t> ahead = std::nullopt)
        : automaticOrder(autoOrder), mixedAhead(ahead), jobs(std::make_unique<JobManager>(bus, readingFiles()))
    {
        openRoom();
    }

    void openRoom()
    {
        clock.now = {Transport::State::stopped, 0, rate, true};
        calculations.clear();
        room::Ordering ordering;
        if (automaticOrder)
            ordering.inBackground = [this](std::function<void()> work) { calculations.push_back(std::move(work)); };
        ordering.randomSeed = 42;
        room = std::make_unique<room::Room>(
            bus, *jobs, clock, analyses, [] {}, std::function<void()>{},
            room::Rhythm{[this](const Id &media) -> std::shared_ptr<const media::AudioAnalysis> {
                             const auto &tune = tunes.at(names.at(media));
                             return tune.known ? tune.analysis : nullptr;
                         },
                         [](const Id &, double) { return true; }},
            std::move(ordering), mixedAhead, room::MashupTools{}, preview.tools());
    }

    JobManager::Options readingFiles()
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &) -> JobManager::Preparation {
            const auto name = std::get<ImportJob>(request).path;
            const auto media = generateId();
            names[media] = name;
            JobDefinition job;
            job.kind = JobKind::ImportMedia;
            job.editsProject = true;
            job.run = [this, name, media,
                       length = tunes.at(name).analysis->durationSamples](JobContext &context) -> JobOutcome {
                if (!context.enterFinalStage())
                    return JobCancelled{};
                return JobSuccess{ImportResult{media},
                                  "Import",
                                  {ImportMediaCommand{media, "media/" + name + ".wav", {}, length, name}}};
            };
            return job;
        };
        options.onChange = [this](const JobStatus &status) {
            if (room)
                room->jobChanged(status);
        };
        return options;
    }

    void add(const std::string &name, double bpm, int beats = 96, Beat beat = Beat::Steady)
    {
        tunes[name] = {bpm, analysisOf(name, bpm, beats, beat)};
        const auto media = generateId(), entryId = generateId();
        names[media] = name;
        REQUIRE(bus.executeGroup("Add",
                                 {ImportMediaCommand{
                                      media, "media/" + name + ".wav", {}, tunes[name].analysis->durationSamples, name},
                                  AddToQueueCommand{entryId, name + ".wav"}, LinkQueueEntryCommand{entryId, media}})
                    .ok);
        turns();
    }

    void turns(int count = 4)
    {
        for (int i = 0; i < count; ++i)
        {
            if (!holdOrder)
            {
                auto pending = std::exchange(calculations, {});
                for (auto &work : pending)
                    work();
            }
            jobs->pump();
            room->update();
        }
    }

    std::vector<QueueEntry> queue() const
    {
        return bus.snapshot().queue;
    }
    QueueEntry entry(const std::string &name) const
    {
        const auto snap = bus.snapshot();
        for (const auto &item : snap.queue)
            if (item.fileName == name + ".wav")
                return item;
        FAIL("Missing queue entry " << name);
        return {};
    }
    std::vector<room::PlacedSong> songs() const
    {
        return room::readTimeline(bus.snapshot()).songs;
    }
    void playAt(std::int64_t sample)
    {
        clock.now.sample = sample;
        clock.now.state = Transport::State::playing;
        turns();
    }
};

void writeToneWav(const juce::File &file, int sampleRate, int frames, double bassHz, double highHz)
{
    juce::AudioBuffer<float> buffer(2, frames);
    const double twoPi = 6.28318530717958647692;
    for (int i = 0; i < frames; ++i)
    {
        const double t = double(i) / sampleRate;
        const float bass = static_cast<float>(0.3 * std::sin(twoPi * bassHz * t));
        const float high = static_cast<float>(0.25 * std::sin(twoPi * highHz * t));
        buffer.setSample(0, i, bass + high);
        buffer.setSample(1, i, bass - high * 0.8f);
    }
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream());
    REQUIRE(stream);
    const auto options = juce::AudioFormatWriterOptions{}
                             .withSampleRate(sampleRate)
                             .withNumChannels(2)
                             .withBitsPerSample(32)
                             .withSampleFormat(juce::AudioFormatWriterOptions::SampleFormat::floatingPoint);
    auto writer = format.createWriterFor(stream, options);
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(buffer, 0, frames));
}

ProjectSnapshot buildSavedProject(const mix::SongToMix &outgoing, const mix::SongToMix &incoming,
                                  const MediaItem &outMedia, const MediaItem &inMedia, int sampleRate,
                                  double projectBpm, double shiftBeats, const mix::TransitionWish &wish)
{
    const auto builtResult = mix::buildTransition(outgoing, incoming, projectBpm, wish);
    REQUIRE(std::holds_alternative<mix::BuiltTransition>(builtResult));
    auto built = std::get<mix::BuiltTransition>(builtResult);

    auto shift = [&](mix::MixSong &song) {
        song.clip.startBeat = quantizeDouble(song.clip.startBeat + shiftBeats);
        for (auto &pt : song.volume)
            pt.beat = quantizeDouble(pt.beat + shiftBeats);
        for (auto &pt : song.bass)
            pt.beat = quantizeDouble(pt.beat + shiftBeats);
    };
    shift(built.outgoing);
    shift(built.incoming);

    auto makeTrack = [&](const std::string &name, const mix::MixSong &song) {
        Track track;
        track.id = generateId();
        track.name = name;
        track.clips.push_back(song.clip);
        if (!song.volume.empty())
            track.automation.push_back({"volumeDb", song.volume});
        if (!song.bass.empty())
        {
            auto eq = mix::bassEq(generateId());
            track.automation.push_back({eq.id + ".lowGainDb", song.bass});
            track.effects.push_back(std::move(eq));
        }
        return track;
    };

    ProjectSnapshot snap;
    snap.id = generateId();
    snap.name = "Saved";
    snap.sampleRate = sampleRate;
    snap.tempo = Tempo{projectBpm};
    snap.media = {outMedia, inMedia};
    snap.tracks = {makeTrack("A", built.outgoing), makeTrack("B", built.incoming)};
    return snap;
}

TEST_CASE("Previewing a different duration changes neither queue, project nor undo history", "[preview]")
{
    PreviewDesk desk;
    desk.add("a", 128);
    desk.add("b", 132);
    desk.turns();

    const auto revision = desk.bus.revision();
    const auto queueBefore = desk.queue();
    const auto mixBefore = desk.songs();
    const auto canUndoBefore = desk.bus.canUndo();
    const auto canRedoBefore = desk.bus.canRedo();

    REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);
    REQUIRE(editor->transition.beats == 16);

    REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 32));
    REQUIRE(desk.preview.calls.size() == 1);
    desk.turns();

    CHECK(desk.bus.revision() == revision);
    CHECK(desk.queue() == queueBefore);
    CHECK(desk.songs() == mixBefore);
    CHECK(desk.bus.canUndo() == canUndoBefore);
    CHECK(desk.bus.canRedo() == canRedoBefore);
    CHECK_FALSE(desk.entry("b").chosenTransition.has_value());

    desk.room->stopPreview();
    desk.turns();
    CHECK(desk.bus.revision() == revision);
    CHECK(desk.preview.calls[0].stopped);
}

TEST_CASE("Preview pauses the Sala and resumes from the exact position only if it was playing and untouched",
          "[preview]")
{
    PreviewDesk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();

    SECTION("When the Sala was playing and untouched, stopping resumes from the same sample")
    {
        desk.playAt(10 * rate);
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);

        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 16));
        CHECK(desk.clock.now.state == Transport::State::paused);
        CHECK(desk.clock.now.sample == 10 * rate);

        desk.preview.calls.back().callbacks.onPlaying();
        CHECK(desk.room->state().editor->preview->state == room::TransitionEditor::Preview::State::Playing);
        desk.preview.calls.back().callbacks.onProgress(2.5);
        CHECK(desk.room->previewElapsedSeconds() == Catch::Approx(2.5));

        desk.room->stopPreview();
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 10 * rate);
    }

    SECTION("When the Sala was already paused, stopping leaves it paused")
    {
        desk.playAt(10 * rate);
        REQUIRE_FALSE(desk.room->pause());
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);

        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 16));
        desk.room->stopPreview();
        CHECK(desk.clock.now.state == Transport::State::paused);
        CHECK(desk.clock.now.sample == 10 * rate);
    }

    SECTION("When the person seeks during the preview, ending the preview does not resume")
    {
        desk.playAt(10 * rate);
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);

        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 16));
        REQUIRE(desk.clock.now.state == Transport::State::paused);

        REQUIRE_FALSE(desk.clock.seek(14 * rate));
        desk.room->stopPreview();
        CHECK(desk.clock.now.state == Transport::State::paused);
        CHECK(desk.clock.now.sample == 14 * rate);
    }

    SECTION("When the person pauses during the preview, ending the preview leaves it paused")
    {
        desk.playAt(10 * rate);
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);

        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 16));
        REQUIRE_FALSE(desk.room->pause());
        CHECK(desk.preview.calls.back().stopped);
        CHECK(desk.clock.now.state == Transport::State::paused);
        CHECK(desk.clock.now.sample == 10 * rate);
    }
}

TEST_CASE("Closing or saving stops the preview, clears editor cache and resumes playback", "[preview]")
{
    PreviewDesk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();
    desk.playAt(8 * rate);

    SECTION("Closing the editor stops the preview, clears temp cache and resumes playback")
    {
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 8));
        const auto clearsBefore = desk.preview.clearCacheCalls;

        desk.room->cancelTransition();
        CHECK(desk.preview.calls.back().stopped);
        CHECK(desk.preview.clearCacheCalls == clearsBefore + 1);
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 8 * rate);
    }

    SECTION("Saving the transition stops the preview, clears temp cache and resumes playback")
    {
        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 8));
        const auto clearsBefore = desk.preview.clearCacheCalls;

        REQUIRE_FALSE(desk.room->applyTransition(editor->id, Crossfade, 8));
        CHECK(desk.preview.calls.back().stopped);
        CHECK(desk.preview.clearCacheCalls == clearsBefore + 1);
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 8 * rate);
    }
}

TEST_CASE("A failing preview backend reports the reason and never leaves the Sala stuck paused", "[preview]")
{
    PreviewDesk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();
    desk.playAt(8 * rate);

    REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);

    SECTION("Backend fails asynchronously while preparing")
    {
        REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 32));
        REQUIRE(desk.clock.now.state == Transport::State::paused);

        desk.preview.calls.back().callbacks.onFailed("Não foi possível abrir a saída de som para a prévia.");
        const auto preview = desk.room->state().editor->preview;
        REQUIRE(preview);
        CHECK(preview->state == room::TransitionEditor::Preview::State::Failed);
        CHECK(preview->reason == std::optional<std::string>("Não foi possível abrir a saída de som para a prévia."));
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 8 * rate);
    }

    SECTION("Backend cannot even start (returns empty handle)")
    {
        desk.preview.returnEmptyHandle = true;
        REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 16));
        const auto preview = desk.room->state().editor->preview;
        REQUIRE(preview);
        CHECK(preview->state == room::TransitionEditor::Preview::State::Failed);
        CHECK(preview->reason.has_value());
        CHECK(desk.clock.now.state == Transport::State::playing);
        CHECK(desk.clock.now.sample == 8 * rate);
    }
}

TEST_CASE("A preparing preview can be cancelled immediately and resumes the Sala", "[preview]")
{
    PreviewDesk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();
    desk.playAt(6 * rate);

    REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);

    REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 32));
    REQUIRE(desk.room->state().editor->preview.has_value());
    CHECK(desk.room->state().editor->preview->state == room::TransitionEditor::Preview::State::Preparing);

    desk.room->stopPreview();
    CHECK_FALSE(desk.room->state().editor->preview.has_value());
    CHECK(desk.preview.calls.back().stopped);
    CHECK(desk.clock.now.state == Transport::State::playing);
    CHECK(desk.clock.now.sample == 6 * rate);
}

TEST_CASE("Late callbacks from a cancelled or replaced preview are ignored", "[preview]")
{
    PreviewDesk desk;
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();
    desk.playAt(6 * rate);

    REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);

    // First preview: 16 beats.
    REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 16));
    auto first = desk.preview.calls[0].callbacks;
    CHECK(desk.clock.now.state == Transport::State::paused);

    // Replace with second preview: 32 beats.
    REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 32));
    REQUIRE(desk.preview.calls.size() == 2);
    CHECK(desk.preview.calls[0].stopped);
    CHECK_FALSE(desk.preview.calls[1].stopped);
    CHECK(desk.clock.now.state == Transport::State::paused);

    // Stale callbacks from first preview must have zero effect.
    first.onPlaying();
    CHECK(desk.room->state().editor->preview->state == room::TransitionEditor::Preview::State::Preparing);
    first.onProgress(5.0);
    CHECK_FALSE(desk.room->previewElapsedSeconds().has_value());
    first.onFailed("Erro atrasado");
    CHECK(desk.room->state().editor->preview->state == room::TransitionEditor::Preview::State::Preparing);
    CHECK_FALSE(desk.room->state().editor->preview->reason.has_value());
    first.onEnded();
    CHECK(desk.room->state().editor->preview.has_value());
    CHECK(desk.clock.now.state == Transport::State::paused);

    // Now the second preview plays and ends normally, resuming from the original 6 s sample.
    auto second = desk.preview.calls[1].callbacks;
    second.onPlaying();
    CHECK(desk.room->state().editor->preview->state == room::TransitionEditor::Preview::State::Playing);
    second.onEnded();
    CHECK_FALSE(desk.room->state().editor->preview.has_value());
    CHECK(desk.clock.now.state == Transport::State::playing);
    CHECK(desk.clock.now.sample == 6 * rate);
}

TEST_CASE("Queue changes during preview do not resume the Sala before the preview ends", "[preview]")
{
    PreviewDesk desk(true);
    desk.add("a", 120);
    desk.add("b", 124);
    desk.turns();
    desk.playAt(6 * rate);

    REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
    const auto editor = desk.room->state().editor;
    REQUIRE(editor);

    REQUIRE_FALSE(desk.room->previewTransition(editor->id, BassSwap, 16));
    REQUIRE(desk.clock.now.state == Transport::State::paused);

    // Automatic order / AI adds a new song after the edited pair while preview plays.
    desk.preview.calls.back().callbacks.onPlaying();
    desk.add("c", 122);
    desk.turns();
    CHECK(desk.clock.now.state == Transport::State::paused);
    CHECK(desk.room->state().editor->preview->state == room::TransitionEditor::Preview::State::Playing);

    desk.preview.calls.back().callbacks.onEnded();
    CHECK(desk.clock.now.state == Transport::State::playing);
    CHECK(desk.clock.now.sample == 6 * rate);
}

TEST_CASE("Destroying the Room during preparing or playing stops preview without resuming", "[preview]")
{
    for (const bool playing : {false, true})
    {
        INFO("playing: " << playing);
        PreviewDesk desk;
        desk.add("a", 120);
        desk.add("b", 124);
        desk.turns();
        desk.playAt(6 * rate);

        REQUIRE_FALSE(desk.room->editTransition(desk.entry("b").id));
        const auto editor = desk.room->state().editor;
        REQUIRE(editor);
        REQUIRE_FALSE(desk.room->previewTransition(editor->id, Crossfade, 16));
        if (playing)
            desk.preview.calls.back().callbacks.onPlaying();

        const auto clearsBefore = desk.preview.clearCacheCalls;
        desk.room.reset();
        CHECK(desk.preview.calls.back().stopped);
        CHECK(desk.preview.clearCacheCalls == clearsBefore + 1);
        CHECK(desk.clock.now.state == Transport::State::paused);
    }
}

TEST_CASE("Draft preview render matches the same saved transition across the whole passage", "[preview][render]")
{
    struct Case
    {
        const char *label;
        TransitionType type;
        double beats;
        double inBpm;
        double expectedContext;
    };
    const auto [label, type, beats, inBpm, expectedContext] =
        GENERATE(Case{"crossfade", Crossfade, 16.0, 120.0, 2.0}, Case{"bassSwap", BassSwap, 16.0, 120.0, 2.0},
                 Case{"fade", Fade, 4.0, 96.0, 2.0}, Case{"cut", Cut, 0.0, 120.0, 4.0});
    INFO(label);

    juce::TemporaryFile tempA(".wav"), tempB(".wav");
    constexpr int songBeats = 96;
    const auto outAnalysis = analysisOf("a", 120.0, songBeats, Beat::Steady);
    const auto inAnalysis = analysisOf("b", inBpm, songBeats, Beat::Steady);
    writeToneWav(tempA.getFile(), rate, static_cast<int>(outAnalysis->durationSamples), 110.0, 880.0);
    writeToneWav(tempB.getFile(), rate, static_cast<int>(inAnalysis->durationSamples), 146.83, 1320.0);

    MediaItem outMedia;
    outMedia.id = generateId();
    outMedia.path = "a.wav";
    outMedia.durationSamples = outAnalysis->durationSamples;

    MediaItem inMedia;
    inMedia.id = generateId();
    inMedia.path = "b.wav";
    inMedia.durationSamples = inAnalysis->durationSamples;

    mix::MixSong outSong;
    outSong.clip.id = generateId();
    outSong.clip.mediaId = outMedia.id;
    outSong.clip.startBeat = 0;
    outSong.clip.lengthSamples = outAnalysis->durationSamples;
    outSong.clip.sourceOffsetSamples = 0;
    outSong.clip.speed = 1.0;

    mix::MixSong inSong;
    inSong.clip.id = generateId();
    inSong.clip.mediaId = inMedia.id;
    inSong.clip.startBeat = 0;
    inSong.clip.lengthSamples = inAnalysis->durationSamples;
    inSong.clip.sourceOffsetSamples = 0;
    inSong.clip.speed = 1.0;

    const mix::SongToMix outgoing{*outAnalysis, outSong};
    const mix::SongToMix incoming{*inAnalysis, inSong};
    const mix::TransitionWish wish{type, beats};

    const auto specResult =
        room::buildPreviewSpec(outgoing, incoming, outMedia, inMedia, rate, 120.0, 0.0, 0.0, wish, "A", "B");
    if (const auto *error = std::get_if<std::string>(&specResult))
        INFO("buildPreviewSpec error: " << *error);
    REQUIRE(std::holds_alternative<room::PreviewSpec>(specResult));
    const auto &spec = std::get<room::PreviewSpec>(specResult);
    REQUIRE(spec.frames > 0);
    CHECK(spec.contextBeforeSeconds == Catch::Approx(expectedContext).margin(0.05));
    CHECK(spec.contextAfterSeconds == Catch::Approx(expectedContext).margin(0.05));

    // Place the exact same saved transition 16 beats into a project, just like a real saved song.
    constexpr double savedShiftBeats = 16.0;
    const auto ruler = mix::rulerOf(rate, 120.0);
    const std::int64_t savedOffset = ruler.sampleAt(savedShiftBeats);
    const auto savedSnap = buildSavedProject(outgoing, incoming, outMedia, inMedia, rate, 120.0, savedShiftBeats, wish);

    auto resolve = [&](const std::string &path) -> std::filesystem::path {
        const auto &file = path == "a.wav" ? tempA.getFile() : tempB.getFile();
        return std::filesystem::path(file.getFullPathName().toStdString());
    };

    PlaybackEngine previewEngine(resolve);
    previewEngine.apply(spec.snapshot);
    const auto previewAudio = previewEngine.render(spec.startSample, static_cast<int>(spec.frames));

    PlaybackEngine savedEngine(resolve);
    savedEngine.apply(savedSnap);
    const auto savedAudio = savedEngine.render(savedOffset + spec.startSample, static_cast<int>(spec.frames));

    float maxDiff = 0.0f;
    for (int ch = 0; ch < 2; ++ch)
        for (int i = 0; i < static_cast<int>(spec.frames); ++i)
            maxDiff = std::max(maxDiff, std::abs(previewAudio[ch][i] - savedAudio[ch][i]));

    CHECK(maxDiff <= kRenderTolerance);
}

TEST_CASE("Preview context shrinks cleanly near song boundaries instead of inventing silence", "[preview]")
{
    constexpr int shortBeats = 6; // 3.0 s of beats (+ 0.24 s intro) at 120 BPM < 4 s cut context
    const auto outAnalysis = analysisOf("a", 120.0, shortBeats, Beat::Steady, 0);
    const auto inAnalysis = analysisOf("b", 120.0, shortBeats, Beat::Steady, 0);

    MediaItem outMedia{generateId(), "a.wav", {}, outAnalysis->durationSamples, "a"};
    MediaItem inMedia{generateId(), "b.wav", {}, inAnalysis->durationSamples, "b"};
    mix::MixSong outSong;
    outSong.clip.id = generateId();
    outSong.clip.mediaId = outMedia.id;
    outSong.clip.lengthSamples = outAnalysis->durationSamples;
    mix::MixSong inSong;
    inSong.clip.id = generateId();
    inSong.clip.mediaId = inMedia.id;
    inSong.clip.lengthSamples = inAnalysis->durationSamples;

    const auto specResult = room::buildPreviewSpec({*outAnalysis, outSong}, {*inAnalysis, inSong}, outMedia, inMedia,
                                                   rate, 120.0, 0.0, 0.0, {Cut, 0.0}, "A", "B");
    REQUIRE(std::holds_alternative<room::PreviewSpec>(specResult));
    const auto &spec = std::get<room::PreviewSpec>(specResult);
    CHECK(spec.startSample == 0);
    // Cut wants 4 s each side, but both songs are ~3.24 s; context must shrink instead of inventing silence.
    CHECK(spec.contextBeforeSeconds < 4.0);
    CHECK(spec.contextAfterSeconds < 4.0);
    CHECK(spec.durationSeconds < 8.0);
}
} // namespace
