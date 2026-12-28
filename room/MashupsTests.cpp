// The work behind a mashup, with separations that end only when the test says so. What the person sees, the sound and
// what stays in the project are in tests/SessionTests.cpp.
#include "Mashups.h"

#include "ProjectStems.h"
#include "TestMusic.h"

#include <catch2/catch_message.hpp>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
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
    const Mashups::Song voice = song("Maré"), base = song("Lume");
    // By song: why it cannot be separated.
    std::map<Id, JobError> refusals;
    // The songs whose parts are ready.
    std::set<Id> separated;
    // By song: what someone asked to separate of it.
    std::map<Id, std::optional<SampleRange>> asked;
    Render render = [](const media::MashupOptions &mashup) {
        waitForStop(mashup.isCancelled);
        return media::MashupResult{media::MashupStatus::Cancelled, {}, {}};
    };
    const fs::path folder = fs::temp_directory_path() / ("deejai-mashups-" + generateId());
    std::vector<Mashups::End> ends;

    CommandBus bus;
    // Set once there are jobs. It goes first, and still talks to them.
    std::unique_ptr<Mashups> mashups;
    JobManager jobs{bus,
                    {.prepare = [this](const JobRequest &request, const CommandBus &) { return prepare(request); },
                     .onChange = [this](const JobStatus &status) { tell(status); },
                     .wake = [] {}}};

    Work()
    {
        mashups = std::make_unique<Mashups>(
            MashupTools{[this](const StemJob &wanted) -> std::shared_ptr<const media::CachedStems> {
                            return separated.contains(wanted.mediaId) ? std::make_shared<media::CachedStems>()
                                                                      : nullptr;
                        },
                        folder, [this](const media::MashupOptions &mashup) { return render(mashup); }},
            jobs, bus);
    }
    ~Work()
    {
        mashups.reset();
        std::error_code ignored;
        fs::remove_all(folder, ignored);
    }
    // Like the one of the app: a separation that goes on serves whoever asks for the same song.
    JobManager::Preparation prepare(const JobRequest &request)
    {
        const auto &wanted = std::get<StemJob>(request);
        const auto &id = wanted.mediaId;
        asked[id] = wanted.part;
        if (const auto refusal = refusals.find(id); refusal != refusals.end())
            return refusal->second;
        if (const auto job = jobOf(id); goesOn(job))
            return job;
        JobDefinition job{.kind = JobKind::SeparateStems,
                          .run = [id, isReady = separated.contains(id)](JobContext &context) -> JobOutcome {
                              if (isReady)
                                  return JobSuccess{StemJobResult{id}, {}, {}};
                              waitForStop([&] { return context.cancelRequested(); });
                              return JobCancelled{};
                          }};
        job.subject = JobSubject{id, {}};
        return job;
    }
    void tell(const JobStatus &status)
    {
        if (!mashups)
            return;
        if (auto end = mashups->jobChanged(status))
            ends.push_back(*std::move(end));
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
    Mashups::Recipe recipe() const
    {
        return std::get<Mashups::Recipe>(Mashups::match(voice, base));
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

TEST_CASE("Only what is heard of each song is separated, with a little more of the voice", "[mashups]")
{
    Work work;
    const auto recipe = work.recipe();
    REQUIRE_FALSE(work.mashups->make(recipe));
    const auto &voice = recipe.parts.voice, &base = recipe.parts.backing;
    const auto rate = work.voice.analysis->sampleRate;
    CHECK(work.asked.at(work.base.mediaId) == SampleRange{base.startSample, base.endSample});
    // For the stretcher, on each side.
    CHECK(work.asked.at(work.voice.mediaId) == SampleRange{voice.startSample - rate / 4, voice.endSample + rate / 4});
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
