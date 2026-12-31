// The work behind a mashup, with separations that end only when the test says so. What the person sees, the sound and
// what stays in the project are in tests/SessionTests.cpp.
#include "Mashups.h"

#include "ProjectStems.h"
#include "TestMusic.h"
#include "WavWriter.h"

#include <catch2/catch_approx.hpp>
#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tuple>
#include <utility>
#include <variant>
#include <vector>

namespace
{
using namespace deejai;
using namespace deejai::room;
namespace fs = std::filesystem;
using Render = std::function<media::MashupResult(const media::MashupOptions &)>;

Mashups::Song song(const std::string &name, double bpm = 120, std::string_view key = "8B", int beats = 96)
{
    return {generateId(), generateId(),
            std::make_shared<media::AudioAnalysis>(mix::test::music(name, bpm, key, mix::test::Beat::Steady, beats)),
            "media/" + name + ".wav", name};
}

void waitForStop(const std::function<bool()> &isStopped)
{
    while (!isStopped())
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

struct Work
{
    const Mashups::Song voice, base;
    // By song: why it cannot be separated.
    std::map<Id, JobError> refusals;
    // The songs whose parts are ready.
    std::set<Id> separated;
    // Whether a separation that starts now ends by itself, instead of when the test says so.
    bool separates = false;
    std::map<Id, StemJob> separations;
    std::set<StemJob> done;
    // Whether somebody sings at this second of the first song. Without it, nobody measured the voice.
    std::function<bool(double)> isSung;
    // By song: what someone asked to separate of it, each time.
    std::map<Id, std::vector<SampleRange>> asked;
    // Between the two songs. Without it they are not in a row.
    std::optional<MashupGap> gap = MashupGap{};
    Render render = [](const media::MashupOptions &mashup) {
        waitForStop(mashup.isCancelled);
        return media::MashupResult{media::MashupStatus::Cancelled, {}, {}};
    };
    const fs::path folder = fs::temp_directory_path() / ("deejai-mashups-" + generateId());
    std::vector<Mashups::End> ends;
    // After each piece of news.
    std::vector<double> shown;

    CommandBus bus;
    // Set once there are jobs. It goes first, and still talks to them.
    std::unique_ptr<Mashups> mashups;
    JobManager jobs{bus,
                    {.prepare = [this](const JobRequest &request, const CommandBus &) { return prepare(request); },
                     .onChange = [this](const JobStatus &status) { tell(status); },
                     .wake = [] {}}};

    explicit Work(Mashups::Song first = song("Maré"), Mashups::Song second = song("Lume"))
        : voice(std::move(first)), base(std::move(second))
    {
        mashups = std::make_unique<Mashups>(
            MashupTools{[this](const StemJob &wanted) { return stemsOf(wanted); }, folder,
                        [this](const media::MashupOptions &mashup) { return render(mashup); }},
            jobs, bus, [this](const Id &, const Id &) { return gap; });
    }
    ~Work()
    {
        mashups.reset();
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }
    // Only what was asked for, as in the app.
    std::shared_ptr<const media::CachedStems> stemsOf(const StemJob &wanted) const
    {
        if (!separated.contains(wanted.mediaId) && !done.contains(wanted))
            return nullptr;
        const auto &analysis = *(wanted.mediaId == voice.mediaId ? voice : base).analysis;
        const auto stems = std::make_shared<media::CachedStems>();
        stems->durationSamples = analysis.durationSamples;
        stems->part = wanted.part.value().within(analysis.durationSamples);
        for (const auto &window : analysis.keyEnergy.energy)
            if (isSung && stems->part->contains({window.startSample, window.startSample + analysis.sampleRate / 2}))
                stems->vocals.push_back(
                    {window.startSample,
                     isSung(static_cast<double>(window.startSample) / analysis.sampleRate) ? window.rmsDbfs : -120});
        return stems;
    }
    // Like the one of the app: a separation that goes on serves whoever asks for the same song.
    JobManager::Preparation prepare(const JobRequest &request)
    {
        const auto &wanted = std::get<StemJob>(request);
        const auto &id = wanted.mediaId;
        asked[id].push_back(wanted.part.value_or(SampleRange{}));
        if (const auto refusal = refusals.find(id); refusal != refusals.end())
            return refusal->second;
        if (const auto job = jobOf(id); goesOn(job))
            return job;
        JobDefinition job{.kind = JobKind::SeparateStems,
                          .run = [id, ends = separates || separated.contains(id)](JobContext &context) -> JobOutcome {
                              context.setProgress(0.5);
                              if (ends)
                                  return JobSuccess{StemJobResult{id}, {}, {}};
                              waitForStop([&] { return context.cancelRequested(); });
                              return JobCancelled{};
                          }};
        job.subject = JobSubject{id, {}};
        job.id = generateId();
        separations[job.id] = wanted;
        return job;
    }
    void tell(const JobStatus &status)
    {
        if (!mashups)
            return;
        if (const auto job = separations.find(status.id); job != separations.end() && status.state == JobState::Done)
            done.insert(job->second);
        if (auto end = mashups->jobChanged(status))
            ends.push_back(*std::move(end));
        if (mashups->isMaking())
            shown.push_back(progress());
    }
    // In the place of the job manager, which only tells the news when it is pumped.
    void tell(const Id &job, JobState state, std::optional<double> progress = {}, std::optional<JobError> error = {})
    {
        JobStatus status;
        status.id = job;
        status.state = state;
        status.progress = progress;
        status.error = std::move(error);
        tell(status);
    }
    // The last job about this song.
    Id jobOf(const Id &mediaId) const
    {
        Id last;
        for (const auto &job : jobs.list())
            if (job.subject && job.subject->mediaId == mediaId)
                last = job.id;
        return last;
    }
    bool goesOn(const Id &job) const
    {
        const auto all = jobs.list();
        const auto found = std::ranges::find(all, job, &JobStatus::id);
        return found != all.end() && !found->finished() && found->cancellable;
    }
    Mashups::Recipe recipe(const MashupLimits &limits = {}) const
    {
        return std::get<Mashups::Recipe>(Mashups::match(voice, base, gap.value(), limits));
    }
    // The two songs in the queue, in a row, and their parts, ready.
    void putInQueue()
    {
        for (const auto *each : {&voice, &base})
            REQUIRE(bus.executeGroup("Add", {ImportMediaCommand{each->mediaId, each->path, each->name,
                                                                each->analysis->durationSamples, each->name},
                                             AddToQueueCommand{each->entry, each->name + ".wav"},
                                             LinkQueueEntryCommand{each->entry, each->mediaId}})
                        .ok);
        separated = {voice.mediaId, base.mediaId};
    }
    std::vector<std::string> files() const
    {
        std::vector<std::string> found;
        std::error_code missing;
        for (const auto &file : fs::recursive_directory_iterator(folder, missing))
            if (file.is_regular_file())
                found.push_back(file.path().filename().string());
        return found;
    }
    double progress() const
    {
        return mashups->state().value().progress;
    }
    Mashups::End waitForEnd()
    {
        for (const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
             ends.empty() && std::chrono::steady_clock::now() < limit;
             std::this_thread::sleep_for(std::chrono::milliseconds(1)))
            jobs.pump();
        REQUIRE(ends.size() == 1);
        return ends.front();
    }
};
} // namespace

TEST_CASE("The progress goes through all the work, and counts only the songs that were never separated", "[mashups]")
{
    const bool wasReady = GENERATE(false, true);
    CAPTURE(wasReady);
    Work work;
    if (wasReady)
        work.separated.insert(work.voice.mediaId);
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    const auto voice = work.jobOf(work.voice.mediaId), base = work.jobOf(work.base.mediaId);
    const auto now = work.mashups->state().value();
    CHECK(now.step == Mashup::Step::Separating);
    CHECK(now.voice == "Maré");
    CHECK(now.base == "Lume");
    CHECK(now.progress == 0);

    // Each song counts as 4, and the making of the new one as 1. In whole hundredths, never more than what is done.
    work.tell(base, JobState::Running, 0.5);
    CHECK(work.progress() == (wasReady ? 0.4 : 0.22));
    work.separated.insert(work.voice.mediaId);
    work.tell(voice, JobState::Done, 1);
    CHECK(work.progress() == (wasReady ? 0.4 : 0.66));
    CHECK(work.mashups->state()->step == Mashup::Step::Separating);
    work.separated.insert(work.base.mediaId);
    work.tell(base, JobState::Done, 1);
    CHECK(work.progress() == (wasReady ? 0.8 : 0.88));
    CHECK(work.mashups->state()->step == Mashup::Step::Building);
    const auto building = work.jobs.list().back().id;
    work.tell(building, JobState::Running, 0.5);
    CHECK(work.progress() == (wasReady ? 0.9 : 0.94));
    // The import that ends this job counts from zero again.
    work.tell(building, JobState::Running, 0.1);
    CHECK(work.progress() == (wasReady ? 0.9 : 0.94));
    CHECK(work.ends.empty());
}

TEST_CASE("Only what may be heard of each song is separated, with a little more of the voice", "[mashups]")
{
    // The song has 48 s, and a part may start every 4 s. The first 8 s play alone.
    const auto [limits, first, last] = GENERATE(table<MashupLimits, double, double>(
        {{{}, 8.24, 48.24}, {{{}, true}, 8.24, 48.24}, {{41.5, false}, 12.24, 40.24}, {{30.24, true}, 8.24, 30.24}}));
    CAPTURE(limits.voiceEndSeconds.value_or(0), limits.isShort);
    Work work;
    const auto recipe = work.recipe(limits);
    REQUIRE_FALSE(work.mashups->make(recipe));
    const auto &base = recipe.parts.backing;
    const auto rate = work.voice.analysis->sampleRate;
    CHECK(work.asked.at(work.base.mediaId) == std::vector{SampleRange{base.startSample, base.endSample}});
    // Where somebody sings is not known yet, so this is more than the part that the mashup has in the end. A quarter of
    // a second on each side is for the stretcher.
    CHECK(work.asked.at(work.voice.mediaId) ==
          std::vector{SampleRange{std::llround((first - 0.25) * rate), std::llround((last + 0.25) * rate)}});
}

TEST_CASE("A mashup that stops takes along only the separations that nobody else asked for", "[mashups]")
{
    Work work;
    work.jobs.start(StemJob{work.voice.mediaId});
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    const auto voice = work.jobOf(work.voice.mediaId), base = work.jobOf(work.base.mediaId);
    REQUIRE(work.jobs.list().size() == 2);

    const auto end = work.mashups->cancel();
    REQUIRE(end);
    CHECK(end->tone == Notice::Tone::Info);
    CHECK(end->text == "Separação cancelada");
    CHECK_FALSE(work.mashups->state());
    CHECK(work.goesOn(voice));
    CHECK_FALSE(work.goesOn(base));

    // At once, while the other one is still stopping.
    REQUIRE(end->again);
    REQUIRE_FALSE(work.mashups->make(*end->again));
    CHECK(work.jobOf(work.voice.mediaId) == voice);
    CHECK(work.jobOf(work.base.mediaId) != base);
    work.tell(base, JobState::Cancelled);
    CHECK(work.mashups->state());
    // Whoever asked for the voice gave it up, and there is no mashup without it.
    work.tell(voice, JobState::Cancelled);
    REQUIRE(work.ends.size() == 1);
    CHECK(work.ends[0].text == "Separação cancelada");
    CHECK_FALSE(work.goesOn(work.jobOf(work.base.mediaId)));
}

TEST_CASE("Nothing goes on when one of the two songs cannot be separated", "[mashups]")
{
    Work work;
    work.mashups->choose();
    work.refusals[work.base.mediaId] = {ErrorCode::NotFound, "job.mediaId", "Esta música não está no projeto."};
    const auto error = work.mashups->make(work.recipe());
    REQUIRE(error);
    CHECK(error->message == "“Lume” não está mais no projeto.");
    CHECK_FALSE(work.goesOn(work.jobOf(work.voice.mediaId)));
    REQUIRE(work.mashups->state());
    CHECK(work.mashups->state()->step == Mashup::Step::Choosing);

    work.refusals.clear();
    CHECK_FALSE(work.mashups->make(work.recipe()));
    CHECK(work.mashups->state()->step == Mashup::Step::Separating);
    CHECK(work.ends.empty());
}

TEST_CASE("A separation that fails says which song and what to do, but nothing from inside the app", "[mashups]")
{
    const std::string disk = "Não há espaço no disco.", memory = media::kNoMemoryToSeparate;
    const auto [error, told] = GENERATE_COPY(table<JobError, std::string>(
        {{{ErrorCode::MediaUnreadable, "job", "Não foi possível ler a música."},
          "Não foi possível ler o áudio de “Maré” no projeto. Adicione o arquivo de novo."},
         {{ErrorCode::MediaWriteFailed, "job", disk}, disk},
         {{ErrorCode::InternalError, "job", memory}, memory},
         {{ErrorCode::InternalError, "job", "vector too long"}, "Não foi possível separar as músicas."}}));
    CAPTURE(told);
    Work work;
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    const auto base = work.jobOf(work.base.mediaId);
    work.tell(work.jobOf(work.voice.mediaId), JobState::Failed, {}, error);
    REQUIRE(work.ends.size() == 1);
    CHECK(work.ends[0].tone == Notice::Tone::Error);
    CHECK(work.ends[0].text == told);
    CHECK(work.ends[0].again);
    CHECK_FALSE(work.goesOn(base));
    CHECK_FALSE(work.mashups->state());
}

TEST_CASE("A new song that cannot be made says why, and whether to try again", "[mashups]")
{
    const auto fails = [](media::MashupErrorCode code) -> Render {
        return [code](const media::MashupOptions &) {
            return media::MashupResult{media::MashupStatus::Error, {}, media::MashupError{code, "For the log"}};
        };
    };
    const Render makesNoFile = [](const media::MashupOptions &) {
        return media::MashupResult{media::MashupStatus::Ok, media::MashupInfo{}, {}};
    };
    const Render throws = [](const media::MashupOptions &) -> media::MashupResult {
        throw std::runtime_error("From inside the app");
    };
    const std::string noBase =
        "Sem a voz, não sobra som no trecho escolhido de “Lume”. Escolha outra música para a base.";
    const std::string noParts = "Não foi possível ler a voz e os instrumentos separados. Tente de novo.";
    const std::string unknown = "Algo deu errado ao montar o mashup. Tente de novo.";
    using enum media::MashupErrorCode;
    const auto [render, told, canRetry] =
        GENERATE_COPY(table<Render, std::string, bool>({{fails(SilentBacking), noBase, false},
                                                        {fails(SourceUnreadable), noParts, true},
                                                        {fails(InvalidArgument), unknown, true},
                                                        {makesNoFile, unknown, true},
                                                        {throws, unknown, true}}));
    CAPTURE(told);
    Work work;
    work.separated = {work.voice.mediaId, work.base.mediaId};
    work.render = render;
    const auto revision = work.bus.revision();
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    const auto end = work.waitForEnd();
    CHECK(end.tone == Notice::Tone::Error);
    CHECK(end.text == told);
    CHECK(end.again.has_value() == canRetry);
    CHECK_FALSE(work.mashups->state());
    CHECK(work.bus.revision() == revision);
    CHECK_FALSE(fs::exists(work.folder / "cache" / "mashup"));
}

// A mashup between two songs in a row (#536). Each song has 48 s.
namespace
{
constexpr std::int64_t rate = 48000;

// A short sound in the place of the real one, turned down by 2 dB, as when the sum is too loud.
Render writes(std::vector<media::MashupOptions> &asked)
{
    return [&asked](const media::MashupOptions &mashup) {
        asked.push_back(mashup);
        media::detail::WavWriter file;
        const std::vector<float> sound(rate, 0.1f);
        std::string error;
        bool usedRf64 = false;
        const bool isOpen = file.open(mashup.outputPath, int(rate), 1, 0xFFFFFFFF, {}, error);
        file.setTitle("Mashup");
        if (!isOpen || !file.writeInterleavedFrames(sound.data(), sound.size(), error) ||
            !file.finalize(usedRf64, error) ||
            file.publishNoOverwrite(mashup.outputPath, error) != media::detail::PublishStatus::Ok)
            throw std::runtime_error(error);
        const auto volumes = mashup.volumes.value_or(media::MashupVolumes{});
        return media::MashupResult{media::MashupStatus::Ok,
                                   media::MashupInfo{int(rate), 1, rate, "Mashup", volumes.voiceDb, volumes.baseDb},
                                   {}};
    };
}
// The names in the queue, in its order.
std::vector<std::string> namesOf(const std::vector<QueueEntry> &queue)
{
    std::vector<std::string> names;
    std::ranges::transform(queue, std::back_inserter(names), &QueueEntry::fileName);
    return names;
}
} // namespace

TEST_CASE("A mashup between two songs in a row goes in there, and each part is as loud as its song", "[mashups]")
{
    Work work;
    work.putInQueue();
    std::vector<media::MashupOptions> asked;
    work.render = writes(asked);
    auto recipe = work.recipe();
    recipe.voice.volumeDb = -3;
    recipe.base.volumeDb = -7;
    REQUIRE_FALSE(work.mashups->make(recipe));
    const auto end = work.waitForEnd();
    CHECK(end.tone == Notice::Tone::Success);
    CHECK(end.text == "Mashup adicionado entre “Maré” e “Lume”.");
    const auto project = work.bus.snapshot();
    REQUIRE(namesOf(project.queue) == std::vector<std::string>{"Maré.wav", "Mashup.wav", "Lume.wav"});
    CHECK(project.queue[1].fixed);
    const auto &made = project.media.back().mashup;
    REQUIRE(made);
    CHECK(made->voiceVolumeDb == -3);
    CHECK(made->baseVolumeDb == -7);
    CHECK(made->bridge);
    REQUIRE(asked.size() == 1);
    CHECK(made->voice.startSample == asked[0].voice.startSample);
    CHECK(made->base.endSample == asked[0].backing.endSample);
    // The file has these volumes, so the track adds none.
    for (const auto &job : work.jobs.list())
        if (job.result && std::holds_alternative<ImportResult>(*job.result))
            CHECK(std::get<ImportResult>(*job.result).gainDb == 0);
    // One step brings all of it, and one takes it back.
    REQUIRE(work.bus.undo().ok);
    CHECK(work.bus.snapshot().media.size() == 2);
    CHECK(work.bus.snapshot().queue.size() == 2);
}

TEST_CASE("A mashup whose two songs come apart stays out of the queue and explains why", "[mashups]")
{
    const bool whileBuilding = GENERATE(false, true);
    CAPTURE(whileBuilding);
    Work work;
    work.putInQueue();
    std::vector<media::MashupOptions> asked;
    work.render = [&, write = writes(asked)](const media::MashupOptions &mashup) {
        if (whileBuilding)
            work.gap.reset();
        return write(mashup);
    };
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    if (!whileBuilding)
        work.gap.reset();
    const auto end = work.waitForEnd();
    CHECK(end.tone == Notice::Tone::Error);
    CHECK(end.text == "“Maré” e “Lume” não estão mais em seguida. O mashup ficou fora da fila.");
    CHECK_FALSE(end.again);
    const auto project = work.bus.snapshot();
    CHECK(namesOf(project.queue) == std::vector<std::string>{"Maré.wav", "Lume.wav"});
    CHECK(project.media.size() == 2);
    CHECK(work.files().empty());
    CHECK(asked.size() == (whileBuilding ? 1u : 0u));
}

TEST_CASE("A mashup that is late for its first song stays out, and tells it as soon as it is known", "[mashups]")
{
    const std::string late = "“Maré” já passou do ponto em que o mashup entraria.";
    Work work;
    work.putInQueue();
    std::vector<media::MashupOptions> asked;
    const auto write = writes(asked);
    work.render = write;

    SECTION("Before it starts")
    {
        work.gap->played = 30 * rate;
        const auto answer = Mashups::match(work.voice, work.base, *work.gap);
        REQUIRE(std::holds_alternative<CommandError>(answer));
        CHECK(std::get<CommandError>(answer).message == late);
        // Not when the two would not fit anyway.
        const auto other = Mashups::match(work.voice, song("Farol", 140), *work.gap);
        REQUIRE(std::holds_alternative<CommandError>(other));
        CHECK(std::get<CommandError>(other).message == "As velocidades são distantes, e as batidas brigariam.");
    }
    SECTION("While the songs are separated")
    {
        work.separated.clear();
        REQUIRE_FALSE(work.mashups->make(work.recipe()));
        CHECK_FALSE(work.mashups->checkTime());
        // A shorter one still fits there.
        work.gap->played = 26 * rate;
        CHECK_FALSE(work.mashups->checkTime());
        work.gap->played = 30 * rate;
        const auto end = work.mashups->checkTime();
        REQUIRE(end);
        CHECK(end->tone == Notice::Tone::Error);
        CHECK(end->text == late);
        CHECK_FALSE(end->again);
        CHECK_FALSE(work.mashups->state());
        CHECK_FALSE(work.goesOn(work.jobOf(work.voice.mediaId)));
        CHECK_FALSE(work.mashups->checkTime());
    }
    SECTION("When the sound was made meanwhile")
    {
        work.render = [&](const media::MashupOptions &mashup) {
            work.gap->played = mashup.voice.startSample + 1;
            return write(mashup);
        };
        const auto before = work.bus.snapshot();
        REQUIRE_FALSE(work.mashups->make(work.recipe()));
        const auto end = work.waitForEnd();
        CHECK(end.tone == Notice::Tone::Error);
        CHECK(end.text == late);
        CHECK_FALSE(end.again);
        CHECK((work.bus.snapshot() == before));
        CHECK(work.files().empty());
    }
}

TEST_CASE("While its first song plays, a mashup takes a place that will still be ahead when it is ready", "[mashups]")
{
    Work work;
    work.putInQueue();
    std::vector<media::MashupOptions> asked;
    work.render = writes(asked);
    // The usual place is the last 24 s of the song.
    const auto usual = work.recipe().parts.voice.startSample;
    CHECK(usual / rate == 24);
    const auto [playedSeconds, isLater] = GENERATE(table<int, bool>({{5, false}, {17, true}, {20, false}}));
    CAPTURE(playedSeconds);
    work.gap->played = playedSeconds * rate;
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    CHECK(work.waitForEnd().tone == Notice::Tone::Success);
    REQUIRE(asked.size() == 1);
    // With less than that left, the playback may be paused, so the usual one is still worth a try.
    CHECK((asked[0].voice.startSample > usual) == isLater);
}

// An analysis may take longer than all the time that is left.
TEST_CASE("The new song that joins two others is made at once, also while another song is analyzed", "[mashups]")
{
    Work work;
    work.putInQueue();
    std::vector<media::MashupOptions> asked;
    work.render = writes(asked);
    work.jobs.start(JobDefinition{.kind = JobKind::AnalyzeMedia,
                                  .run = [](JobContext &context) -> JobOutcome {
                                      waitForStop([&] { return context.cancelRequested(); });
                                      return JobCancelled{};
                                  },
                                  .background = true,
                                  .automatic = true});
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    CHECK(work.waitForEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");
}

TEST_CASE("A song between two mashups also plays alone, or the second one is refused for that", "[mashups]")
{
    Work work;
    work.putInQueue();
    const auto parts = work.recipe().parts;
    const auto why = [&] {
        const auto answer = Mashups::match(work.voice, work.base, work.gap.value());
        const auto *error = std::get_if<CommandError>(&answer);
        return error ? error->message : "";
    };
    const std::string noPlace = " não tem um trecho que sirva para ligar as duas músicas.";
    // Another mashup takes the second song out.
    work.gap->baseUntil = parts.backing.endSample;
    CHECK(why().empty());
    --work.gap->baseUntil;
    CHECK(why() == "“Lume”" + noPlace);
    // Another one brings the first song in. Nothing of it was heard yet, so nothing is late.
    work.gap.emplace().voiceFrom = parts.voice.startSample;
    CHECK(why().empty());
    work.gap->voiceFrom = 30 * rate;
    CHECK(why() == "“Maré”" + noPlace);
}

TEST_CASE("The voice that goes on is looked for at the end of its song, and further back when nobody sings there",
          "[mashups]")
{
    struct Case
    {
        // Somebody sings until this second.
        double sungUntil;
        // Where each separation of the voice starts.
        std::vector<double> starts;
        // The part that the mashup has in the end, in seconds.
        double voiceStart, length;
    };
    // The song has 120 s, and a part may start every 4 s. The first 8 s play alone.
    const auto [sungUntil, starts, voiceStart, length] =
        GENERATE(Case{120, {72.24}, 96.24, 24}, Case{70, {72.24, 24.24}, 48.24, 24},
                 Case{25, {72.24, 24.24, 8.24}, 8.24, 20}, Case{5, {72.24, 24.24, 8.24}, 0, 0});
    CAPTURE(sungUntil);
    Work work(song("Maré", 120, "8B", 240));
    work.putInQueue();
    work.separated.clear();
    work.separates = true;
    work.isSung = [until = sungUntil](double second) { return second < until; };
    std::vector<media::MashupOptions> asked;
    work.render = writes(asked);
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    const auto end = work.waitForEnd();

    const auto &separated = work.asked.at(work.voice.mediaId);
    REQUIRE(separated.size() == starts.size());
    for (std::size_t i = 0; i < starts.size(); ++i)
    {
        CHECK(separated[i].startSample == std::llround((starts[i] - 0.25) * rate));
        CHECK(separated[i].endSample == std::llround((120.24 + 0.25) * rate));
    }
    CHECK(work.asked.at(work.base.mediaId).size() == 1);
    // A second separation does not take back what the person already saw.
    CHECK(std::ranges::is_sorted(work.shown));
    CHECK(work.shown.back() >= 0.88);
    if (length > 0)
    {
        CHECK(end.text == "Mashup adicionado entre “Maré” e “Lume”.");
        REQUIRE(asked.size() == 1);
        CHECK(asked[0].voice.startSample == std::llround(voiceStart * rate));
        CHECK(asked[0].voice.endSample == std::llround((voiceStart + length) * rate));
        REQUIRE(asked[0].voice.stems);
        CHECK(asked[0].voice.stems->range() == separated.back().within(work.voice.analysis->durationSamples));
    }
    else
    {
        CHECK(end.tone == Notice::Tone::Error);
        CHECK(end.text == "Ninguém canta no trecho escolhido de “Maré”. Escolha outra música para a voz.");
        CHECK_FALSE(end.again);
        CHECK(asked.empty());
        CHECK(work.bus.snapshot().queue.size() == 2);
    }
}

TEST_CASE("The part where somebody sings may need another part of the base, which is then separated too", "[mashups]")
{
    // The base starts so quietly that a part of 24 s can start at 4 s, and a shorter one only at 8 s.
    auto base = song("Lume");
    auto analysis = std::make_shared<media::AudioAnalysis>(*base.analysis);
    for (auto &window : analysis->keyEnergy.energy)
        if (window.startSample < 8 * rate)
            window.rmsDbfs = -52;
    base.analysis = analysis;
    Work work(song("Maré", 120, "8B", 240), base);
    work.putInQueue();
    work.separated.clear();
    work.separates = true;
    // 24 s would have too long a rest.
    work.isSung = [](double second) { return second >= 72 && second < 90; };
    std::vector<media::MashupOptions> asked;
    work.render = writes(asked);
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    CHECK(work.waitForEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");
    const auto partFrom = [](double start, double end) {
        return SampleRange{std::llround(start * rate), std::llround(end * rate)};
    };
    CHECK(work.asked.at(work.voice.mediaId).size() == 1);
    CHECK(work.asked.at(work.base.mediaId) == std::vector{partFrom(4.24, 28.24), partFrom(8.24, 30.24)});
    CHECK(std::ranges::is_sorted(work.shown));
    REQUIRE(asked.size() == 1);
    CHECK(SampleRange{asked[0].voice.startSample, asked[0].voice.endSample} == partFrom(72.24, 94.24));
    CHECK(SampleRange{asked[0].backing.startSample, asked[0].backing.endSample} == partFrom(8.24, 30.24));
}

TEST_CASE("Nobody waits for a voice further back when the playback already passed all of it", "[mashups]")
{
    Work work(song("Maré", 120, "8B", 240));
    work.putInQueue();
    work.separated.clear();
    work.separates = true;
    work.isSung = [](double) { return false; };
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    // The next one goes on until it is stopped.
    work.separates = false;
    waitForStop([&] {
        work.jobs.pump();
        return work.asked.at(work.voice.mediaId).size() == 2;
    });
    work.gap->played = 60 * rate;
    CHECK_FALSE(work.mashups->checkTime());
    work.gap->played = 72 * rate;
    const auto end = work.mashups->checkTime();
    REQUIRE(end);
    CHECK(end->text == "Ninguém canta no trecho escolhido de “Maré”. Escolha outra música para a voz.");
    CHECK_FALSE(end->again);
    CHECK_FALSE(work.mashups->state());
    CHECK_FALSE(work.goesOn(work.jobOf(work.voice.mediaId)));
}

// Only its Sala knows whether the two songs still are in a row, and no mashup goes anywhere else in the queue.
TEST_CASE("The new song stays out of the queue when nobody follows its mashup any more", "[mashups]")
{
    Work work;
    work.putInQueue();
    std::vector<media::MashupOptions> asked;
    std::atomic<bool> isMade = false, goOn = false;
    work.render = [&, write = writes(asked)](const media::MashupOptions &mashup) {
        auto made = write(mashup);
        isMade = true;
        waitForStop([&] { return goOn.load(); });
        return made;
    };
    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    waitForStop([&] {
        work.jobs.pump();
        return isMade.load();
    });
    goOn = true;
    // The job deletes its folder at the end, when it is too late to stop it. The project does not have the song yet.
    waitForStop([&] { return !fs::exists(work.folder / "cache" / "mashup"); });
    REQUIRE(work.bus.snapshot().queue.size() == 2);
    work.mashups.reset();
    waitForStop([&] {
        work.jobs.pump();
        return std::ranges::all_of(work.jobs.list(), &JobStatus::finished);
    });
    CHECK(work.ends.empty());
    const auto project = work.bus.snapshot();
    CHECK(namesOf(project.queue) == std::vector<std::string>{"Maré.wav", "Lume.wav"});
    CHECK(project.media.size() == 2);
    CHECK(work.files().empty());
}

// The end that the person chose, from the lyrics, and the short one (RF-40).
TEST_CASE("The voice ends where the person chose, also when the part has to change", "[mashups]")
{
    struct Case
    {
        // Somebody sings until this second.
        double sungUntil;
        bool isShort;
        // The part that the mashup has in the end, in seconds.
        double voiceStart, voiceEnd;
        // How many times the voice is separated.
        std::size_t times;
    };
    // The song has 120 s, and a part may start every 4 s. The person wants it to end at 90 s.
    const auto [sungUntil, isShort, voiceStart, voiceEnd, times] =
        GENERATE(Case{120, false, 64.24, 88.24, 1}, Case{120, true, 68.24, 88.24, 1},
                 // Nobody sings right before that point, so it ends with the singing, but for a usual rest of 4 s.
                 Case{80, false, 60.24, 84.24, 1}, Case{50, false, 32.24, 54.24, 2});
    CAPTURE(sungUntil, isShort);
    Work work(song("Maré", 120, "8B", 240));
    work.putInQueue();
    work.separated.clear();
    work.separates = true;
    work.isSung = [until = sungUntil](double second) { return second < until; };
    std::vector<media::MashupOptions> asked;
    work.render = writes(asked);
    REQUIRE_FALSE(work.mashups->make(work.recipe({90, isShort})));
    CHECK(work.waitForEnd().text == "Mashup adicionado entre “Maré” e “Lume”.");
    REQUIRE(asked.size() == 1);
    CHECK(double(asked[0].voice.startSample) / rate == Catch::Approx(voiceStart));
    CHECK(double(asked[0].voice.endSample) / rate == Catch::Approx(voiceEnd));
    // Nothing after that point is separated, besides what the stretcher needs.
    const auto &separated = work.asked.at(work.voice.mediaId);
    CHECK(separated.size() == times);
    for (const auto &part : separated)
        CHECK(part.endSample <= std::llround(90.25 * rate));
}

TEST_CASE("A chosen end that leaves no place for the mashup is refused with what to do about it", "[mashups]")
{
    const auto voice = song("Maré"), lume = song("Lume");
    const auto why = [&](double end, const Mashups::Song &base, bool isShort = false) {
        const auto answer = Mashups::match(voice, base, {}, {end, isShort});
        const auto *error = std::get_if<CommandError>(&answer);
        if (error)
            CHECK(error->code == ErrorCode::InvalidTarget);
        return error ? error->message : "";
    };
    // 8 s of the song play alone, and the shortest mashup takes 20 s more.
    const std::string tooSoon = "Até o ponto escolhido de “Maré” não há 20 segundos que sirvam para um mashup. Escolha "
                                "um ponto mais adiante.";
    CHECK(why(28.3, lume).empty());
    for (const double end : {28.2, 19.0, 0.5})
    {
        CAPTURE(end);
        CHECK(why(end, lume) == tooSoon);
        CHECK(why(end, lume, true) == tooSoon);
        // Another point would not help.
        CHECK(why(end, song("Farol", 140)) == "As velocidades são distantes, e as batidas brigariam.");
    }
    const auto length = double(voice.analysis->durationSamples) / rate;
    CHECK(why(length, lume).empty());
    for (const double end : {0.0, -5.0, length + 0.1, 1e300, std::numeric_limits<double>::infinity(),
                             std::numeric_limits<double>::quiet_NaN()})
    {
        CAPTURE(end);
        CHECK(why(end, lume) == "O ponto escolhido para terminar o mashup fica fora de “Maré”. Escolha outro.");
    }
}

TEST_CASE("The mashup never goes past the end that the person chose, not even to come in time", "[mashups]")
{
    Work work(song("Maré", 120, "8B", 240));
    work.putInQueue();
    work.separated.clear();
    REQUIRE_FALSE(work.mashups->make(work.recipe({61, false})));
    // The usual one starts at 36 s, and a shorter one still fits before that point.
    work.gap->played = 38 * rate;
    CHECK_FALSE(work.mashups->checkTime());
    // Later, only after it.
    work.gap->played = 45 * rate;
    const auto end = work.mashups->checkTime();
    REQUIRE(end);
    CHECK(end->text == "“Maré” já passou do ponto em que o mashup entraria.");
    CHECK_FALSE(end->again);
}

TEST_CASE("When nobody sings before the end that the person chose, the reason says what to choose", "[mashups]")
{
    Work work(song("Maré", 120, "8B", 240));
    work.putInQueue();
    work.separated.clear();
    work.separates = true;
    // Only after that point.
    work.isSung = [](double second) { return second >= 60; };
    REQUIRE_FALSE(work.mashups->make(work.recipe({50, false})));
    const auto end = work.waitForEnd();
    CHECK(end.tone == Notice::Tone::Error);
    CHECK(
        end.text ==
        "Ninguém canta em “Maré” antes do ponto escolhido. Escolha um ponto mais adiante ou outra música para a voz.");
    CHECK_FALSE(end.again);
    CHECK(work.bus.snapshot().queue.size() == 2);
}

TEST_CASE("Another try of a mashup keeps what the person asked of it", "[mashups]")
{
    Work work;
    const MashupLimits limits{41.5, true};
    REQUIRE_FALSE(work.mashups->make(work.recipe(limits)));
    const auto end = work.mashups->cancel();
    REQUIRE(end);
    REQUIRE(end->again);
    CHECK(end->again->limits == limits);
}

TEST_CASE("The choice shows the best pairs of all, and opens only when no mashup is being made", "[mashups]")
{
    Work work;
    const std::vector songs{work.voice, work.base, song("Farol", 124), song("Vento", 118, "8A"),
                            song("Curto", 120, "8B", 8)};
    work.mashups->offer(songs);
    CHECK_FALSE(work.mashups->state());
    work.mashups->choose();
    CHECK(work.mashups->state()->pairs.empty());
    work.mashups->offer(songs);
    std::vector<mix::MashupSong> analyzed;
    for (const auto &one : songs)
        analyzed.push_back({one.mediaId, one.analysis.get()});
    const auto best = mix::suggestMashups(analyzed);
    REQUIRE(best.size() > 4);
    const auto shown = work.mashups->state()->pairs;
    REQUIRE(shown.size() == 4);
    for (std::size_t i = 0; i < shown.size(); ++i)
    {
        const auto isOf = [&](const Id &entry, const Id &mediaId) {
            return std::ranges::find(songs, entry, &Mashups::Song::entry)->mediaId == mediaId;
        };
        CHECK(isOf(shown[i].voice, best[i].voice.mediaId));
        CHECK(isOf(shown[i].base, best[i].backing.mediaId));
        CHECK(shown[i].reason == best[i].reason.text);
    }
    CHECK_FALSE(work.mashups->cancel());
    CHECK_FALSE(work.mashups->state());

    REQUIRE_FALSE(work.mashups->make(work.recipe()));
    work.mashups->choose();
    CHECK(work.mashups->state()->step == Mashup::Step::Separating);
    const auto second = work.mashups->make(work.recipe());
    REQUIRE(second);
    CHECK(second->message == "Espere a separação terminar ou cancele para escolher outro par.");
}

TEST_CASE("The pairs of songs in a row come first, in their order, and only where a mashup still fits", "[mashups]")
{
    using Pairs = std::vector<std::pair<std::string, std::string>>;
    const std::vector songs{song("Maré"),       song("Lume"),       song("Farol", 124),
                            song("Vento", 118), song("Brisa", 122), song("Longe", 150)};
    const auto namesOfPairs = [&](const std::vector<Mashup::Pair> &pairs) {
        const auto nameOf = [&](const Id &entry) {
            return std::ranges::find(songs, entry, &Mashups::Song::entry)->name;
        };
        Pairs names;
        for (const auto &pair : pairs)
            names.push_back({nameOf(pair.voice), nameOf(pair.base)});
        return names;
    };
    const auto inARow = [&](int voice, int base, MashupGap gap = {}) {
        return Mashups::Neighbours{songs[std::size_t(voice)].entry, songs[std::size_t(base)].entry, gap};
    };
    const auto shown = [&](const std::vector<Mashups::Neighbours> &neighbours, const Mashups::Made &made = {}) {
        return namesOfPairs(Mashups::pairs(songs, neighbours, made));
    };

    const auto best = shown({});
    REQUIRE(best.size() == 4);
    REQUIRE(best[0] == std::pair<std::string, std::string>{"Maré", "Lume"});
    CHECK(shown({inARow(3, 2), inARow(2, 5), inARow(4, 3)}) ==
          Pairs{{"Vento", "Farol"}, {"Brisa", "Vento"}, best[0], best[1]});
    CHECK(shown({inARow(4, 0), inARow(0, 1), inARow(1, 2), inARow(2, 3), inARow(3, 4)}) ==
          Pairs{{"Brisa", "Maré"}, {"Maré", "Lume"}, {"Lume", "Farol"}, {"Farol", "Vento"}});
    // A voice that keeps its key comes before the ones that go up or down, which still come before the other songs.
    const std::vector keys{song("Um", 120, "8B"), song("Dois", 120, "3B"), song("Três", 120, "3B"),
                           song("Quatro", 120, "10B")};
    const auto inThisKey = [&](std::size_t voice, std::size_t base) {
        return Mashups::Neighbours{keys[voice].entry, keys[base].entry, MashupGap{}};
    };
    const auto byKey = Mashups::pairs(keys, {inThisKey(0, 1), inThisKey(1, 2), inThisKey(0, 3)});
    REQUIRE(byKey.size() == 4);
    const auto isPair = [&](std::size_t place, std::size_t voice, std::size_t base) {
        return byKey[place].voice == keys[voice].entry && byKey[place].base == keys[base].entry;
    };
    CHECK(isPair(0, 1, 2));
    CHECK(isPair(1, 0, 1));
    CHECK(isPair(2, 0, 3));
    // Of the songs in a row, the ones whose notes clash come after the others, but still before the rest of the queue.
    auto chords = songs;
    for (std::size_t i = 0; i < chords.size(); ++i)
    {
        auto analysis = *chords[i].analysis;
        mix::test::setChords(analysis, {i == 1 ? mix::test::Chord{1, 5, 8} : mix::test::Chord{0, 4, 7}});
        chords[i].analysis = std::make_shared<const media::AudioAnalysis>(std::move(analysis));
    }
    const auto byChords = namesOfPairs(Mashups::pairs(chords, {inARow(0, 1), inARow(2, 3), inARow(3, 4)}, {}));
    REQUIRE(byChords.size() == 4);
    CHECK(byChords[0] == Pairs::value_type{"Farol", "Vento"});
    CHECK(byChords[1] == Pairs::value_type{"Vento", "Brisa"});
    CHECK(byChords[2] == Pairs::value_type{"Maré", "Lume"});
    // Even the best one of all, when it is late or when the queue already has its mashup.
    const MashupGap late{.played = 40 * std::int64_t(rate)};
    const Mashups::Made made{{songs[0].mediaId, songs[1].mediaId}};
    for (const auto &others : {shown({inARow(0, 1, late)}), shown({inARow(0, 1)}, made), shown({}, made)})
    {
        CHECK(others.size() == 4);
        CHECK(std::ranges::find(others, best[0]) == others.end());
    }

    // The base of the others moves to right after the voice, so both need a place in the queue for that.
    const auto alone = [&](const Mashups::Place &first, const Mashups::Place &second) {
        auto two = std::vector{songs[0], songs[1]};
        two[0].place = first;
        two[1].place = second;
        return namesOfPairs(Mashups::pairs(two));
    };
    CHECK(alone({}, {}) == Pairs{{"Maré", "Lume"}, {"Lume", "Maré"}});
    // One that is over gives nothing. One that plays, or that another mashup brings in, only gives the voice.
    CHECK(alone({false, false}, {}).empty());
    CHECK(alone({true, false}, {}) == Pairs{{"Maré", "Lume"}});
    CHECK(alone({}, {false, true}) == Pairs{{"Maré", "Lume"}});
    // Two songs that other mashups join never come one right after the other, whatever is asked of them.
    const Id block = generateId();
    CHECK(alone({true, true, block}, {true, true, block}).empty());
    CHECK(alone({true, true, block}, {true, true, generateId()}).size() == 2);
    // The one that plays may be past the place of its mashup.
    CHECK(alone({true, false, {}, late}, {}).empty());

    // The song goes on while the person chooses.
    Work work;
    work.mashups->choose();
    work.mashups->offer(songs, {inARow(1, 2)});
    CHECK(namesOfPairs(work.mashups->state()->pairs).front() == Pairs::value_type{"Lume", "Farol"});
    work.mashups->offer(songs, {inARow(1, 2, late)});
    CHECK(namesOfPairs(work.mashups->state()->pairs).front() == best[0]);
    work.mashups->offer(songs, {inARow(1, 2, late)}, made);
    CHECK(namesOfPairs(work.mashups->state()->pairs).front() != best[0]);
}

TEST_CASE("Two songs that do not fit get a reason that names the one to change", "[mashups]")
{
    const auto why = [](const Mashups::Song &voice, const Mashups::Song &base) {
        const auto answer = Mashups::match(voice, base);
        const auto *error = std::get_if<CommandError>(&answer);
        return error ? error->message : "";
    };
    const auto noKey = song("Sem tom", 120, "");
    const std::string told = "Não conseguimos descobrir o tom de “Sem tom”, então ela não pode entrar em um mashup.";
    CHECK(why(noKey, song("Lume")) == told);
    CHECK(why(song("Lume"), noKey) == told);
    // 20 s of the base take 40 beats of the voice, which are 19 s at 126 BPM.
    CHECK(why(song("Maré", 126), song("Lume", 120, "8B", 40)) ==
          "Não achamos trechos das duas músicas que durem o mesmo tempo.");
}

// Discovery across a full 50-song queue and spaced neighbouring suggestions (#149, P1, RF-10, RF-31, RF-40).
namespace
{
Mashups::Song songWithChords(const std::string &name, double bpm, std::string_view key,
                             const std::vector<mix::test::Chord> &chords, int beats = 96)
{
    auto item = song(name, bpm, key, beats);
    auto analysis = *item.analysis;
    mix::test::setChords(analysis, chords);
    item.analysis = std::make_shared<const media::AudioAnalysis>(std::move(analysis));
    return item;
}

std::vector<Mashups::Neighbours> consecutiveNeighbours(const std::vector<Mashups::Song> &songs)
{
    std::vector<Mashups::Neighbours> neighbours;
    neighbours.reserve(songs.size() > 1 ? songs.size() - 1 : 0);
    for (std::size_t i = 0; i + 1 < songs.size(); ++i)
        neighbours.push_back({songs[i].entry, songs[i + 1].entry, MashupGap{}});
    return neighbours;
}

bool containsPair(const std::vector<Mashup::Pair> &pairs, const Id &voice, const Id &base)
{
    return std::ranges::any_of(pairs,
                               [&](const Mashup::Pair &pair) { return pair.voice == voice && pair.base == base; });
}

std::vector<std::size_t> neighbourIndices(const std::vector<Mashups::Song> &songs,
                                          const std::vector<Mashup::Pair> &pairs)
{
    std::vector<std::size_t> indices;
    indices.reserve(pairs.size());
    for (const auto &pair : pairs)
    {
        const auto voice = std::ranges::find(songs, pair.voice, &Mashups::Song::entry);
        REQUIRE(voice != songs.end());
        const auto index = static_cast<std::size_t>(voice - songs.begin());
        REQUIRE(index + 1 < songs.size());
        REQUIRE(songs[index + 1].entry == pair.base);
        indices.push_back(index);
    }
    std::ranges::sort(indices);
    return indices;
}
} // namespace

TEST_CASE("A 50-song queue evaluates down to songs 49 and 50 even with good pairs at the start", "[mashups]")
{
    constexpr std::size_t kQueueSize = 50;
    const mix::test::Chord cMajor{0, 4, 7}, gMajor{2, 7, 11}, cSharpMajor{1, 5, 8};

    SECTION("the strongest pair at 49 and 50 is suggested despite many good pairs at the start")
    {
        std::vector<Mashups::Song> songs;
        songs.reserve(kQueueSize);
        for (std::size_t i = 0; i < kQueueSize; ++i)
        {
            const auto name = "Track " + std::to_string(i + 1);
            if (i < 10)
                songs.push_back(songWithChords(name, i % 2 == 0 ? 120.0 : 124.0, "8B", {i % 2 == 0 ? cMajor : gMajor}));
            else if (i < 48)
                songs.push_back(song(name, i % 2 == 0 ? 90.0 : 150.0, "8B"));
            else
                songs.push_back(songWithChords(name, 120.0, "8B", {cMajor}));
        }
        const auto neighbours = consecutiveNeighbours(songs);

        const auto early = Mashups::match(songs[0], songs[1], MashupGap{});
        REQUIRE(std::holds_alternative<Mashups::Recipe>(early));
        REQUIRE_FALSE(mix::chordsClash(std::get<Mashups::Recipe>(early).parts.reason));
        const auto last = Mashups::match(songs[48], songs[49], MashupGap{});
        REQUIRE(std::holds_alternative<Mashups::Recipe>(last));
        REQUIRE_FALSE(mix::chordsClash(std::get<Mashups::Recipe>(last).parts.reason));
        REQUIRE(std::get<Mashups::Recipe>(last).parts.score > std::get<Mashups::Recipe>(early).parts.score);

        const auto shown = Mashups::pairs(songs, neighbours);
        REQUIRE(shown.size() == 4);
        CHECK(containsPair(shown, songs[48].entry, songs[49].entry));

        Work work;
        work.mashups->choose();
        work.mashups->offer(songs, neighbours);
        REQUIRE(work.mashups->state());
        CHECK(work.mashups->state()->pairs == shown);
    }

    SECTION("a clean pair at 49 and 50 is still reached past more than eight clashing pairs at the start")
    {
        std::vector<Mashups::Song> songs;
        songs.reserve(kQueueSize);
        for (std::size_t i = 0; i < kQueueSize; ++i)
        {
            const auto name = "Track " + std::to_string(i + 1);
            if (i < 10)
                songs.push_back(songWithChords(name, 120.0, "8B", {i % 2 == 0 ? cMajor : cSharpMajor}));
            else if (i < 48)
                songs.push_back(song(name, i % 2 == 0 ? 90.0 : 150.0, "8B"));
            else
                songs.push_back(songWithChords(name, 120.0, "8B", {cMajor}));
        }

        const auto early = Mashups::match(songs[0], songs[1], MashupGap{});
        REQUIRE(std::holds_alternative<Mashups::Recipe>(early));
        REQUIRE(mix::chordsClash(std::get<Mashups::Recipe>(early).parts.reason));
        const auto last = Mashups::match(songs[48], songs[49], MashupGap{});
        REQUIRE(std::holds_alternative<Mashups::Recipe>(last));
        REQUIRE_FALSE(mix::chordsClash(std::get<Mashups::Recipe>(last).parts.reason));

        Work work;
        const auto all = work.mashups->evaluateCached(songs, consecutiveNeighbours(songs), {}, false);
        // Nine clashing pairs and the final clean pair fit. The intervening tempos are incompatible.
        REQUIRE(all.candidates.size() == 10);
        const auto &records = work.mashups->evaluations();
        REQUIRE(records.size() == 49);
        CHECK(records[20].status == Mashups::PairEvaluation::Status::Refused);
        CHECK_FALSE(records[20].reason.empty());
        CHECK(records.back().voice == songs[48].entry);
        CHECK(records.back().status == Mashups::PairEvaluation::Status::Accepted);
        CHECK_FALSE(records.back().reason.empty());
        const auto &shown = all.shown;
        REQUIRE(shown.size() == 4);
        CHECK(containsPair(shown, songs[48].entry, songs[49].entry));
    }
}

TEST_CASE("Neighbouring suggestions in a 50-song set are spaced out even with good pairs at the start", "[mashups]")
{
    constexpr std::size_t kQueueSize = 50;
    const mix::test::Chord cMajor{0, 4, 7};

    SECTION("all 50 songs match equally well")
    {
        std::vector<Mashups::Song> songs;
        songs.reserve(kQueueSize);
        for (std::size_t i = 0; i < kQueueSize; ++i)
            songs.push_back(songWithChords("Track " + std::to_string(i + 1), 120.0, "8B", {cMajor}));

        Work work;
        const auto all = work.mashups->evaluateCached(songs, consecutiveNeighbours(songs), {}, false);
        REQUIRE(all.candidates.size() == 49);
        const auto &shown = all.shown;
        REQUIRE(shown.size() == 4);
        const auto positions = neighbourIndices(songs, shown);
        for (std::size_t k = 0; k + 1 < positions.size(); ++k)
            CHECK(positions[k + 1] - positions[k] >= 3);
    }

    SECTION("good pairs clustered at the start do not hide spaced pairs later in the 50-song set")
    {
        std::vector<Mashups::Song> songs;
        songs.reserve(kQueueSize);
        for (std::size_t i = 0; i < kQueueSize; ++i)
        {
            const auto name = "Track " + std::to_string(i + 1);
            if (i < 10 || i == 24 || i == 25 || i >= 48)
                songs.push_back(songWithChords(name, 120.0, "8B", {cMajor}));
            else
                songs.push_back(song(name, i % 2 == 0 ? 90.0 : 150.0, "8B"));
        }

        const auto shown = Mashups::pairs(songs, consecutiveNeighbours(songs));
        REQUIRE(shown.size() == 4);
        const auto positions = neighbourIndices(songs, shown);
        for (std::size_t k = 0; k + 1 < positions.size(); ++k)
            CHECK(positions[k + 1] - positions[k] >= 3);
        CHECK(positions.back() >= 24);
    }
}
