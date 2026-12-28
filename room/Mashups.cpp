#include "Mashups.h"

#include "MashupJob.h"
#include "ProjectStems.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <utility>

namespace deejai::room
{
namespace
{
constexpr std::size_t kShownPairs = 4;

// What the progress counts. A separation takes much longer than the rest, but the person should see the rest move too.
constexpr double kSeparationWork = 4, kBuildingWork = 1;

CommandError refused(std::string reason)
{
    return {ErrorCode::InvalidTarget, std::move(reason)};
}

// `name` is of the song that the obstacle is about.
std::string whyNot(mix::MashupObstacle obstacle, const std::string &name)
{
    using enum mix::MashupObstacle;
    switch (obstacle)
    {
    case SameSong:
        return "Escolha duas músicas diferentes.";
    case NoSteadyBeat:
        return "Não dá para confiar nas batidas de “" + name + "”.";
    case NoKey:
        return "Não conseguimos descobrir o tom de “" + name + "”, então ela não pode entrar em um mashup.";
    case TooShort:
        return "“" + name + "” não tem " + std::to_string(mix::kMinMashupSeconds) +
               " segundos seguidos com batida firme.";
    case SpeedsTooFar:
        return "As velocidades são distantes, e as batidas brigariam.";
    case KeysClash:
        return "Os tons não combinam, e a voz soaria desafinada.";
    case LengthsDiffer:
    case NoPlace: // Only of a bridge, which nothing asks for yet.
        break;
    }
    return "Não achamos trechos das duas músicas que durem o mesmo tempo.";
}

std::string whyNotSeparated(const JobError &error, const std::string &name)
{
    // Its own words do not say which of the two songs it is.
    if (error.code == ErrorCode::NotFound)
        return "“" + name + "” não está mais no projeto.";
    if (error.code == ErrorCode::MediaUnreadable)
        return "Não foi possível ler o áudio de “" + name + "” no projeto. Adicione o arquivo de novo.";
    if (error.code == ErrorCode::MediaWriteFailed || error.code == ErrorCode::JobUnavailable ||
        error.message == media::kNoMemoryToSeparate)
        return error.message;
    return "Não foi possível separar as músicas.";
}

// At the end, where the person wants it (ADR 0016), in the same step of undo that brings the song.
void enterQueue(JobSuccess &song, const Id &entry)
{
    const auto media = std::get<ImportMediaCommand>(song.commands.front());
    auto fileName = media.title + ".wav";
    // In the name of a file they would look like a folder.
    std::ranges::replace(fileName, '/', '_');
    std::ranges::replace(fileName, '\\', '_');
    song.label = "Adicionar mashup";
    song.commands.push_back(AddToQueueCommand{entry, std::move(fileName)});
    song.commands.push_back(LinkQueueEntryCommand{entry, media.id});
    song.commands.push_back(SetQueueFixedCommand{entry, true});
}
} // namespace

Mashups::Mashups(MashupTools tools, JobManager &jobs, const CommandBus &bus)
    : tools_(std::move(tools)), jobs_(jobs), bus_(bus)
{
    if (const auto &project = tools_.files.directory(); !project.empty())
        media::removeUnfinishedMashups(project);
}

Mashups::~Mashups()
{
    if (making_)
        if (const auto building = leave().building; !building.empty())
            jobs_.cancel(building);
}

void Mashups::choose()
{
    if (!making_ && !choice_)
        choice_.emplace();
}

void Mashups::offer(std::vector<Song> songs)
{
    if (!choice_ || choice_->songs == songs)
        return;
    choice_->pairs = pairs(songs);
    choice_->songs = std::move(songs);
}

std::vector<Mashup::Pair> Mashups::pairs(const std::vector<Song> &songs)
{
    std::vector<mix::MashupSong> analyzed;
    for (const auto &song : songs)
        analyzed.push_back({song.mediaId, song.analysis.get()});
    const auto entryOf = [&](const Id &mediaId) { return std::ranges::find(songs, mediaId, &Song::mediaId)->entry; };
    std::vector<Mashup::Pair> found;
    for (const auto &pair : mix::suggestMashups(analyzed, kShownPairs))
        found.push_back({entryOf(pair.voice.mediaId), entryOf(pair.backing.mediaId), pair.reason.text});
    return found;
}

std::variant<Mashups::Recipe, CommandError> Mashups::match(Song voice, Song base)
{
    auto answer = mix::matchMashup({voice.mediaId, voice.analysis.get()}, {base.mediaId, base.analysis.get()});
    if (const auto *refusal = std::get_if<mix::MashupRefusal>(&answer))
        return refused(whyNot(refusal->obstacle, refusal->mediaId == base.mediaId ? base.name : voice.name));
    return Recipe{std::move(voice), std::move(base), std::get<mix::MashupSuggestion>(std::move(answer))};
}

std::optional<CommandError> Mashups::whyNotNow(bool replaces) const
{
    if (making_ && !replaces)
        return refused("Espere a separação terminar ou cancele para escolher outro par.");
    if (!tools_.stems)
        return CommandError{ErrorCode::JobUnavailable, "A Sala não faz mashups neste computador."};
    return {};
}

std::optional<CommandError> Mashups::make(Recipe recipe)
{
    if (auto error = whyNotNow())
        return error;
    making_ = Making{.recipe = std::move(recipe)};
    const auto heard = [](const mix::MashupExcerpt &part) { return SampleRange{part.startSample, part.endSample}; };
    const auto &parts = making_->recipe.parts;
    // Separating takes nearly all of the time, so only what is heard of each song (#537).
    const std::array wanted{
        StemJob{parts.voice.mediaId,
                media::withVoiceMargin(heard(parts.voice), making_->recipe.voice.analysis->sampleRate)},
        StemJob{parts.backing.mediaId, heard(parts.backing)}};
    for (std::size_t i = 0; i < making_->separations.size(); ++i)
    {
        const auto song = i == 0 ? making_->recipe.voice : making_->recipe.base;
        const auto others = jobs_.list();
        // Also for a song that is ready, because its files may have been deleted since. It takes a moment.
        const auto started = jobs_.start(wanted[i]);
        if (const auto *error = std::get_if<JobError>(&started))
        {
            // Also stops the first one, when it is the second that cannot start.
            leave();
            return CommandError{error->code, whyNotSeparated(*error, song.name)};
        }
        const auto &job = std::get<Id>(started);
        making_->separations[i] = {.wanted = wanted[i],
                                   .job = job,
                                   .own = std::ranges::find(others, job, &JobStatus::id) == others.end(),
                                   .work = tools_.stems(wanted[i]) ? 0 : kSeparationWork};
    }
    choice_.reset();
    return {};
}

std::optional<Mashups::End> Mashups::cancel()
{
    choice_.reset();
    if (!making_)
        return {};
    if (making_->building.empty())
        return stop(Notice::Tone::Info, "Separação cancelada");
    making_->stopping = true;
    // It may end during the call.
    jobs_.cancel(Id(making_->building));
    return {};
}

std::optional<Mashups::End> Mashups::jobChanged(const JobStatus &status)
{
    if (!making_)
        return {};
    if (status.id == making_->building)
    {
        making_->built = std::max(making_->built, status.progress.value_or(0));
        return status.finished() ? std::optional(finish(status)) : std::nullopt;
    }
    auto &separations = making_->separations;
    const auto separation = std::ranges::find(separations, status.id, &Separation::job);
    if (separation == separations.end())
        return {};
    separation->done = std::max(separation->done, status.progress.value_or(0));
    if (!status.finished())
        return {};
    if (status.state == JobState::Cancelled)
        return stop(Notice::Tone::Info, "Separação cancelada");
    const auto &song = separation == separations.begin() ? making_->recipe.voice : making_->recipe.base;
    if (status.state == JobState::Done)
        separation->stems = tools_.stems(separation->wanted);
    if (!separation->stems)
        return stop(Notice::Tone::Error, whyNotSeparated(status.error.value_or(JobError{}), song.name));
    const bool isReady = std::ranges::all_of(separations, [](const Separation &one) { return one.stems != nullptr; });
    return isReady ? build() : std::nullopt;
}

std::optional<Mashups::End> Mashups::build()
{
    const auto &[voice, base, parts] = making_->recipe;
    const auto &[sung, played] = making_->separations;
    media::MashupOptions mashup;
    mashup.voice = {parts.voice.startSample, parts.voice.endSample, sung.stems, voice.name};
    mashup.backing = {parts.backing.startSample, parts.backing.endSample, played.stems, base.name};
    mashup.backingSongPath = tools_.files.find(base.path);
    mashup.voiceSpeed = parts.reason.voiceSpeed;
    mashup.voiceSemitones = parts.reason.voiceSemitones;
    auto prepared = media::prepareMashupJob(
        std::move(mashup), {parts.voice, parts.backing, parts.reason.voiceSpeed, parts.reason.voiceSemitones},
        tools_.render, bus_, tools_.files.directory());
    auto *job = std::get_if<JobDefinition>(&prepared);
    if (!job)
        return stop(Notice::Tone::Error, media::kMashupFailed);
    // Known before the job ends, for the notice.
    making_->entry = generateId();
    making_->building = job->id = generateId();
    job->run = [make = std::move(job->run), entry = making_->entry](JobContext &context) {
        auto outcome = make(context);
        if (auto *song = std::get_if<JobSuccess>(&outcome))
            enterQueue(*song, entry);
        return outcome;
    };
    jobs_.start(std::move(*job));
    return {};
}

Mashups::End Mashups::finish(const JobStatus &status)
{
    auto making = leave();
    if (status.state == JobState::Done)
        return {Notice::Tone::Success, "Mashup adicionado ao fim da fila.", making.entry};
    if (status.state == JobState::Cancelled)
        return {Notice::Tone::Info, "Mashup cancelado", {}, std::move(making.recipe)};
    const auto error = status.error.value_or(JobError{});
    if (error.code == ErrorCode::InvalidTarget)
        return {Notice::Tone::Error, error.message};
    const bool isForPerson = error.code == ErrorCode::MediaWriteFailed || error.code == ErrorCode::MediaUnreadable;
    return {Notice::Tone::Error, isForPerson ? error.message : media::kMashupFailed, {}, std::move(making.recipe)};
}

Mashups::End Mashups::stop(Notice::Tone tone, std::string text)
{
    return {tone, std::move(text), {}, leave().recipe};
}

Mashups::Making Mashups::leave()
{
    // Cancelling announces the change, which may come back to jobChanged().
    auto making = *std::exchange(making_, std::nullopt);
    for (const auto &separation : making.separations)
        if (separation.own)
            jobs_.cancel(separation.job);
    return making;
}

std::optional<Mashup> Mashups::state() const
{
    if (!making_)
        return choice_ ? std::optional(Mashup{Mashup::Step::Choosing, choice_->pairs}) : std::nullopt;
    double all = kBuildingWork, done = kBuildingWork * making_->built;
    for (const auto &separation : making_->separations)
    {
        all += separation.work;
        done += separation.work * separation.done;
    }
    Mashup now;
    now.step = making_->building.empty() ? Mashup::Step::Separating : Mashup::Step::Building;
    now.voice = making_->recipe.voice.name;
    now.base = making_->recipe.base.name;
    now.progress = std::floor(100 * done / all) / 100;
    return now;
}
} // namespace deejai::room
