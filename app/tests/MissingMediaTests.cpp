// Acceptance tests for issue #380 (RF-30, RNF-11): warning the Sala screen when a song loses its file while the
// project is open, clearing it when the file returns, and respecting dismissal across edits.
#include "CommandBridge.h"
#include "Json.h"
#include "PathUtils.h"
#include "PlaybackImpl.h"
#include "PlaybackSession.h"
#include "ProjectSaver.h"
#include "ProjectSession.h"
#include "TestDevice.h"

#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <juce_audio_formats/juce_audio_formats.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace deejai
{
struct PlaybackTestAccess
{
    static auto &get(PlaybackEngine &engine)
    {
        return *engine.impl;
    }
};
} // namespace deejai

namespace
{
using namespace deejai;
using namespace deejai::storage;
using namespace deejai::wire;
using Path = std::filesystem::path;

constexpr int kRate = 48000;
constexpr std::int64_t kSongSamples = kRate * 2;

template <class Pred> bool waitUntil(Pred &&pred, int limitMs = 20000)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(limitMs);
    while (!pred())
    {
        if (std::chrono::steady_clock::now() >= deadline)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    }
    return true;
}

struct TempDir
{
    Path path = std::filesystem::temp_directory_path() / utf8ToPath("deejai-missing-" + generateId());

    TempDir()
    {
        std::error_code ec;
        createDirectoriesLong(path, ec);
        REQUIRE_FALSE(ec);
    }

    ~TempDir()
    {
        std::error_code ec;
        removeAllLong(path, ec);
    }
};

juce::File toJuceFile(const Path &path)
{
    const auto utf8 = pathToUtf8(path);
    return juce::File(juce::String::fromUTF8(utf8.c_str()));
}

// Asks the system, and not the engine, whether this process still has the file mapped (as in StretchedTests.cpp).
bool isOpen(const juce::File &file)
{
#if JUCE_WINDOWS
    return juce::MemoryMappedFile(file, juce::MemoryMappedFile::readOnly, true).getData() == nullptr;
#else
    std::ifstream maps("/proc/self/maps");
    const std::string all{std::istreambuf_iterator<char>(maps), {}};
    return all.find(file.getFullPathName().toStdString()) != std::string::npos;
#endif
}

// Waits until Tracktion releases its mapped reader and the OS unmaps the file, so deleting it behaves the same on
// Windows and Linux.
void waitUntilClosed(PlaybackSession &playback, const juce::File &file)
{
    auto &engine = PlaybackSessionTestAccess::engine(playback);
    auto &impl = PlaybackTestAccess::get(engine);
    const tracktion::AudioFile audio(impl.engine, file);
    REQUIRE(
        waitUntil([&] { return !impl.engine.getAudioFileManager().cache.hasMappedReader(audio, 0) && !isOpen(file); }));
}

void writeWav(const Path &fullPath, std::int64_t frames = kSongSamples)
{
    std::error_code ec;
    createDirectoriesLong(fullPath.parent_path(), ec);
    REQUIRE_FALSE(ec);
    juce::AudioBuffer<float> audio(2, static_cast<int>(frames));
    for (int ch = 0; ch < 2; ++ch)
        std::fill_n(audio.getWritePointer(ch), static_cast<int>(frames), 0.25f);
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(toJuceFile(fullPath).createOutputStream().release());
    REQUIRE(stream);
    auto writer = format.createWriterFor(
        stream, juce::AudioFormatWriterOptions{}.withSampleRate(kRate).withNumChannels(2).withBitsPerSample(24));
    REQUIRE(writer);
    REQUIRE(writer->writeFromAudioSampleBuffer(audio, 0, static_cast<int>(frames)));
}

// Minimal Sala control so CommandBridge encodes `room.project` exactly as it sends it to the page.
struct StubRoom final : room::Control
{
    room::State state() const override
    {
        return {};
    }
    std::optional<double> readingProgress() const override
    {
        return std::nullopt;
    }
    void add(const std::vector<std::string> &) override
    {
    }
    std::optional<CommandError> play() override
    {
        return std::nullopt;
    }
    std::optional<CommandError> pause() override
    {
        return std::nullopt;
    }
    std::optional<CommandError> next(room::SongChange, const std::optional<room::ImmediateTransition> &) override
    {
        return std::nullopt;
    }
    std::optional<CommandError> previous() override
    {
        return std::nullopt;
    }
    std::optional<CommandError> playSong(const Id &, room::SongChange,
                                         const std::optional<room::ImmediateTransition> &) override
    {
        return std::nullopt;
    }
    std::optional<CommandError> move(const Id &, const std::optional<Id> &) override
    {
        return std::nullopt;
    }
    std::optional<CommandError> requeueSong(const Id &, const std::optional<Id> &) override
    {
        return std::nullopt;
    }
    std::optional<CommandError> remove(const Id &) override
    {
        return std::nullopt;
    }
    std::optional<CommandError> editSongInfo(const Id &, std::string, std::string) override
    {
        return std::nullopt;
    }
    void retryNotice(const Id &) override
    {
    }
    void dismissNotice(const Id &) override
    {
    }
    std::optional<CommandError> acceptSuggestion(const Id &) override
    {
        return std::nullopt;
    }
    void dismissSuggestion(const Id &) override
    {
    }
    void setSuggestions(bool) override
    {
    }
    std::optional<CommandError> editTransition(const Id &) override
    {
        return std::nullopt;
    }
    void cancelTransition() override
    {
    }
    std::optional<CommandError> applyTransition(const Id &, TransitionType, double) override
    {
        return std::nullopt;
    }
    std::optional<CommandError> setShuffle(bool) override
    {
        return std::nullopt;
    }
    void chooseMashup() override
    {
    }
    std::optional<CommandError> makeMashup(const Id &, const Id &, const room::MashupLimits &) override
    {
        return std::nullopt;
    }
    void cancelMashup() override
    {
    }
    void setOrderWaits(bool) override
    {
    }
};

struct SongIds
{
    Id media;
    Id track;
    Id clip;
    Id queue;
    Path file;
};

struct MissingHarness
{
    juce::ScopedJuceInitialiser_GUI gui;
    TempDir temp;
    std::unique_ptr<ProjectSession> session;
    std::unique_ptr<ProjectSaver> saver;
    StubRoom room;
    BridgeServices services;
    int changedCount = 0;
    std::optional<Path> openDir;

    MissingHarness()
    {
        ProjectSession::Options opts;
        opts.dispatcher = [](std::function<void()> done) { juce::MessageManager::callAsync(std::move(done)); };
        session = std::make_unique<ProjectSession>(std::move(opts));
        saver = std::make_unique<ProjectSaver>(
            *session, [](const std::string &, auto done) { done(std::nullopt); }, [this] { ++changedCount; },
            ProjectSaver::Change{
                [this](auto done) { done(openDir); },
                [](auto change, auto then) {
                    change();
                    then();
                },
            });
        services.room = &room;
        services.project = saver.get();
    }

    SongIds addSong(const Path &root, const std::string &fileName, const std::string &relPath, double speed = 1.0)
    {
        SongIds ids{generateId(), generateId(), generateId(), generateId(), root / utf8ToPath(relPath)};
        writeWav(ids.file);
        auto &bus = session->bus();
        REQUIRE(bus.execute(ImportMediaCommand{ids.media, relPath, "sha256:0000", kSongSamples}).ok);
        REQUIRE(bus.execute(AddTrackCommand{ids.track, fileName}).ok);
        REQUIRE(
            bus.execute(CreateClipCommand{ids.clip, ids.track, ids.media, 0.0, 0, kSongSamples, 0.0, 0.0, speed}).ok);
        REQUIRE(bus.execute(AddToQueueCommand{ids.queue, fileName}).ok);
        REQUIRE(bus.execute(LinkQueueEntryCommand{ids.queue, ids.media, ids.clip}).ok);
        return ids;
    }

    Json ask(const std::string &request)
    {
        std::string reply;
        handleRequest(session->bus(), request, services, [&](std::string text) { reply = std::move(text); });
        REQUIRE_FALSE(reply.empty());
        return parse(reply);
    }

    Json readRoom()
    {
        const auto response = ask(R"({"op":"readRoom"})");
        REQUIRE(response["ok"].boolean());
        return response["room"];
    }

    std::vector<std::string> missingNames(const Json &roomJson) const
    {
        std::vector<std::string> names;
        const auto &project = roomJson["project"];
        if (!project.has("missing"))
            return names;
        for (const auto &entry : project["missing"].array())
            names.push_back(entry.str());
        return names;
    }
};
} // namespace

TEST_CASE("A song whose file disappears while the project is open appears in the room state and leaves when it returns",
          "[missing][e2e]")
{
    MissingHarness h;
    const auto projectDir = h.temp.path / "Fim de tarde";
    const auto aurora = h.addSong(projectDir, "Aurora.wav", "media/aurora.wav", 0.97);
    const auto mare = h.addSong(projectDir, "Maré alta.wav", "media/mare.wav", 1.0);
    // Stretched copy for Aurora so Tracktion does not hold Aurora's original file open in the graph.
    const auto stretchedPath = h.temp.path / "stretched-aurora.wav";
    writeWav(stretchedPath, kSongSamples * 2);

    auto playback = std::make_unique<PlaybackSession>(
        h.session->bus(), [&](const std::string &rel) { return projectDir / utf8ToPath(rel); },
        std::make_unique<TestManager>(),
        [&](const Id &mediaId, double speed) -> std::optional<StretchedFile> {
            if (mediaId == aurora.media && speed != 1.0)
                return StretchedFile{stretchedPath, nullptr};
            return std::nullopt;
        });
    const auto syncMissing = [&] {
        if (const auto missing = playback->missingMedia())
            h.saver->setEngineMissing(*missing);
    };
    playback->setOnMissingMediaChanged(syncMissing);
    h.saver->update();
    h.changedCount = 0;

    // Initial state: both files exist, so nothing is missing.
    CHECK(playback->missingMedia() == std::optional<std::vector<Id>>{{}});
    CHECK(h.missingNames(h.readRoom()).empty());

    // Move Aurora's original file out of the project once Tracktion releases its cache handle.
    const auto original = toJuceFile(aurora.file);
    const auto away = toJuceFile(h.temp.path / "away-aurora.wav");
    waitUntilClosed(*playback, original);
    REQUIRE(original.copyFileTo(away));
    REQUIRE(original.deleteFile());

    // Switching Aurora back to speed 1.0 makes the engine try to open the missing original.
    REQUIRE(h.session->bus().execute(SetClipSpeedCommand{aurora.clip, 1.0}).ok);
    h.saver->update();

    CHECK(playback->missingMedia() == std::optional<std::vector<Id>>{{aurora.media}});
    const auto afterLoss = h.readRoom();
    CHECK(h.missingNames(afterLoss) == std::vector<std::string>{"Aurora"});
    CHECK_FALSE(afterLoss["project"].has("allMissing"));
    CHECK(h.changedCount > 0);

    // Dismissing hides the notice without changing the project or undo history, and survives further edits.
    const auto revBeforeDismiss = h.session->bus().revision();
    const auto dismissed = h.ask(R"({"op":"dismissMissingSongs"})");
    REQUIRE(dismissed["ok"].boolean());
    CHECK(h.missingNames(dismissed["room"]).empty());
    CHECK(h.session->bus().revision() == revBeforeDismiss);
    CHECK(h.session->bus().canUndo());

    REQUIRE(h.session->bus().execute(MoveClipCommand{aurora.clip, aurora.track, 0.5}).ok);
    h.saver->update();
    CHECK(h.missingNames(h.readRoom()).empty());

    // When the file returns, the engine sees it ready again; losing it a second time brings the notice back.
    REQUIRE(away.copyFileTo(original));
    REQUIRE(h.session->bus().execute(MoveClipCommand{aurora.clip, aurora.track, 0.25}).ok);
    h.saver->update();
    CHECK(playback->missingMedia() == std::optional<std::vector<Id>>{{}});

    REQUIRE(h.session->bus().execute(SetClipSpeedCommand{aurora.clip, 0.97}).ok);
    waitUntilClosed(*playback, original);
    REQUIRE(original.deleteFile());
    REQUIRE(h.session->bus().execute(SetClipSpeedCommand{aurora.clip, 1.0}).ok);
    h.saver->update();
    CHECK(h.missingNames(h.readRoom()) == std::vector<std::string>{"Aurora"});

    // Putting the file back removes it from the notice automatically.
    REQUIRE(away.moveFileTo(original));
    REQUIRE(h.session->bus().execute(MoveClipCommand{aurora.clip, aurora.track, 0.75}).ok);
    h.saver->update();
    CHECK(playback->missingMedia() == std::optional<std::vector<Id>>{{}});
    CHECK(h.missingNames(h.readRoom()).empty());
}

TEST_CASE("A song whose file disappears is noticed on seek without any edit after the loss", "[missing][e2e]")
{
    MissingHarness h;
    const auto projectDir = h.temp.path / "Fim de tarde";
    const auto mare = h.addSong(projectDir, "Maré alta.wav", "media/mare.wav", 1.0);
    const auto aurora = h.addSong(projectDir, "Aurora.wav", "media/aurora.wav", 1.0);
    // Place Aurora far ahead of the playhead at 0 so Tracktion closes its reader while idle.
    constexpr double auroraStartBeat = 100.0;
    REQUIRE(h.session->bus().execute(MoveClipCommand{aurora.clip, aurora.track, auroraStartBeat}).ok);

    auto playback = std::make_unique<PlaybackSession>(
        h.session->bus(), [&](const std::string &rel) { return projectDir / utf8ToPath(rel); },
        std::make_unique<TestManager>());
    playback->setOnMissingMediaChanged([&] {
        if (const auto missing = playback->missingMedia())
            h.saver->setEngineMissing(*missing);
    });
    h.saver->update();
    h.changedCount = 0;

    const auto original = toJuceFile(aurora.file);
    auto &impl = PlaybackTestAccess::get(PlaybackSessionTestAccess::engine(*playback));
    // Stop the graph and cache from holding Aurora's file, then restore the context while the graph is still marked
    // late so the subsequent seek() exercises buildGraphFor() -> markGone() without any edit after the loss.
    impl.closer.stopTimer();
    impl.held.clear();
    impl.edit->getTransport().freePlaybackContext();
    impl.engine.getAudioFileManager().releaseFile(tracktion::AudioFile(impl.engine, original));
    waitUntilClosed(*playback, original);
    REQUIRE(original.deleteFile());
    impl.edit->getTransport().ensureContextAllocated(true);

    // No edit after the file disappears: seeking onto Aurora triggers buildGraphFor() -> markGone().
    const auto snap = h.session->bus().snapshot();
    const auto auroraStartSample =
        static_cast<std::int64_t>(startSample(auroraStartBeat, snap.sampleRate, snap.tempo.bpm));
    REQUIRE_FALSE(playback->seek(auroraStartSample));
    h.saver->update();

    CHECK(playback->missingMedia() == std::optional<std::vector<Id>>{{aurora.media}});
    CHECK(h.missingNames(h.readRoom()) == std::vector<std::string>{"Aurora"});
    CHECK(h.changedCount > 0);
}

TEST_CASE("A song whose file disappears is noticed on play without any edit after the loss", "[missing][e2e]")
{
    MissingHarness h;
    const auto projectDir = h.temp.path / "Fim de tarde";
    const auto aurora = h.addSong(projectDir, "Aurora.wav", "media/aurora.wav", 1.0);
    const auto mare = h.addSong(projectDir, "Maré alta.wav", "media/mare.wav", 1.0);
    REQUIRE(h.session->bus().execute(MoveClipCommand{mare.clip, mare.track, 100.0}).ok);

    auto playback = std::make_unique<PlaybackSession>(
        h.session->bus(), [&](const std::string &rel) { return projectDir / utf8ToPath(rel); },
        std::make_unique<TestManager>());
    playback->setOnMissingMediaChanged([&] {
        if (const auto missing = playback->missingMedia())
            h.saver->setEngineMissing(*missing);
    });
    h.saver->update();
    h.changedCount = 0;

    const auto original = toJuceFile(aurora.file);
    auto &impl = PlaybackTestAccess::get(PlaybackSessionTestAccess::engine(*playback));
    // Same setup as the seek test: close Aurora's file while the graph is still marked late, then delete it with no
    // subsequent edit so play() at sample 0 exercises buildGraphFor() -> markGone().
    impl.closer.stopTimer();
    impl.held.clear();
    impl.edit->getTransport().freePlaybackContext();
    impl.engine.getAudioFileManager().releaseFile(tracktion::AudioFile(impl.engine, original));
    waitUntilClosed(*playback, original);
    REQUIRE(original.deleteFile());
    impl.edit->getTransport().ensureContextAllocated(true);

    REQUIRE_FALSE(playback->play());
    h.saver->update();

    CHECK(playback->missingMedia() == std::optional<std::vector<Id>>{{aurora.media}});
    CHECK(h.missingNames(h.readRoom()) == std::vector<std::string>{"Aurora"});
    CHECK(h.changedCount > 0);
}

TEST_CASE("Dismissing the missing-file notice holds across edits until another song disappears or the same one returns "
          "and disappears again",
          "[missing]")
{
    MissingHarness h;
    const auto projectDir = h.temp.path / "Fim de tarde";
    const auto aurora = h.addSong(projectDir, "Aurora.wav", "media/aurora.wav");
    const auto mare = h.addSong(projectDir, "Maré alta.wav", "media/mare.wav");
    h.saver->update();
    h.changedCount = 0;

    // One song loses its file: notice appears once, and does not repeat on subsequent edits.
    h.saver->setEngineMissing({aurora.media});
    h.saver->update();
    const auto first = h.readRoom();
    CHECK(h.missingNames(first) == std::vector<std::string>{"Aurora"});
    CHECK_FALSE(first["project"].has("allMissing"));
    CHECK(h.changedCount == 1);

    h.saver->setEngineMissing({aurora.media});
    h.saver->update();
    CHECK(h.changedCount == 1);
    CHECK(h.readRoom()["revision"].number() == first["revision"].number());

    // Dismissing hides it even if the engine reports the same missing song again on later edits.
    const auto rev = h.session->bus().revision();
    const auto dismissed = h.ask(R"({"op":"dismissMissingSongs"})");
    REQUIRE(dismissed["ok"].boolean());
    CHECK(h.missingNames(dismissed["room"]).empty());
    CHECK(h.session->bus().revision() == rev);

    h.saver->update();
    const auto afterDismissCount = h.changedCount;
    h.saver->setEngineMissing({aurora.media});
    h.saver->update();
    CHECK(h.missingNames(h.readRoom()).empty());
    CHECK(h.changedCount == afterDismissCount);

    // Another song loses its file: the notice comes back, now with all songs missing.
    h.saver->setEngineMissing({aurora.media, mare.media});
    h.saver->update();
    const auto bothMissing = h.readRoom();
    CHECK(h.missingNames(bothMissing) == std::vector<std::string>{"Aurora", "Maré alta"});
    CHECK(bothMissing["project"].has("allMissing"));
    if (bothMissing["project"].has("allMissing"))
        CHECK(bothMissing["project"]["allMissing"].boolean());

    // Aurora returns: it leaves the notice, while Maré alta stays.
    h.saver->setEngineMissing({mare.media});
    h.saver->update();
    const auto onlyMare = h.readRoom();
    CHECK(h.missingNames(onlyMare) == std::vector<std::string>{"Maré alta"});
    CHECK_FALSE(onlyMare["project"].has("allMissing"));

    // Dismiss Maré alta, then it returns and disappears again: notice comes back.
    REQUIRE(h.ask(R"({"op":"dismissMissingSongs"})")["ok"].boolean());
    h.saver->setEngineMissing({});
    h.saver->update();
    h.saver->setEngineMissing({mare.media});
    h.saver->update();
    CHECK(h.missingNames(h.readRoom()) == std::vector<std::string>{"Maré alta"});

    // Last missing song returns: notice clears.
    h.saver->setEngineMissing({});
    h.saver->update();
    CHECK(h.missingNames(h.readRoom()).empty());
}

TEST_CASE("Songs missing at open keep working, leave the notice when they return, and removed songs stay out",
          "[missing]")
{
    MissingHarness h;
    const auto stagingDir = h.temp.path / "staging";
    const auto m1 = generateId(), t1 = generateId(), c1 = generateId(), q1 = generateId();
    const auto m2 = generateId(), t2 = generateId(), c2 = generateId(), q2 = generateId();
    writeWav(stagingDir / "media/aurora.wav");
    writeWav(stagingDir / "media/mare.wav");

    ProjectSession::Options seedOpts;
    seedOpts.dispatcher = [](std::function<void()> done) { done(); };
    {
        ProjectSession seed(std::move(seedOpts));
        REQUIRE(seed.bus()
                    .execute(ImportMediaCommand{m1, pathToUtf8(stagingDir / "media/aurora.wav"), "sha256:0000",
                                                kSongSamples})
                    .ok);
        REQUIRE(seed.bus().execute(AddTrackCommand{t1, "Aurora"}).ok);
        REQUIRE(seed.bus().execute(CreateClipCommand{c1, t1, m1, 0.0, 0, kSongSamples, 0.0, 0.0}).ok);
        REQUIRE(seed.bus().execute(AddToQueueCommand{q1, "Aurora.wav"}).ok);
        REQUIRE(seed.bus().execute(LinkQueueEntryCommand{q1, m1, c1}).ok);
        REQUIRE(
            seed.bus()
                .execute(ImportMediaCommand{m2, pathToUtf8(stagingDir / "media/mare.wav"), "sha256:0000", kSongSamples})
                .ok);
        REQUIRE(seed.bus().execute(AddTrackCommand{t2, "Maré alta"}).ok);
        REQUIRE(seed.bus().execute(CreateClipCommand{c2, t2, m2, 4.0, 0, kSongSamples, 0.0, 0.0}).ok);
        REQUIRE(seed.bus().execute(AddToQueueCommand{q2, "Maré alta.wav"}).ok);
        REQUIRE(seed.bus().execute(LinkQueueEntryCommand{q2, m2, c2}).ok);

        const auto savedFolder = h.temp.path / "SavedOpen";
        REQUIRE(seed.saveProjectAs(savedFolder).ok);
        // Delete Aurora's file before opening (#242).
        const auto savedMedia = seed.bus().snapshot().media;
        const auto auroraPath = savedFolder / utf8ToPath(savedMedia[0].path);
        REQUIRE(toJuceFile(auroraPath).deleteFile());
        h.openDir = savedFolder;
    }

    // Open the saved project with Aurora already missing (#242 preserved).
    std::optional<ProjectControl::Saved> openResult;
    h.saver->openProject([&](const ProjectControl::Saved &res) { openResult = res; });
    REQUIRE(waitUntil([&] { return openResult.has_value(); }));
    REQUIRE(openResult->outcome == ProjectControl::Saved::Outcome::Done);
    h.saver->update();
    const auto atOpen = h.readRoom();
    CHECK(h.missingNames(atOpen) == std::vector<std::string>{"Aurora"});
    CHECK_FALSE(atOpen["project"]["unsaved"].boolean());

    // When the engine later reports nothing missing (the file returned), Aurora leaves the notice without reopening.
    h.saver->setEngineMissing({});
    h.saver->update();
    CHECK(h.missingNames(h.readRoom()).empty());

    // If Aurora disappears again and the person removes it from the Sala, its leftover MediaItem stays out of the
    // notice.
    h.saver->setEngineMissing({m1});
    h.saver->update();
    CHECK(h.missingNames(h.readRoom()) == std::vector<std::string>{"Aurora"});

    // Deleting the linked clip also removes its queue entry, while leaving m1 in project.media.
    REQUIRE(h.session->bus().execute(DeleteClipCommand{c1}).ok);
    REQUIRE(h.session->bus().snapshot().media.size() == 2);
    h.saver->setEngineMissing({m1});
    h.saver->update();
    CHECK(h.missingNames(h.readRoom()).empty());
}

TEST_CASE("A song already missing when the session opens leaves the notice when its file returns on a non-media edit",
          "[missing][openReturn]")
{
    MissingHarness h;
    const auto projectDir = h.temp.path / "Fim de tarde";
    const auto aurora = h.addSong(projectDir, "Aurora.wav", "media/aurora.wav", 1.0);
    const auto mare = h.addSong(projectDir, "Maré alta.wav", "media/mare.wav", 1.0);
    // Delete Aurora's file before PlaybackSession is created.
    REQUIRE(toJuceFile(aurora.file).deleteFile());

    auto playback = std::make_unique<PlaybackSession>(
        h.session->bus(), [&](const std::string &rel) { return projectDir / utf8ToPath(rel); },
        std::make_unique<TestManager>());
    const auto syncMissing = [&] {
        if (const auto missing = playback->missingMedia())
            h.saver->setEngineMissing(*missing);
    };
    playback->setOnMissingMediaChanged(syncMissing);
    syncMissing();
    h.saver->update();

    REQUIRE(playback->missingMedia() == std::optional<std::vector<Id>>{{aurora.media}});
    REQUIRE(h.missingNames(h.readRoom()) == std::vector<std::string>{"Aurora"});

    // Put Aurora's file back on disk and perform an edit that does not touch project.media.
    writeWav(aurora.file);
    REQUIRE(h.session->bus().execute(MoveClipCommand{aurora.clip, aurora.track, 0.5}).ok);
    h.saver->update();

    CHECK(playback->missingMedia() == std::optional<std::vector<Id>>{{}});
    CHECK(h.missingNames(h.readRoom()).empty());
}

TEST_CASE("An engine that rejected the project keeps the opening missing-file notice until it loads", "[missing]")
{
    MissingHarness h;
    const auto stagingDir = h.temp.path / "staging";
    const auto m1 = generateId(), t1 = generateId(), c1 = generateId(), q1 = generateId();
    writeWav(stagingDir / "media/aurora.wav");

    Path savedFolder = h.temp.path / "SavedRejected";
    Path auroraPath;
    {
        ProjectSession::Options seedOpts;
        seedOpts.dispatcher = [](std::function<void()> done) { done(); };
        ProjectSession seed(std::move(seedOpts));
        REQUIRE(seed.bus()
                    .execute(ImportMediaCommand{m1, pathToUtf8(stagingDir / "media/aurora.wav"), "sha256:0000",
                                                kSongSamples})
                    .ok);
        REQUIRE(seed.bus().execute(AddTrackCommand{t1, "Aurora"}).ok);
        // Place the clip past Tracktion's maximum edit end so PlaybackEngine::apply() throws and loaded stays false.
        REQUIRE(seed.bus().execute(CreateClipCommand{c1, t1, m1, 1e9, 0, kSongSamples, 0.0, 0.0}).ok);
        REQUIRE(seed.bus().execute(AddToQueueCommand{q1, "Aurora.wav"}).ok);
        REQUIRE(seed.bus().execute(LinkQueueEntryCommand{q1, m1, c1}).ok);
        REQUIRE(seed.saveProjectAs(savedFolder).ok);
        auroraPath = savedFolder / utf8ToPath(seed.bus().snapshot().media[0].path);
        REQUIRE(toJuceFile(auroraPath).deleteFile());
        h.openDir = savedFolder;
    }

    std::optional<ProjectControl::Saved> openResult;
    h.saver->openProject([&](const ProjectControl::Saved &res) { openResult = res; });
    REQUIRE(waitUntil([&] { return openResult.has_value(); }));
    REQUIRE(openResult->outcome == ProjectControl::Saved::Outcome::Done);

    // The engine rejects the snapshot (loaded == false), so it must not wipe out the #242 opening notice.
    auto playback = std::make_unique<PlaybackSession>(
        h.session->bus(), [&](const std::string &rel) { return savedFolder / utf8ToPath(rel); },
        std::make_unique<TestManager>());
    const auto syncMissing = [&] {
        if (const auto missing = playback->missingMedia())
            h.saver->setEngineMissing(*missing);
    };
    playback->setOnMissingMediaChanged(syncMissing);
    syncMissing();
    h.saver->update();

    CHECK_FALSE(playback->missingMedia().has_value());
    CHECK(h.missingNames(h.readRoom()) == std::vector<std::string>{"Aurora"});

    // Put Aurora's file back and fix the clip position so the engine loads with an empty missing list: the callback
    // must still fire (nullopt -> empty) and clear the opening notice.
    writeWav(auroraPath);
    REQUIRE(h.session->bus().execute(MoveClipCommand{c1, t1, 0.0}).ok);
    h.saver->update();

    CHECK(playback->missingMedia() == std::optional<std::vector<Id>>{{}});
    CHECK(h.missingNames(h.readRoom()).empty());
}
