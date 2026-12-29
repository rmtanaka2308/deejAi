// Acceptance tests for #434: a song of the project is separated in the background, by any separator, and its stems stay
// in the cache. Everything is the real thing, down to the files, except the separator.
#include "CacheFiles.h"
#include "PlatformFile.h"
#include "ProjectStems.h"
#include "StemCacheInternal.h"
#include "TestFixtures.h"

#include "Json.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <juce_audio_formats/juce_audio_formats.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::media;
using namespace deejai::media::test;
namespace fs = std::filesystem;

constexpr std::uint64_t noLimit = std::numeric_limits<std::uint64_t>::max();

std::string readFile(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

// Every file and folder below this one, half-made ones included. Compare with double parentheses: trying to print audio
// as text stops the Debug build on Windows with a dialog.
using Files = std::map<std::string, std::string>;
Files filesIn(const fs::path &directory)
{
    Files files;
    if (fs::exists(directory))
        for (const auto &entry : fs::recursive_directory_iterator(directory))
            files[entry.path().lexically_relative(directory).generic_string()] =
                entry.is_directory() ? "folder" : readFile(entry.path());
    return files;
}

// A different tone in each channel, with a sharp pulse every quarter of a second. It fades at the ends, where changing
// the rate of a sound that starts at once would ring.
std::vector<float> makeSong(int rate, int channels, std::int64_t frames, double hz)
{
    std::vector<float> song;
    for (std::int64_t i = 0; i < frames; ++i)
    {
        const double seconds = static_cast<double>(i) / rate;
        const double toPulse = (seconds * 4 - std::round(seconds * 4)) / 4;
        const double fade = std::min({1.0, seconds * 50, static_cast<double>(frames - 1 - i) / rate * 50});
        for (int channel = 0; channel < channels; ++channel)
            song.push_back(
                static_cast<float>(fade * (0.5 * std::sin(2 * std::numbers::pi * hz * (channel + 1) * seconds) +
                                           0.3 * std::exp(-toPulse * toPulse / (2 * 1e-4 * 1e-4)))));
    }
    return song;
}

// Each stem is the song at a volume of its own, so where every sample must be, and in which file, is known.
class FakeSeparator final : public StemSeparator
{
  public:
    SeparatorIdentity identity() const override
    {
        return {"fake", version, sampleRate};
    }

    SeparationResult separate(const SeparationRequest &request) override
    {
        ++runs;
        // It should delete this, and never does.
        std::ofstream(request.outputs[0].parent_path() / "stems.partial") << "half";
        if (refusal)
            return {SeparationStatus::Error, SeparationError{*refusal, "refused"}};
        auto song = readWavWithJuce(request.input);
        const auto asked = request.part.value_or(SampleRange{0, song.numFrames});
        if (!song.ok || !song.isFloat || song.sampleRate != sampleRate || asked.startSample < 0 ||
            asked.length() <= 0 || asked.endSample > song.numFrames)
            return {SeparationStatus::Error, SeparationError{SeparationErrorCode::Failed, "wrong input"}};
        song.interleaved = {song.interleaved.begin() + asked.startSample * song.channels,
                            song.interleaved.begin() + asked.endSample * song.channels};
        askedFrames += asked.length();
        for (std::size_t i = 0; i < media::kStemCount; ++i)
        {
            auto stem = song.interleaved;
            for (auto &sample : stem)
                sample *= volumes[i];
            if (i == 2 && brokenSample)
                stem[stem.size() / 2] = *brokenSample;
            if (i == 3)
                stem.resize(stem.size() - static_cast<std::size_t>(missingFrames * song.channels));
            writePcmWavFile(request.outputs[i], sampleRate, song.channels, stem, true);
            for (const double progress : {(static_cast<double>(i) + 1) / media::kStemCount, 0.1, std::nan("")})
                request.onProgress(progress);
            if (i != 1)
                continue;
            halfway = true;
            while (pauseHalfway && !request.isCancelled())
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            if (request.isCancelled())
                return {SeparationStatus::Cancelled, {}};
            if (failHalfway)
                return {SeparationStatus::Error, SeparationError{SeparationErrorCode::Failed, "gave up"}};
        }
        return {SeparationStatus::Ok, {}};
    }

    // Set before the separation starts.
    std::string version = "1";
    int sampleRate = 44100;
    std::array<float, media::kStemCount> volumes{0.4f, 0.3f, 0.2f, 0.1f};
    int missingFrames = 0;
    std::optional<float> brokenSample;
    std::optional<SeparationErrorCode> refusal;
    bool failHalfway = false;

    std::atomic_bool pauseHalfway = false;
    std::atomic_bool halfway = false;
    std::atomic_int runs = 0;
    // Of all the runs together, at its rate. The time that a separation takes depends on it.
    std::atomic<std::int64_t> askedFrames = 0;
};

// One open project, as the app will assemble it.
class Session
{
  public:
    explicit Session(fs::path projectFolder, std::shared_ptr<FakeSeparator> fake = std::make_shared<FakeSeparator>(),
                     std::uint64_t cacheLimit = kStemCacheLimit)
        : folder(std::move(projectFolder)), separator(std::move(fake)), maxCacheBytes(cacheLimit)
    {
        JobManager::Options options;
        options.prepare = [this](const JobRequest &request, const CommandBus &) {
            return stems->prepare(std::get<StemJob>(request));
        };
        options.onChange = [this](const JobStatus &status) {
            history[status.id].push_back(status);
            if (stems)
                stems->jobChanged(status);
        };
        jobs = std::make_unique<JobManager>(*bus, std::move(options));
        open();
    }
    ~Session()
    {
        stems.reset();
    }

    // Opens an empty project in another folder while the jobs of this one may still be running.
    void replaceProject(fs::path projectFolder)
    {
        stems.reset();
        auto next = std::make_unique<CommandBus>();
        jobs->projectReplaced(*next);
        bus = std::move(next);
        folder = std::move(projectFolder);
        open();
    }

    fs::path wav(const Id &media) const
    {
        return folder / "media" / (media + ".wav");
    }
    fs::path cache() const
    {
        return folder / "stems";
    }

    Id addSong(const std::vector<float> &song, int rate = 48000, int channels = 2)
    {
        const auto media = generateId();
        fs::create_directories(folder / "media");
        writePcmWavFile(wav(media), rate, channels, song, true);
        const auto added = bus->execute(ImportMediaCommand{media, "media/" + media + ".wav", "sha256:" + media,
                                                           static_cast<std::int64_t>(song.size()) / channels});
        REQUIRE(added.ok);
        return media;
    }

    Id ask(const Id &media, std::optional<SampleRange> part = {})
    {
        const auto started = jobs->start(StemJob{media, part});
        if (const auto *error = std::get_if<JobError>(&started))
            FAIL("The separation did not start: " << error->message);
        return std::get<Id>(started);
    }
    void waitUntil(const std::string &what, const std::function<bool()> &condition)
    {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(20);
        while (!condition())
        {
            if (std::chrono::steady_clock::now() >= deadline)
                FAIL("Never happened: " << what);
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
            jobs->pump();
        }
    }
    JobStatus waitEnd(const Id &job)
    {
        waitUntil("the job ends", [&] { return !history[job].empty() && history[job].back().finished(); });
        return history[job].back();
    }
    std::shared_ptr<const CachedStems> separate(const Id &media, std::optional<SampleRange> part = {})
    {
        const auto end = waitEnd(ask(media, part));
        INFO((end.error ? end.error->message : ""));
        REQUIRE(end.state == JobState::Done);
        CHECK(end.result == JobResult{StemJobResult{media}});
        auto ready = stems->find({media, part});
        REQUIRE(ready);
        return ready;
    }

    fs::path folder;
    std::shared_ptr<FakeSeparator> separator;
    std::uint64_t maxCacheBytes;
    detail::StemCacheHooks hooks;
    std::unique_ptr<CommandBus> bus = std::make_unique<CommandBus>();
    std::unique_ptr<JobManager> jobs;
    std::unique_ptr<ProjectStems> stems;
    // Everything that was announced of each job.
    std::map<Id, std::vector<JobStatus>> history;

  private:
    void open()
    {
        ProjectStems::Options options;
        options.projectDirectory = folder;
        options.separator = separator;
        options.maxCacheBytes = maxCacheBytes;
        options.prepareStems = [this](const StemCacheOptions &request) {
            return detail::prepareStemsWithHooks(request, hooks);
        };
        stems = std::make_unique<ProjectStems>(*jobs, *bus, std::move(options));
    }
};

// Reads the stems with the library that plays them in the app, and checks that each one is the song, or the part of it
// that they have, at the volume that the separator gave it, sample by sample.
void checkStems(const CachedStems &stems, const std::vector<float> &song, int rate, int channels,
                const std::array<float, media::kStemCount> &volumes, double tolerance)
{
    const auto all = static_cast<std::int64_t>(song.size()) / channels;
    CHECK(stems.sampleRate == rate);
    CHECK(stems.channels == channels);
    CHECK(stems.durationSamples == all);
    const auto part = stems.part.value_or(SampleRange{0, all});
    const auto frames = static_cast<int>(part.length());
    const double gain = std::pow(10, stems.gainDb / 20);
    for (std::size_t i = 0; i < media::kStemCount; ++i)
    {
        INFO(media::kStemNames[i]);
        CHECK(stems.files[i].filename() == std::string(media::kStemNames[i]) + ".flac");
        juce::FlacAudioFormat format;
        const std::unique_ptr<juce::AudioFormatReader> reader(
            format.createReaderFor(juce::File(juce::String::fromUTF8(detail::pathToUtf8(stems.files[i]).c_str()))
                                       .createInputStream()
                                       .release(),
                                   true));
        REQUIRE(reader);
        CHECK(reader->bitsPerSample == 16);
        CHECK(reader->sampleRate == rate);
        REQUIRE(static_cast<int>(reader->numChannels) == channels);
        REQUIRE(reader->lengthInSamples == frames);
        juce::AudioBuffer<float> audio(channels, frames);
        REQUIRE(reader->read(&audio, 0, frames, 0, true, true));
        double worst = 0;
        for (int frame = 0; frame < frames; ++frame)
            for (int channel = 0; channel < channels; ++channel)
                worst = std::max(
                    worst,
                    std::abs(audio.getSample(channel, frame) / gain -
                             static_cast<double>(volumes[i]) *
                                 song[static_cast<std::size_t>((part.startSample + frame) * channels + channel)]));
        CHECK(worst <= tolerance);
    }
}

// Half a step of 16 bits, with a margin for the arithmetic.
constexpr double sameRateTolerance = 0.51 / 32768;
// Going to the rate of the model and back also passes through two filters. They were measured to change this song by
// 0.00003 at most, except its last sample, which has nothing after it to filter: 0.0003, or 0.00012 in the loudest
// stem. One sample out of place would be an error of 0.008 in the quietest stem.
constexpr double otherRateTolerance = 0.0002;

const std::string leftover = ".deejai-media-0123456789abcdef0123456789abcdef.tmp";
} // namespace

TEST_CASE("A song is separated in the background into four files that line up with it", "[stems]")
{
    const ScopedTempDir temp("stems");
    Session session(temp.path() / "project");
    session.separator->pauseHalfway = true;

    struct Case
    {
        int rate, channels;
        double tolerance;
    };
    // The model works at 44.1 kHz. The lengths are not a whole number of samples at the other rate.
    const auto [rate, channels, tolerance] =
        GENERATE(Case{48000, 2, otherRateTolerance}, Case{44100, 1, sameRateTolerance});
    const auto song = makeSong(rate, channels, 2 * rate + 17, 440);
    const auto media = session.addSong(song, rate, channels);
    // A run that died left this, and someone else put the other one there.
    fs::create_directories(session.cache() / leftover);
    std::ofstream(session.cache() / leftover / "vocals.flac") << "half";
    std::ofstream(session.cache() / "notes.txt") << "mine";

    const auto before = std::chrono::steady_clock::now();
    const auto job = session.ask(media);
    CHECK(std::chrono::steady_clock::now() - before < std::chrono::milliseconds(100)); // RNF-05
    session.waitUntil("the separation is halfway", [&] { return session.separator->halfway.load(); });
    session.jobs->pump();
    CHECK(session.history[job].back().state == JobState::Running);
    CHECK_FALSE(session.stems->find(media));
    session.separator->pauseHalfway = false;
    REQUIRE(session.waitEnd(job).state == JobState::Done);

    double last = 0;
    int middle = 0;
    for (const auto &status : session.history[job])
    {
        CHECK(status.kind == JobKind::SeparateStems);
        CHECK(status.subject == JobSubject{media, {}});
        CHECK(status.progress.value_or(0) >= last);
        last = status.progress.value_or(0);
        middle += last > 0.2 && last < 0.95;
    }
    CHECK(last == 1);
    CHECK(middle >= 2);

    const auto stems = session.stems->find(media);
    REQUIRE(stems);
    CHECK(stems->gainDb == 0);
    checkStems(*stems, song, rate, channels, session.separator->volumes, tolerance);

    const auto name = referenceSha256(session.wav(media));
    CHECK(stems->files[0].parent_path() == session.cache() / name);
    auto files = filesIn(session.cache());
    CHECK(files.size() == 7); // The folder, its five files and what is not ours.
    CHECK(files["notes.txt"] == "mine");
    const auto manifest = wire::parse(files.at(name + "/manifest.json"));
    CHECK(manifest["formatVersion"].number() == 1);
    CHECK(manifest["songSha256"].str() == name);
    CHECK(manifest["model"].str() == "fake");
    CHECK(manifest["modelVersion"].str() == "1");
    CHECK(manifest["sampleRate"].number() == rate);
    CHECK(manifest["channels"].number() == channels);
    CHECK(manifest["durationSamples"].number() == 2 * rate + 17);
}

TEST_CASE("A separation never waits for the disk to confirm what it writes", "[stems]")
{
    const ScopedTempDir temp("stems_waits");
    const auto wav = temp.path() / "song.wav";
    // At another rate than the model, so that it also needs the files of the conversions.
    writePcmWavFile(wav, 48000, 2, makeSong(48000, 2, 48000, 440), true);
    const DeviceWaits waits;
    REQUIRE(prepareStems({wav, temp.path() / "stems", std::make_shared<FakeSeparator>(), noLimit, {}, {}}).stems);
    CHECK(waits.names() == std::vector<std::string>{});
}

TEST_CASE("Stems too loud for 16 bits are turned down together, and still add up to the song", "[stems]")
{
    const ScopedTempDir temp("stems_loud");
    Session session(temp.path() / "project");
    session.separator->volumes = {2.5f, 0.3f, -1.6f, -0.2f};
    // Both errors grow with the volume that is given back.
    const auto [rate, tolerance] =
        GENERATE(std::pair{44100, 2.3 * sameRateTolerance}, std::pair{48000, 2.5 / 0.4 * otherRateTolerance});
    const auto song = makeSong(rate, 2, rate, 440);
    const auto stems = session.separate(session.addSong(song, rate));
    CHECK(stems->gainDb < 0);
    CHECK(stems->gainDb > -7); // The loudest reaches 2.5 * 0.8, which is 6 dB too much.
    checkStems(*stems, song, rate, 2, session.separator->volumes, tolerance);
}

TEST_CASE("A song is separated once, and again only when its stems are missing, damaged or from another model",
          "[stems]")
{
    const ScopedTempDir temp("stems_again");
    const auto song = makeSong(44100, 2, 44100, 440);
    const auto separator = std::make_shared<FakeSeparator>();
    // Each time in a project that was just opened, with the same song under another id.
    const auto separate = [&] {
        Session session(temp.path() / "project", separator);
        const auto stems = session.separate(session.addSong(song, 44100));
        checkStems(*stems, song, 44100, 2, separator->volumes, sameRateTolerance);
        return stems->files[0].parent_path();
    };
    const auto folder = separate();
    const auto cache = folder.parent_path();
    const auto good = filesIn(cache);
    separate();
    CHECK(separator->runs == 1);
    CHECK((filesIn(cache) == good));

    const std::map<std::string, std::function<void()>> accidents{
        {"a flipped bit",
         [&] {
             std::fstream file(folder / "bass.flac", std::ios::binary | std::ios::in | std::ios::out);
             file.seekg(-100, std::ios::end);
             const auto byte = static_cast<char>(file.get() ^ 1);
             file.seekp(-100, std::ios::end);
             file.put(byte);
         }},
        {"a missing stem", [&] { fs::remove(folder / "drums.flac"); }},
        {"a missing manifest", [&] { fs::remove(folder / "manifest.json"); }},
        {"half a manifest", [&] { fs::resize_file(folder / "manifest.json", 40); }},
        {"a deleted folder", [&] { fs::remove_all(cache); }},
    };
    for (const auto &[what, happens] : accidents)
    {
        INFO(what);
        const int runs = separator->runs;
        happens();
        separate();
        CHECK(separator->runs == runs + 1);
        CHECK((filesIn(cache) == good));
    }

    const int runs = separator->runs;
    separator->version = "2";
    separate();
    CHECK(separator->runs == runs + 1);
    const auto files = filesIn(cache);
    CHECK(files.size() == good.size());
    CHECK(wire::parse(readFile(folder / "manifest.json"))["modelVersion"].str() == "2");
}

TEST_CASE("When the memory runs out or the disk does not serve, the person reads what to do", "[stems]")
{
    const auto [refusal, cause, code, message] =
        GENERATE(table<SeparationErrorCode, StemErrorCode, ErrorCode, std::string>(
            {{SeparationErrorCode::NoMemory, StemErrorCode::NoMemory, ErrorCode::InternalError,
              "Faltou memória para separar a voz e os instrumentos. Feche outros programas e tente de novo."},
             {SeparationErrorCode::OtherVersion, StemErrorCode::SeparatorOtherVersion, ErrorCode::JobUnavailable,
              "O programa que separa a voz e os instrumentos é de outra versão do deejAi. Instale o deejAi de novo."},
             {SeparationErrorCode::UnsupportedDisk, StemErrorCode::UnsupportedDisk, ErrorCode::MediaWriteFailed,
              "Não dá para separar a voz e os instrumentos com o projeto neste disco. Salve o projeto no disco do "
              "computador e tente de novo."}}));
    const ScopedTempDir temp("stems_refused");
    Session session(temp.path() / "project");
    session.separator->refusal = refusal;
    const auto media = session.addSong(makeSong(48000, 2, 48000, 440));
    const auto end = session.waitEnd(session.ask(media));
    REQUIRE(end.state == JobState::Failed);
    CHECK(end.error->code == code);
    CHECK(end.error->message == message);
    CHECK(filesIn(session.cache()).empty());
    const auto result = prepareStems({session.wav(media), session.cache(), session.separator, noLimit, {}, {}});
    REQUIRE(result.error);
    CHECK(result.error->code == cause);
}

TEST_CASE("Whatever stops a separation leaves nothing behind and says why", "[stems]")
{
    const ScopedTempDir temp("stems_stop");
    const auto separator = std::make_shared<FakeSeparator>();
    std::optional<Session> session;
    session.emplace(temp.path() / "project", separator);
    session->separate(session->addSong(makeSong(48000, 2, 48000, 300)));
    const auto cache = session->cache();
    const auto ready = filesIn(cache);
    const auto media = session->addSong(makeSong(48000, 2, 48000, 440));
    separator->halfway = false;
    const auto startAndWaitHalfway = [&] {
        separator->pauseHalfway = true;
        const auto job = session->ask(media);
        session->waitUntil("the separation is halfway", [&] { return separator->halfway.load(); });
        return job;
    };
    const auto failsWith = [&](const Id &job, ErrorCode code) {
        const auto end = session->waitEnd(job);
        REQUIRE(end.state == JobState::Failed);
        CHECK(end.error->code == code);
        // It may reach the screen and the AI, and folders are private.
        CHECK(end.error->message.find("stems_stop") == std::string::npos);
    };

    // Do not return from a section: Catch2 would never find the ones after it.
    bool separatedAgain = false;
    SECTION("Someone cancels, and asks again later")
    {
        const auto job = startAndWaitHalfway();
        CHECK(session->jobs->cancel(job));
        CHECK(session->waitEnd(job).state == JobState::Cancelled);
        CHECK((filesIn(cache) == ready));
        separator->pauseHalfway = false;
        session->separate(media);
        separatedAgain = true;
    }
    SECTION("The project is replaced")
    {
        const auto job = startAndWaitHalfway();
        session->replaceProject(temp.path() / "other");
        CHECK(session->waitEnd(job).state == JobState::Cancelled);
        CHECK_FALSE(session->stems->find(media));
        CHECK(filesIn(session->cache()).empty());
    }
    SECTION("The app closes")
    {
        startAndWaitHalfway();
        session.reset();
    }
    SECTION("Another program changes the song")
    {
        const auto job = startAndWaitHalfway();
        writePcmWavFile(session->wav(media), 48000, 2, makeSong(48000, 2, 48000, 500), true);
        separator->pauseHalfway = false;
        failsWith(job, ErrorCode::MediaUnreadable);
    }
    SECTION("The song is gone")
    {
        fs::remove(session->wav(media));
        failsWith(session->ask(media), ErrorCode::MediaUnreadable);
    }
    SECTION("The separator gives up")
    {
        separator->failHalfway = true;
        failsWith(session->ask(media), ErrorCode::InternalError);
    }
    SECTION("The separator cannot run on this computer")
    {
        separator->refusal = SeparationErrorCode::Unavailable;
        failsWith(session->ask(media), ErrorCode::JobUnavailable);
    }
    SECTION("A stem ends before the song")
    {
        separator->missingFrames = 100;
        failsWith(session->ask(media), ErrorCode::InternalError);
    }
    SECTION("A stem has a sample that is not a number")
    {
        for (const auto sample : {std::numeric_limits<float>::quiet_NaN(), -std::numeric_limits<float>::infinity()})
            for (const int rate : {44100, 48000}) // With and without a conversion on the way back.
            {
                separator->brokenSample = sample;
                separator->sampleRate = rate;
                failsWith(session->ask(media), ErrorCode::InternalError);
                CHECK((filesIn(cache) == ready));
                const auto result = prepareStems({session->wav(media), cache, separator, noLimit, {}, {}});
                REQUIRE(result.error);
                CHECK(result.error->code == StemErrorCode::SeparatorFailed);
            }
    }
    SECTION("A stem has a sample so loud that all four would almost disappear")
    {
        // The rest of the four stems goes down by as much as the loudest sample passes full scale, and what 16 bits
        // lose there does not come back with the volume. At 16 times full scale (24 dB) their noise is still 72 dB
        // below full scale, under that of a vinyl record. Real stems stay far from it: they pass full scale when what
        // cancelled out in the song is pulled apart, which is a few dB. The test above has 6, and a float WAV may
        // bring its own excess on top of it.
        for (const float sample : {16.1f, -16.1f, 1e6f})
            for (const int rate : {44100, 48000}) // With and without a conversion on the way back.
            {
                INFO(sample << " at " << rate);
                separator->brokenSample = sample;
                separator->sampleRate = rate;
                failsWith(session->ask(media), ErrorCode::InternalError);
                CHECK_FALSE(session->stems->find(media));
                CHECK((filesIn(cache) == ready));
                const auto result = prepareStems({session->wav(media), cache, separator, noLimit, {}, {}});
                REQUIRE(result.error);
                CHECK(result.error->code == StemErrorCode::SeparatorFailed);
            }
        // Just below the limit it is one bad sample, and not a song that nobody hears.
        separator->brokenSample = 15.9f;
        CHECK(session->separate(media)->gainDb > -24.1);
        // It was not an answer to keep: the same song is separated again when asked.
        const auto other = session->addSong(makeSong(48000, 2, 48000, 550));
        separator->brokenSample = 1e6f;
        failsWith(session->ask(other), ErrorCode::InternalError);
        separator->brokenSample.reset();
        CHECK(session->separate(other)->gainDb == 0);
        separatedAgain = true;
    }
    SECTION("The disk has no space for it, which is known before the minutes of work")
    {
        const int runs = separator->runs;
        session->hooks.freeBytes = [] { return std::uint64_t{100'000}; };
        failsWith(session->ask(media), ErrorCode::MediaWriteFailed);
        CHECK(separator->runs == runs);
    }
    SECTION("The disk gets full while the stems are saved")
    {
        session->hooks.failWriteAfterBytes = 500'000;
        failsWith(session->ask(media), ErrorCode::MediaWriteFailed);
    }
    if (!separatedAgain)
        CHECK((filesIn(cache) == ready));
}

TEST_CASE("Asking twice separates once, and the other jobs go on meanwhile", "[stems]")
{
    const ScopedTempDir temp("stems_twice");
    Session session(temp.path() / "project");
    session.separator->pauseHalfway = true;
    const auto song = makeSong(44100, 2, 44100, 440);
    // The person imported the same file twice.
    const auto media = session.addSong(song, 44100), copy = session.addSong(song, 44100);
    const auto job = session.ask(media), other = session.ask(copy);
    CHECK(session.ask(media) == job);
    CHECK(session.ask(copy) == other);
    CHECK(job != other);
    session.waitUntil("the separation is halfway", [&] { return session.separator->halfway.load(); });
    CHECK(session.ask(media) == job);

    // Imports, analyses and the songs about to play at another speed cannot wait for minutes.
    std::vector<Id> others;
    for (const auto &[background, urgent] : {std::pair{false, false}, std::pair{true, false}, std::pair{true, true}})
    {
        JobDefinition definition;
        definition.background = definition.automatic = background;
        definition.urgent = urgent;
        definition.run = [](JobContext &) -> JobOutcome { return JobSuccess{SelfTestResult{1}, {}, {}}; };
        others.push_back(std::get<Id>(session.jobs->start(std::move(definition))));
    }
    for (const auto &id : others)
        CHECK(session.waitEnd(id).state == JobState::Done);
    CHECK(session.history[job].back().state == JobState::Running);
    CHECK(session.history[other].back().state == JobState::Queued);

    session.separator->pauseHalfway = false;
    CHECK(session.waitEnd(job).state == JobState::Done);
    CHECK(session.waitEnd(other).state == JobState::Done);
    CHECK(session.separator->runs == 1);
    REQUIRE(session.stems->find(copy));
    CHECK(session.stems->find(copy)->files == session.stems->find(media)->files);
}

TEST_CASE("A song that is ready does not wait for another one, unless its files are gone", "[stems]")
{
    const ScopedTempDir temp("stems_ahead");
    const auto separator = std::make_shared<FakeSeparator>();
    const auto song = makeSong(44100, 2, 44100, 440);
    std::optional<Session> session;
    session.emplace(temp.path() / "project", separator);
    session->separate(session->addSong(song, 44100));
    // Also when the project was closed since then, and only the disk knows.
    session.emplace(temp.path() / "project", separator);
    const auto media = session->addSong(song, 44100);
    separator->halfway = false;
    separator->pauseHalfway = true;
    const auto other = session->ask(session->addSong(makeSong(44100, 2, 44100, 550), 44100));
    session->waitUntil("the separation is halfway", [&] { return separator->halfway.load(); });

    session->separate(media);
    CHECK(separator->runs == 2);
    CHECK(session->history[other].back().state == JobState::Running);

    // It is the same job for whoever asked, and it goes to the end of the line.
    fs::remove(session->stems->find(media)->files[1]);
    const auto again = session->ask(media);
    CHECK(session->ask(media) == again);
    session->waitUntil("the files are missed", [&] {
        const auto &events = session->history[again];
        return events.size() > 1 && events[events.size() - 2].state == JobState::Running &&
               events.back().state == JobState::Queued;
    });
    CHECK(session->ask(media) == again);
    CHECK(separator->runs == 2);

    separator->pauseHalfway = false;
    CHECK(session->waitEnd(again).state == JobState::Done);
    CHECK(session->history[other].back().state == JobState::Done);
    CHECK(separator->runs == 3);
    CHECK(std::ranges::count_if(session->history[again], &JobStatus::finished) == 1);
    checkStems(*session->stems->find(media), song, 44100, 2, separator->volumes, sameRateTolerance);
}

TEST_CASE("Cancelling a separation that waits does not touch the one that runs", "[stems]")
{
    const ScopedTempDir temp("stems_queue");
    Session session(temp.path() / "project");
    session.separator->pauseHalfway = true;
    const auto song = makeSong(44100, 2, 44100, 440);
    const auto media = session.addSong(song, 44100), other = session.addSong(makeSong(44100, 2, 44100, 550), 44100);
    const auto running = session.ask(media), waiting = session.ask(other);
    session.waitUntil("the separation is halfway", [&] { return session.separator->halfway.load(); });

    CHECK(session.jobs->cancel(waiting));
    CHECK(session.waitEnd(waiting).state == JobState::Cancelled);
    CHECK(session.history[running].back().state == JobState::Running);
    CHECK(session.history[running].back().cancellable);

    session.separator->pauseHalfway = false;
    CHECK(session.waitEnd(running).state == JobState::Done);
    CHECK(session.separator->runs == 1);
    CHECK_FALSE(session.stems->find(other));
    checkStems(*session.stems->find(media), song, 44100, 2, session.separator->volumes, sameRateTolerance);
}

TEST_CASE("Stems that are ready again were used after all that was used while they were being checked", "[stems]")
{
    const ScopedTempDir temp("stems_last_use");
    const auto wav = temp.path() / "song.wav", other = temp.path() / "other";
    writePcmWavFile(wav, 44100, 2, makeSong(44100, 2, 44100, 300), true);
    std::ofstream(other) << "other";
    const auto separator = std::make_shared<FakeSeparator>();
    StemCacheOptions options{wav, temp.path() / "stems", separator, noLimit, {}, {}};
    REQUIRE(prepareStems(options).stems);

    // The same as in the cache of stretched songs. Here the manifest keeps the last use, and checking reads it too.
    options.isCancelled = [&] {
        detail::markFileUsed(other);
        return false;
    };
    const auto playing = prepareStems(options);
    REQUIRE(playing.reused);
    const auto manifest = playing.stems->files[0].parent_path() / "manifest.json";
    CHECK(detail::inspectFileUse(manifest)->lastUse > detail::inspectFileUse(other)->lastUse);
}

TEST_CASE("The songs used the longest ago leave when the cache is full, except those in use", "[stems]")
{
    const ScopedTempDir temp("stems_limit");
    const auto cache = temp.path() / "stems";
    const auto separator = std::make_shared<FakeSeparator>();
    const auto prepare = [&](int hz, std::uint64_t limit) {
        const auto wav = temp.path() / (std::to_string(hz) + ".wav");
        writePcmWavFile(wav, 44100, 2, makeSong(44100, 2, 44100, hz), true);
        auto result = prepareStems({wav, cache, separator, limit, {}, {}});
        INFO((result.error ? result.error->message : ""));
        REQUIRE(result.stems);
        return result;
    };
    const auto has = [](const fs::path &stem) { return fs::exists(stem); };

    const auto a = prepare(300, noLimit).stems->files[0], b = prepare(400, noLimit).stems->files[0];
    // Two songs fit, and a third one does not. Asking for the first one again makes the second one the oldest.
    const auto limit = prepare(300, noLimit).cacheBytes * 5 / 4;
    auto third = prepare(500, limit);
    const auto c = third.stems->files[0];
    CHECK(third.cacheBytes <= limit);
    CHECK(has(a));
    CHECK_FALSE(has(b));
    CHECK(has(c));

    const auto playing = prepare(300, limit);
    third = {};
    const auto d = prepare(600, limit).stems->files[0];
    CHECK(has(a)); // Used before the other one, but someone is playing it.
    CHECK_FALSE(has(c));
    CHECK(has(d));

    // What is in use stays even when it does not fit, and the new song is ready all the same.
    const auto last = prepare(700, 1);
    CHECK(has(a));
    CHECK_FALSE(has(d));
    CHECK(has(last.stems->files[0]));
    CHECK(last.cacheBytes > 1);
    CHECK(separator->runs == 5);
}

TEST_CASE("When the disk is almost full, only the songs that have to leave do, the oldest first", "[stems]")
{
    const ScopedTempDir temp("stems_disk");
    const auto cache = temp.path() / "stems";
    const auto separator = std::make_shared<FakeSeparator>();
    const auto wav = [&](int hz) { return temp.path() / "media" / (std::to_string(hz) + ".wav"); };
    fs::create_directories(temp.path() / "media");
    for (const int hz : {300, 400, 500, 600})
        writePcmWavFile(wav(hz), 44100, 2, makeSong(44100, 2, 44100, hz), true);
    // Not made by the cache.
    fs::create_directories(cache / "mine");
    std::ofstream(cache / "mine" / "vocals.flac") << "mine";
    std::ofstream(cache / "notes.txt") << "mine";

    const auto cacheSize = [&] {
        std::uint64_t size = 0;
        // Without opening them, because reading a file may count as using it.
        for (const auto &entry : fs::recursive_directory_iterator(cache))
            size += entry.is_regular_file() ? entry.file_size() : 0;
        return size;
    };
    std::uint64_t diskSize = noLimit; // Of a disk that has nothing else in it.
    std::vector<WaitingStems> waiting;
    const auto prepare = [&](int hz, std::uint64_t limit = noLimit) {
        detail::StemCacheHooks hooks;
        hooks.freeBytes = [&] { return diskSize - std::min(diskSize, cacheSize()); };
        return detail::prepareStemsWithHooks({wav(hz), cache, separator, limit, {}, {}, [&] { return waiting; }},
                                             hooks);
    };
    const auto folderOf = [&](int hz) { return cache / referenceSha256(wav(hz)); };
    const auto sizeOf = [&](int hz) {
        std::uint64_t size = 0;
        for (const auto &file : fs::directory_iterator(folderOf(hz)))
            size += file.file_size();
        return size;
    };

    auto playing = prepare(300);
    REQUIRE(playing.stems);
    REQUIRE(prepare(400).stems);
    REQUIRE(prepare(500).stems);
    const auto before = filesIn(temp.path());
    // That read them all. From the oldest to the newest:
    for (const int hz : {300, 400, 500})
    {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        detail::markFileUsed(folderOf(hz) / "manifest.json");
    }
    // The song and four stems of one second, in 32-bit stereo.
    constexpr std::uint64_t needed = 5 * 44100 * 2 * sizeof(float);
    const auto lack = [&](std::uint64_t bytes) { diskSize = cacheSize() + needed - bytes; };
    const auto changesNothing = [&] {
        const int runs = separator->runs;
        const auto result = prepare(600);
        REQUIRE(result.error);
        CHECK(result.error->code == StemErrorCode::WriteFailed);
        CHECK(separator->runs == runs);
        CHECK((filesIn(temp.path()) == before));
    };

    SECTION("One is enough")
    {
        lack(1);
        CHECK(prepare(600).stems);
        CHECK(fs::exists(folderOf(300))); // The oldest, but someone is playing it.
        CHECK_FALSE(fs::exists(folderOf(400)));
        CHECK(fs::exists(folderOf(500)));
    }
    SECTION("It takes all that are not in use")
    {
        lack(sizeOf(400) + sizeOf(500));
        CHECK(prepare(600).stems);
        CHECK(fs::exists(folderOf(300)));
        CHECK_FALSE(fs::exists(folderOf(400)));
        CHECK_FALSE(fs::exists(folderOf(500)));
    }
    SECTION("A song that waits for its turn stays, also when the cache is over its limit")
    {
        waiting = {{wav(400)}, {temp.path() / "gone.wav"}};
        lack(1);
        CHECK(prepare(600, 1).stems);
        CHECK(fs::exists(folderOf(400)));
        CHECK_FALSE(fs::exists(folderOf(500)));
    }
    SECTION("Not even all of them are enough")
    {
        lack(sizeOf(400) + sizeOf(500) + 1);
        changesNothing();
    }
    SECTION("It would take the one that waits")
    {
        waiting = {{wav(400)}};
        lack(sizeOf(500) + 1);
        changesNothing();
    }
#ifdef _WIN32
    SECTION("Another program has one of them open, which on Windows keeps it there")
    {
        const std::ifstream open(folderOf(500) / "bass.flac", std::ios::binary);
        REQUIRE(open);
        lack(sizeOf(400) + 1);
        changesNothing();
    }
#endif
    for (const char *file : {"stems/notes.txt", "stems/mine/vocals.flac", "media/400.wav", "media/500.wav"})
        CHECK((filesIn(temp.path())[file] == before.at(file)));
}

TEST_CASE("Making room keeps the stems of a song asked for while the songs that wait are read", "[stems]")
{
    const ScopedTempDir temp("stems_race");
    const auto cache = temp.path() / "stems";
    const auto separator = std::make_shared<FakeSeparator>();
    const auto wav = [&](int hz) { return temp.path() / (std::to_string(hz) + ".wav"); };
    const auto folderOf = [&](int hz) { return cache / referenceSha256(wav(hz)); };
    for (const int hz : {300, 400, 500, 600})
        writePcmWavFile(wav(hz), 44100, 2, makeSong(44100, 2, 44100, hz), true);
    for (const int hz : {300, 400, 500})
        REQUIRE(prepareStems({wav(hz), cache, separator, noLimit, {}, {}}).stems);

    // 500 waits from the start, so it is read before anything leaves. Someone asks for 300 in the middle of that. The
    // order is always the same, because reading asks whether to stop.
    std::vector<WaitingStems> waiting{{wav(500)}};
    bool listed = false, locked = false;
    detail::StemCacheHooks hooks;
    StemCacheOptions options{wav(600), cache, separator, noLimit, {}, {}};
    options.waitingSongs = [&] {
        listed = true;
        return waiting;
    };
    options.isCancelled = [&] {
        if (listed && waiting.size() == 1)
        {
            waiting.push_back({wav(300)});
            // Reading takes long, so nobody else may have to wait for it.
            std::thread([&] {
                const std::unique_lock lock(detail::pins().mutex, std::try_to_lock);
                locked = !lock.owns_lock();
            }).join();
        }
        return false;
    };
    SECTION("The cache is over its limit")
    {
        options.maxCacheBytes = 1;
    }
    SECTION("The disk is full")
    {
        // Room for the work only after 400 left. 300 was made first, so it would be the first to leave.
        hooks.freeBytes = [&] { return fs::exists(folderOf(400)) ? 5 * 44100 * 2 * sizeof(float) - 1 : noLimit; };
    }
    const auto result = detail::prepareStemsWithHooks(options, hooks);
    INFO((result.error ? result.error->message : ""));
    CHECK(result.stems);
    CHECK(waiting.size() == 2);
    CHECK_FALSE(locked);
    CHECK(fs::exists(folderOf(300)));
    CHECK(fs::exists(folderOf(500)));
    CHECK_FALSE(fs::exists(folderOf(400))); // Nobody asked for it, so it still makes room.
}

TEST_CASE("Making room does not take the stems of a song that the open project already asked for", "[stems]")
{
    const ScopedTempDir temp("stems_waiting");
    const auto separator = std::make_shared<FakeSeparator>();
    const auto wanted = makeSong(44100, 2, 44100, 300), unused = makeSong(44100, 2, 44100, 400);
    fs::path wantedFolder, unusedFolder;
    {
        Session earlier(temp.path() / "project", separator);
        wantedFolder = earlier.separate(earlier.addSong(wanted, 44100))->files[0].parent_path();
        unusedFolder = earlier.separate(earlier.addSong(unused, 44100))->files[0].parent_path();
    }
    Session session(temp.path() / "project", separator);
    std::atomic_bool full = false;
    session.hooks.freeBytes = [&] {
        return full && fs::exists(unusedFolder) ? 5 * 44100 * 2 * sizeof(float) - 1 : noLimit;
    };
    // The first one holds the queue until the others are in it.
    separator->halfway = false;
    separator->pauseHalfway = true;
    const auto first = session.ask(session.addSong(makeSong(44100, 2, 44100, 500), 44100));
    session.waitUntil("the separation is halfway", [&] { return separator->halfway.load(); });
    full = true;
    const auto second = session.ask(session.addSong(makeSong(44100, 2, 44100, 600), 44100));
    const auto third = session.ask(session.addSong(wanted, 44100));
    separator->pauseHalfway = false;
    CHECK(session.waitEnd(first).state == JobState::Done);
    CHECK(session.waitEnd(second).state == JobState::Done);
    CHECK_FALSE(fs::exists(unusedFolder));
    CHECK(session.waitEnd(third).state == JobState::Done);
    CHECK(fs::exists(wantedFolder));
    CHECK(separator->runs == 4); // Two earlier and two now.
}

TEST_CASE("A full cache keeps the stems of a song that waits to be looked up, whoever ends first", "[stems]")
{
    const ScopedTempDir temp("stems_lookup");
    const auto separator = std::make_shared<FakeSeparator>();
    const auto wanted = makeSong(44100, 2, 44100, 300), unused = makeSong(44100, 2, 44100, 400),
               ready = makeSong(44100, 2, 44100, 700);
    fs::path wantedFolder, unusedFolder;
    {
        Session earlier(temp.path() / "project", separator);
        wantedFolder = earlier.separate(earlier.addSong(wanted, 44100))->files[0].parent_path();
        unusedFolder = earlier.separate(earlier.addSong(unused, 44100))->files[0].parent_path();
        earlier.separate(earlier.addSong(ready, 44100));
    }
    // Nothing fits, so only what is needed stays.
    Session session(temp.path() / "project", separator, 1);
    separator->halfway = false;
    separator->pauseHalfway = true;
    const auto running = session.ask(session.addSong(makeSong(44100, 2, 44100, 500), 44100));
    session.waitUntil("the separation is halfway", [&] { return separator->halfway.load(); });
    // Holds the queue where the songs are looked up, so no song is safe only because someone is reading it.
    const auto held = std::make_shared<std::atomic_bool>(true);
    JobDefinition holder;
    holder.background = true;
    holder.run = [held](JobContext &context) -> JobOutcome {
        while (*held && !context.cancelRequested())
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        return JobSuccess{SelfTestResult{1}, {}, {}};
    };
    REQUIRE(std::holds_alternative<Id>(session.jobs->start(std::move(holder))));

    SECTION("A separation")
    {
        const auto waiting = session.ask(session.addSong(wanted, 44100));
        separator->pauseHalfway = false;
        REQUIRE(session.waitEnd(running).state == JobState::Done);
        CHECK(session.history[waiting].back().state == JobState::Queued);
        CHECK_FALSE(fs::exists(unusedFolder));
        REQUIRE(fs::exists(wantedFolder));
        *held = false;
        CHECK(session.waitEnd(waiting).state == JobState::Done);
    }
    SECTION("The look-up of another song")
    {
        // One thread looks them up in this order, so the second one still waits when the first one makes room.
        const auto first = session.ask(session.addSong(ready, 44100));
        const auto waiting = session.ask(session.addSong(wanted, 44100));
        *held = false;
        REQUIRE(session.waitEnd(first).state == JobState::Done);
        CHECK_FALSE(fs::exists(unusedFolder));
        REQUIRE(fs::exists(wantedFolder));
        CHECK(session.waitEnd(waiting).state == JobState::Done);
        CHECK(session.history[running].back().state == JobState::Running);
    }
    CHECK(separator->runs == 4); // Three earlier and one now.
}

// Parts of a song (#537). A mashup plays about 24 s of each one, and separating them whole takes minutes.
TEST_CASE("Only the part that was asked for is separated, and it lines up with the song", "[stems]")
{
    const ScopedTempDir temp("stems_part");
    Session session(temp.path() / "project");
    // Too loud for 16 bits, so the volume that each part was turned down by also counts.
    session.separator->volumes = {2.5f, 0.3f, -1.6f, -0.2f};
    struct Case
    {
        int rate, channels;
        double tolerance;
    };
    const auto [rate, channels, tolerance] =
        GENERATE(Case{48000, 2, 2.5 / 0.4 * otherRateTolerance}, Case{44100, 1, 2.3 * sameRateTolerance});
    const std::int64_t frames = 10 * rate + 17;
    const auto song = makeSong(rate, channels, frames, 440);
    const auto media = session.addSong(song, rate, channels);
    // The one in the middle starts and ends in the middle of the sound, and between two samples of the model.
    for (const auto &asked :
         {SampleRange{3 * rate + 4321, 6 * rate + 1234}, SampleRange{0, rate}, SampleRange{8 * rate + 5, frames}})
    {
        CAPTURE(rate, asked.startSample, asked.endSample);
        session.separator->askedFrames = 0;
        const auto stems = session.separate(media, asked);
        // Up to half a second more on each side, for the filters that change the rate.
        CHECK(session.separator->askedFrames <= asked.length() * 44100 / rate + 44100);
        REQUIRE(stems->part);
        CHECK(stems->part->contains(asked));
        CHECK(stems->gainDb < 0);
        checkStems(*stems, song, rate, channels, session.separator->volumes, tolerance);
    }
    const auto whole = session.separate(media);
    CHECK_FALSE(whole->part);
    checkStems(*whole, song, rate, channels, session.separator->volumes, tolerance);
}

// The loudest sample of all that is separated together says how much the cache turns it down. It is often outside the
// part, so nobody may compare the voice with its song before it gets that volume back (#536).
TEST_CASE("The voice is as loud in a part as in the whole song, however much the cache turned each one down", "[stems]")
{
    const ScopedTempDir temp("stems_vocals");
    const int rate = GENERATE(44100, 48000);
    CAPTURE(rate);
    Session session(temp.path() / "project");
    session.separator->volumes = {4, 0.3f, -2.9f, -0.4f};
    auto song = makeSong(rate, 2, 8 * rate, 440);
    // All but the first second is four times quieter.
    std::for_each(song.begin() + 2 * rate, song.end(), [](float &sample) { sample /= 4; });
    std::vector<float> mono;
    for (std::size_t i = 0; i < song.size(); i += 2)
        mono.push_back((song[i] + song[i + 1]) / 2);
    const auto ofSong = analyzeKeyEnergy(mono, rate).energy;

    const auto media = session.addSong(song, rate);
    // It has the windows from 3.5 s to 6 s.
    const auto part = session.separate(media, SampleRange{3 * rate + 100, 6 * rate + 100}),
               whole = session.separate(media);
    REQUIRE(part->part);
    CHECK(part->gainDb == 0);
    REQUIRE(whole->gainDb < -5); // The voice reaches 4 * 0.5.
    REQUIRE(whole->vocals.size() == 16);
    REQUIRE(part->vocals.size() == 5);
    const auto compare = [&](const std::vector<EnergyPoint> &vocals, std::size_t first) {
        for (std::size_t i = 0; i < vocals.size(); ++i)
        {
            CAPTURE(i, vocals[i].rmsDbfs);
            CHECK(vocals[i].startSample == ofSong[first + i].startSample);
            // The voice is the song, four times louder.
            CHECK(std::abs(vocals[i].rmsDbfs - ofSong[first + i].rmsDbfs - 20 * std::log10(4)) < 0.02);
        }
    };
    compare(whole->vocals, 0);
    compare(part->vocals, 7);
    // Nothing of the measure stays.
    CHECK(filesIn(session.folder / "cache" / "mashup").empty());
}

TEST_CASE("Each part of a song is kept by itself, and none of them is taken for the whole song", "[stems]")
{
    const ScopedTempDir temp("stems_parts");
    constexpr int rate = 44100;
    const auto song = makeSong(rate, 2, 10 * rate, 440);
    const auto separator = std::make_shared<FakeSeparator>();
    // Each time in a project that was just opened, where nobody holds what the cache has. Returns how many separations
    // there were until then.
    const auto separate = [&](std::optional<SampleRange> asked) {
        Session session(temp.path() / "project", separator);
        const auto stems = session.separate(session.addSong(song, rate), asked);
        CHECK(stems->part.value_or(SampleRange{0, 10 * rate}).contains(asked.value_or(SampleRange{0, 10 * rate})));
        checkStems(*stems, song, rate, 2, separator->volumes, sameRateTolerance);
        return separator->runs.load();
    };
    constexpr SampleRange early{rate, 4 * rate}, late{3 * rate, 6 * rate};
    CHECK(separate(early) == 1);
    CHECK(separate(late) == 2); // It has one second of the other.
    CHECK(separate(early) == 2);
    CHECK(separate(late) == 2);
    CHECK(separate(SampleRange{2 * rate, 3 * rate}) == 2); // Inside the first one.
    CHECK(separate({}) == 3);
    // From here on, the whole song serves everyone.
    CHECK(separate(SampleRange{5 * rate, 8 * rate}) == 3);
    CHECK(separate({}) == 3);
}

TEST_CASE("A full cache lets go of one part of a song and keeps another", "[stems]")
{
    const ScopedTempDir temp("stems_parts_limit");
    constexpr int rate = 44100;
    const auto separator = std::make_shared<FakeSeparator>();
    const auto song = makeSong(rate, 2, 10 * rate, 440), other = makeSong(rate, 2, rate, 300);
    constexpr SampleRange older{rate, 3 * rate}, newer{5 * rate, 7 * rate};
    const auto prepare = [&](const SampleRange &part) {
        Session session(temp.path() / "project", separator);
        const auto folder = session.separate(session.addSong(song, rate), part)->files[0].parent_path();
        // So that no clock takes the next one for as old as this one.
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
        return folder;
    };
    const auto olderFolder = prepare(older), newerFolder = prepare(newer);
    REQUIRE(olderFolder != newerFolder);
    REQUIRE(fs::exists(olderFolder));

    SECTION("The one used the longest ago leaves")
    {
        std::uint64_t both = 0;
        for (const auto &folder : {olderFolder, newerFolder})
            for (const auto &file : fs::directory_iterator(folder))
                both += file.file_size();
        Session session(temp.path() / "project", separator, both);
        session.separate(session.addSong(other, rate));
        CHECK_FALSE(fs::exists(olderFolder));
        CHECK(fs::exists(newerFolder));
    }
    SECTION("The one that someone asked for stays, and it alone")
    {
        // Nothing fits, so only what is needed stays.
        Session session(temp.path() / "project", separator, 1);
        separator->halfway = false;
        separator->pauseHalfway = true;
        const auto running = session.ask(session.addSong(other, rate));
        session.waitUntil("the separation is halfway", [&] { return separator->halfway.load(); });
        const auto asked = session.ask(session.addSong(song, rate), older);
        separator->pauseHalfway = false;
        CHECK(session.waitEnd(running).state == JobState::Done);
        CHECK(session.waitEnd(asked).state == JobState::Done);
        CHECK(fs::exists(olderFolder));
        CHECK_FALSE(fs::exists(newerFolder));
        CHECK(separator->runs == 3);
    }
}

TEST_CASE("A part stops at the ends of the song, and one that has all of it is the whole song", "[stems]")
{
    const ScopedTempDir temp("stems_ends");
    constexpr int rate = 44100;
    constexpr std::int64_t frames = 3 * rate;
    Session session(temp.path() / "project");
    const auto song = makeSong(rate, 2, frames, 440);
    const auto media = session.addSong(song, rate);
    // Whoever wants some more on each side does not have to know where the song ends.
    for (const auto &[asked, kept] : {std::pair{SampleRange{-rate, rate}, SampleRange{0, rate}},
                                      std::pair{SampleRange{2 * rate, 4 * rate}, SampleRange{2 * rate, frames}}})
    {
        const auto stems = session.separate(media, asked);
        CHECK(stems->part == kept);
        checkStems(*stems, song, rate, 2, session.separator->volumes, sameRateTolerance);
    }
    CHECK_FALSE(session.stems->find(media));
    const auto whole = session.separate(media, SampleRange{-1, frames + 1});
    CHECK_FALSE(whole->part);
    CHECK(whole->files[0].parent_path() == session.cache() / referenceSha256(session.wav(media)));
    CHECK(session.stems->find(media) == whole);

    CHECK(session.separator->runs == 3);
    for (const auto &nothing : {SampleRange{frames, 4 * rate}, SampleRange{-rate, 0}, SampleRange{rate, rate}})
    {
        StemCacheOptions options{session.wav(media), session.cache(), session.separator, noLimit, {}, {}};
        options.part = nothing;
        const auto result = prepareStems(options);
        REQUIRE(result.error);
        CHECK(result.error->code == StemErrorCode::InvalidArgument);
    }
    CHECK(session.separator->runs == 3);
}

TEST_CASE("Whatever stops the separation of a part leaves nothing behind, and asking again gives it", "[stems]")
{
    const ScopedTempDir temp("stems_part_stop");
    constexpr int rate = 48000; // So that there are conversions too.
    constexpr SampleRange part{rate, 3 * rate};
    const auto separator = std::make_shared<FakeSeparator>();
    std::optional<Session> session;
    session.emplace(temp.path() / "project", separator);
    const auto song = makeSong(rate, 2, 5 * rate, 440);
    auto media = session->addSong(song);
    // Another part of the same song, which has nothing to do with it.
    session->separate(media, SampleRange{4 * rate, 5 * rate});
    const auto cache = session->cache();
    const auto ready = filesIn(cache);
    separator->halfway = false;
    const auto startAndWaitHalfway = [&] {
        separator->pauseHalfway = true;
        const auto job = session->ask(media, part);
        session->waitUntil("the separation is halfway", [&] { return separator->halfway.load(); });
        return job;
    };

    SECTION("Someone cancels")
    {
        const auto job = startAndWaitHalfway();
        CHECK(session->jobs->cancel(job));
        CHECK(session->waitEnd(job).state == JobState::Cancelled);
    }
    SECTION("The app closes")
    {
        startAndWaitHalfway();
        session.reset();
    }
    SECTION("The separator gives up")
    {
        separator->failHalfway = true;
        CHECK(session->waitEnd(session->ask(media, part)).state == JobState::Failed);
        separator->failHalfway = false;
    }
    SECTION("The disk gets full while the stems are saved")
    {
        // The song at the two rates and some of the stems.
        session->hooks.failWriteAfterBytes = 5 * 2 * 2 * sizeof(float) * rate;
        CHECK(session->waitEnd(session->ask(media, part)).state == JobState::Failed);
        session->hooks = {};
    }
    CHECK((filesIn(cache) == ready));
    // And what is left when the app dies goes away with the next one, as for a whole song.
    fs::create_directories(cache / leftover / "work");
    std::ofstream(cache / leftover / "work" / "vocals.wav") << "half";
    separator->pauseHalfway = false;
    if (!session)
    {
        session.emplace(temp.path() / "project", separator);
        media = session->addSong(song);
    }
    checkStems(*session->separate(media, part), song, rate, 2, separator->volumes, otherRateTolerance);
    CHECK(filesIn(cache).size() == ready.size() + 6); // Its folder and five files.
}

TEST_CASE("The whole song and each part of it have a job of their own", "[stems]")
{
    const ScopedTempDir temp("stems_part_jobs");
    constexpr int rate = 44100;
    constexpr SampleRange part{rate, 3 * rate}, other{4 * rate, 5 * rate};
    Session session(temp.path() / "project");
    session.separator->pauseHalfway = true;
    const auto media = session.addSong(makeSong(rate, 2, 5 * rate, 440), rate);
    const auto first = session.ask(media, part);
    session.waitUntil("the separation is halfway", [&] { return session.separator->halfway.load(); });
    const auto whole = session.ask(media), second = session.ask(media, other);
    CHECK(std::set{first, whole, second}.size() == 3);
    CHECK(session.ask(media, part) == first);
    CHECK(session.ask(media) == whole);
    CHECK(session.ask(media, SampleRange{4 * rate, 6 * rate}) == second); // Past the end there is nothing.

    CHECK(session.jobs->cancel(first));
    CHECK(session.waitEnd(first).state == JobState::Cancelled);
    CHECK_FALSE(session.stems->find({media, part}));
    session.separator->pauseHalfway = false;
    CHECK(session.waitEnd(whole).state == JobState::Done);
    CHECK(session.waitEnd(second).state == JobState::Done);
    // The whole song came first, and served the part that waited.
    CHECK(session.separator->runs == 2);
    const auto stems = session.stems->find(media);
    REQUIRE(stems);
    CHECK_FALSE(stems->part);
    // Without another job, also for the one that was cancelled.
    for (const auto &wanted : {part, other})
    {
        REQUIRE(session.stems->find({media, wanted}));
        CHECK(session.stems->find({media, wanted})->files == stems->files);
    }
}

TEST_CASE("A part in the folder of the whole song is not taken for it, and leaves when the whole song is ready",
          "[stems]")
{
    const ScopedTempDir temp("stems_part_folder");
    constexpr int rate = 44100;
    const auto wav = temp.path() / "song.wav", cache = temp.path() / "stems";
    const auto song = makeSong(rate, 2, 3 * rate, 440);
    writePcmWavFile(wav, rate, 2, song, true);
    const auto separator = std::make_shared<FakeSeparator>();
    const auto prepare = [&](std::optional<SampleRange> part) {
        StemCacheOptions options{wav, cache, separator, noLimit, {}, {}};
        options.part = part;
        const auto result = prepareStems(options);
        INFO((result.error ? result.error->message : ""));
        REQUIRE(result.stems);
        checkStems(*result.stems, song, rate, 2, separator->volumes, sameRateTolerance);
        return result;
    };
    const auto name = referenceSha256(wav);
    // Someone gives it another name, with a copy of the folder for example.
    fs::rename(prepare(SampleRange{0, rate}).stems->files[0].parent_path(), cache / name);
    prepare(SampleRange{rate, 2 * rate});
    auto inUse = prepare(SampleRange{2 * rate, 3 * rate});
    CHECK(separator->runs == 3);

    const auto whole = prepare({});
    CHECK(separator->runs == 4);
    CHECK_FALSE(whole.stems->part);
    std::set<std::string> folders;
    for (const auto &entry : fs::directory_iterator(cache))
        folders.insert(entry.path().filename().string());
    CHECK(folders == std::set{name, inUse.stems->files[0].parent_path().filename().string()});
}

// The whole song takes minutes to separate, so only whoever asks for all of it may put another one in its place.
TEST_CASE("A part that gets ready never takes the whole song out, even when it cannot use it", "[stems]")
{
    const ScopedTempDir temp("stems_part_whole");
    constexpr int rate = 44100;
    constexpr SampleRange part{rate, 2 * rate};
    const auto wav = temp.path() / "song.wav", cache = temp.path() / "stems";
    const auto song = makeSong(rate, 2, 3 * rate, 440);
    writePcmWavFile(wav, rate, 2, song, true);
    const auto separator = std::make_shared<FakeSeparator>();
    // Runs once, after the last look at the cache and before the part that was separated goes there.
    std::function<void()> meanwhile;
    const auto watch = [&] {
        if (meanwhile)
            for (const auto &entry : fs::directory_iterator(cache))
                if (detail::isTemporaryName(entry.path().filename().string()) &&
                    fs::exists(entry.path() / "manifest.json") && !fs::exists(entry.path() / "work"))
                {
                    std::exchange(meanwhile, nullptr)();
                    break;
                }
        return false;
    };
    // Whether it was already there.
    const auto prepare = [&](std::optional<SampleRange> asked) {
        StemCacheOptions options{wav, cache, separator, noLimit, {}, watch};
        options.part = asked;
        const auto result = prepareStems(options);
        INFO((result.error ? result.error->message : ""));
        REQUIRE(result.stems);
        CHECK(result.stems->part == asked);
        checkStems(*result.stems, song, rate, 2, separator->volumes, sameRateTolerance);
        return result.reused;
    };
    prepare({});
    const auto whole = cache / referenceSha256(wav);
    const auto good = filesIn(whole);

    SECTION("Another program holds it for a moment")
    {
        const auto held = temp.path() / "held.json";
        fs::rename(whole / "manifest.json", held);
        meanwhile = [&] { fs::rename(held, whole / "manifest.json"); };
        CHECK_FALSE(prepare(part));
        CHECK_FALSE(meanwhile);
        CHECK((filesIn(whole) == good));
        CHECK(prepare({}));
    }
    SECTION("It is from another version of the model")
    {
        separator->version = "2";
        CHECK_FALSE(prepare(part));
        CHECK((filesIn(whole) == good));
        separator->version = "1";
        CHECK(prepare({}));
    }
    SECTION("It is damaged, and someone makes it again meanwhile")
    {
        fs::resize_file(whole / "vocals.flac", 1000);
        meanwhile = [&] { CHECK_FALSE(prepare({})); };
        CHECK_FALSE(prepare(part));
        CHECK_FALSE(meanwhile);
        CHECK((filesIn(whole) == good));
        CHECK(prepare({}));
    }
    SECTION("It is damaged")
    {
        fs::resize_file(whole / "vocals.flac", 1000);
        const auto damaged = filesIn(whole);
        CHECK_FALSE(prepare(part));
        CHECK(prepare(part));
        CHECK((filesIn(whole) == damaged));
        // Now it does have something to put in its place, which also has all of the part.
        CHECK_FALSE(prepare({}));
        CHECK((filesIn(whole) == good));
        CHECK(filesIn(cache).size() == good.size() + 1);
    }
}

// The person may keep files in stems/, where the app keeps its own.
TEST_CASE("The cache only deletes what it certainly made", "[stems]")
{
    const ScopedTempDir temp("stems_mine");
    constexpr int rate = 44100;
    const auto wav = temp.path() / "song.wav", other = temp.path() / "other.wav", cache = temp.path() / "stems";
    writePcmWavFile(wav, rate, 2, makeSong(rate, 2, 3 * rate, 440), true);
    writePcmWavFile(other, rate, 2, makeSong(rate, 2, rate, 300), true);
    const auto name = referenceSha256(wav);
    const auto keep = [&](const fs::path &file) {
        fs::create_directories(file.parent_path());
        std::ofstream(file) << "mine";
    };
    // Names that the cache never gives.
    for (const char *numbers : {"-2026-12", "-2026", "-5-5", "-0100-0200", "-1", "-02", "-100-200-1", "-100-200-300-2",
                                "-1-1234567890123456789", "-100-200-draft"})
        keep(cache / (name + numbers) / "vocals.flac");
    // Names that it gives, with something that it never writes.
    for (const char *numbers : {"", "-2", "-100-200", "-100-200-2"})
        keep(cache / (name + numbers) / "take.wav");
    keep(cache / (name + "-300-400") / "vocals.flac" / "take.wav");

    const auto separator = std::make_shared<FakeSeparator>();
    detail::StemCacheHooks hooks;
    const auto prepare = [&](const fs::path &source, std::optional<SampleRange> part = {},
                             std::uint64_t limit = noLimit) {
        StemCacheOptions options{source, cache, separator, limit, {}, {}};
        options.part = part;
        return detail::prepareStemsWithHooks(options, hooks);
    };
    auto mine = filesIn(cache);

    SECTION("A part of the song gets ready")
    {
        CHECK(prepare(wav, SampleRange{0, 2 * rate}).stems);
    }
    SECTION("The whole song gets ready")
    {
        CHECK(prepare(wav).stems);
    }
    SECTION("The cache is over its limit")
    {
        // What the person keeps does not count either, or it would push the songs out.
        const auto alone = prepare(other).cacheBytes;
        CHECK(alone == prepareStems({other, temp.path() / "empty", separator, noLimit, {}, {}}).cacheBytes);
        CHECK(prepare(wav, SampleRange{0, 2 * rate}, 1).stems);
        CHECK_FALSE(fs::exists(cache / referenceSha256(other)));
    }
    SECTION("The disk is full")
    {
        // For one byte.
        hooks.freeBytes = [] { return 5 * rate * 2 * sizeof(float) - 1; };
        const auto result = prepare(other);
        REQUIRE(result.error);
        CHECK(result.error->code == StemErrorCode::WriteFailed);
    }
    SECTION("It is beside stems that are ready, which still serve")
    {
        const auto folder = prepare(wav).stems->files[0].parent_path();
        keep(folder / "take.wav");
        mine = filesIn(cache);
        CHECK(prepare(wav).reused);
        separator->version = "2";
        CHECK_FALSE(prepare(wav).reused);
    }
    const auto now = filesIn(cache);
    for (const auto &[path, content] : mine)
    {
        INFO(path);
        CHECK((now.contains(path) && now.at(path) == content));
    }
}

TEST_CASE("A part needs less room in the disk than the whole song", "[stems]")
{
    const ScopedTempDir temp("stems_part_room");
    constexpr int rate = 44100;
    const auto wav = temp.path() / "song.wav";
    writePcmWavFile(wav, rate, 2, makeSong(rate, 2, 10 * rate, 440), true);
    const auto separator = std::make_shared<FakeSeparator>();
    constexpr std::uint64_t second = rate * 2 * sizeof(float);
    const auto fits = [&](std::optional<SampleRange> part, std::uint64_t room) {
        StemCacheOptions options{wav, temp.path() / "stems", separator, noLimit, {}, {}};
        options.part = part;
        detail::StemCacheHooks hooks;
        hooks.freeBytes = [&] { return room; };
        const int runs = separator->runs;
        const auto result = detail::prepareStemsWithHooks(options, hooks);
        CHECK(separator->runs == runs + (result.stems ? 1 : 0));
        if (result.error)
            CHECK(result.error->code == StemErrorCode::WriteFailed);
        return result.stems != nullptr;
    };
    CHECK_FALSE(fits({}, 50 * second - 1));
    // The song and the four stems.
    CHECK_FALSE(fits(SampleRange{rate, 6 * rate}, 30 * second - 1));
    CHECK(fits(SampleRange{rate, 6 * rate}, 30 * second));
    // The song at the two rates.
    CHECK_FALSE(fits(SampleRange{7 * rate, 8 * rate}, 20 * second - 1));
    CHECK(fits(SampleRange{7 * rate, 8 * rate}, 20 * second));
    CHECK(fits({}, 50 * second));
}
