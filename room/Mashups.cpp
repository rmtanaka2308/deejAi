#include "Mashups.h"

#include "MashupJob.h"
#include "ProjectStems.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <set>
#include <utility>

namespace deejai::room
{
namespace
{
constexpr std::size_t kShownPairs = 4;
// How many pairs of songs in a row to look into, to leave the ones whose notes clash for last.
constexpr std::size_t kTriedPairs = 2 * kShownPairs;

// What the progress counts. A separation takes much longer than the rest, but the person should see the rest move too.
constexpr double kSeparationWork = 4, kBuildingWork = 1;
// The song plays on while the job makes the sound.
constexpr double kBuildSeconds = 10;
// How far from the end of its song the voice of a bridge is looked for at first. Each time that nobody sings there, it
// is looked for twice as far, because separating takes longer the more there is of the song.
constexpr double kSearchSeconds = 48;
// In seconds without a voice: more than any part where somebody sings, so what was not separated yet comes last.
constexpr double kNotHeard = 1000;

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
    case NoPlace:
        return "“" + name + "” não tem um trecho que sirva para ligar as duas músicas.";
    case LengthsDiffer:
        break;
    }
    return "Não achamos trechos das duas músicas que durem o mesmo tempo.";
}

std::string tooLate(const std::string &voice)
{
    return "“" + voice + "” já passou do ponto em que o mashup entraria.";
}

std::string cameApart(const std::string &voice, const std::string &base)
{
    return "“" + voice + "” e “" + base + "” não estão mais em seguida. O mashup ficou fora da fila.";
}

// What the mashup reads of the song whose voice it has.
SampleRange readOf(const MashupExcerpt &sung, const media::AudioAnalysis &song)
{
    return media::withVoiceMargin({sung.startSample, sung.endSample}, song.sampleRate).within(song.durationSamples);
}

bool has(const media::CachedStems *stems, const SampleRange &part)
{
    return stems && stems->range().contains(part);
}

// The parts of a mashup that goes between these two songs, or why there are none, in words for the person. `heard` is
// what is separated of the first one. While that is nothing, any place will do. Later, a place outside it is only for
// when nobody sings in the others.
std::variant<mix::MashupSuggestion, std::string> partsBetween(const Mashups::Song &voice, const Mashups::Song &base,
                                                              const MashupGap &gap,
                                                              const media::CachedStems *heard = nullptr)
{
    const auto &song = *voice.analysis;
    bool wentBy = false;
    const auto cost = [&](const MashupExcerpt &sung) -> std::optional<double> {
        if (!heard)
            return 0;
        if (!has(heard, readOf(sung, song)))
            return kNotHeard;
        // Nobody could measure it. The mashup itself refuses a part where nobody sings.
        return heard->vocals.empty() ? 0 : mix::missingVoice(sung, heard->vocals, song);
    };
    auto answer = mix::matchBridge({voice.mediaId, &song}, {base.mediaId, base.analysis.get()},
                                   [&](const MashupExcerpt &sung) -> std::optional<double> {
                                       if (sung.startSample < gap.voiceFrom)
                                           return {};
                                       const auto wrong = cost(sung);
                                       if (sung.startSample >= gap.played)
                                           return wrong;
                                       wentBy = wentBy || (wrong && *wrong < kNotHeard);
                                       return {};
                                   });
    if (auto *parts = std::get_if<mix::MashupSuggestion>(&answer))
    {
        if (parts->backing.endSample <= gap.baseUntil)
            return std::move(*parts);
        return whyNot(mix::MashupObstacle::NoPlace, base.name);
    }
    const auto &refusal = std::get<mix::MashupRefusal>(answer);
    if (wentBy)
        return tooLate(voice.name);
    // Before the separation this song had a place.
    if (heard && refusal.obstacle == mix::MashupObstacle::NoPlace && refusal.mediaId == voice.mediaId)
        return media::nobodySings(voice.name).message;
    return whyNot(refusal.obstacle, refusal.mediaId == base.mediaId ? base.name : voice.name);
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

// In the same step of undo that brings the song: right after this one or at the end, where the person wants the ones
// that do not join two songs (ADR 0016).
void enterQueue(JobSuccess &song, const Id &entry, const std::optional<Id> &after = {})
{
    const auto &made = std::get<ImportMediaCommand>(song.commands.front());
    const auto media = made.id;
    auto fileName = made.title + ".wav";
    // In the name of a file they would look like a folder.
    std::ranges::replace(fileName, '/', '_');
    std::ranges::replace(fileName, '\\', '_');
    song.label = "Adicionar mashup";
    song.commands.push_back(AddToQueueCommand{entry, std::move(fileName)});
    song.commands.push_back(LinkQueueEntryCommand{entry, media});
    if (after)
        song.commands.push_back(MoveInQueueCommand{entry, after, true});
    else
        song.commands.push_back(SetQueueFixedCommand{entry, true});
}
} // namespace

Mashups::Mashups(MashupTools tools, JobManager &jobs, const CommandBus &bus, GapBetween gapBetween,
                 WhyRepeated whyRepeated)
    : tools_(std::move(tools)), jobs_(jobs), bus_(bus), gapBetween_(std::move(gapBetween)),
      whyRepeated_(std::move(whyRepeated))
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

void Mashups::offer(std::vector<Song> songs, std::vector<Neighbours> neighbours, Made made)
{
    if (!choice_ || (choice_->songs == songs && choice_->neighbours == neighbours && choice_->made == made))
        return;
    choice_->pairs = pairs(songs, neighbours, made);
    choice_->songs = std::move(songs);
    choice_->neighbours = std::move(neighbours);
    choice_->made = std::move(made);
}

std::vector<Mashup::Pair> Mashups::pairs(const std::vector<Song> &songs, const std::vector<Neighbours> &neighbours,
                                         const Made &made)
{
    struct Candidate
    {
        const Song &voice, &base;
        const MashupGap &gap;
        bool isShifted;
    };
    std::vector<Candidate> candidates;
    auto leftOut = made;
    for (const auto &[voice, base, gap] : neighbours)
    {
        const auto sung = std::ranges::find(songs, voice, &Song::entry);
        const auto played = std::ranges::find(songs, base, &Song::entry);
        if (sung == songs.end() || played == songs.end())
            continue;
        const std::pair media{sung->mediaId, played->mediaId};
        if (made.contains(media))
            continue;
        leftOut.insert(media);
        if (const auto shift = mix::voiceShift(*sung->analysis, *played->analysis))
            candidates.push_back({*sung, *played, gap, *shift != 0});
    }
    std::vector<Mashup::Pair> found, clashing;
    // Looking for the excerpts is what takes time, so only until there are enough pairs.
    for (const bool isShifted : {false, true})
        for (const auto &candidate : candidates)
        {
            if (candidate.isShifted != isShifted || found.size() == kShownPairs ||
                found.size() + clashing.size() == kTriedPairs)
                continue;
            const auto answer = match(candidate.voice, candidate.base, candidate.gap);
            if (const auto *recipe = std::get_if<Recipe>(&answer))
            {
                const auto &reason = recipe->parts.reason;
                (mix::chordsClash(reason) ? clashing : found)
                    .push_back({candidate.voice.entry, candidate.base.entry, reason.text});
            }
        }
    for (auto &pair : clashing)
        if (found.size() < kShownPairs)
            found.push_back(std::move(pair));
    if (found.size() == kShownPairs)
        return found;
    std::vector<mix::MashupSong> analyzed;
    for (const auto &song : songs)
        analyzed.push_back({song.mediaId, song.analysis.get()});
    const auto entryOf = [&](const Id &mediaId) { return std::ranges::find(songs, mediaId, &Song::mediaId)->entry; };
    // The neighbours that did not go in would be refused, and they may be the best ones.
    for (const auto &pair : mix::suggestMashups(analyzed, kShownPairs + leftOut.size()))
        if (found.size() < kShownPairs && !leftOut.contains({pair.voice.mediaId, pair.backing.mediaId}))
            found.push_back({entryOf(pair.voice.mediaId), entryOf(pair.backing.mediaId), pair.reason.text});
    return found;
}

std::variant<Mashups::Recipe, CommandError> Mashups::match(Song voice, Song base, const std::optional<MashupGap> &gap)
{
    if (gap)
    {
        auto parts = partsBetween(voice, base, *gap);
        if (auto *reason = std::get_if<std::string>(&parts))
            return refused(std::move(*reason));
        return Recipe{std::move(voice), std::move(base), std::get<mix::MashupSuggestion>(std::move(parts)), true};
    }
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
    making_ = Making{.recipe = std::move(recipe), .searchSeconds = kSearchSeconds};
    if (auto error = separateMissing())
    {
        // Also stops the first one, when it is the second that cannot start.
        leave();
        return error;
    }
    choice_.reset();
    return {};
}

SampleRange Mashups::whereToListen()
{
    const auto &[voice, base, parts, isBridge] = making_->recipe;
    const auto gap = gapOf(making_->recipe).value_or(MashupGap{});
    std::vector<MashupExcerpt> places;
    std::int64_t last = 0;
    mix::matchBridge({voice.mediaId, voice.analysis.get()}, {base.mediaId, base.analysis.get()},
                     [&](const MashupExcerpt &sung) -> std::optional<double> {
                         if (sung.startSample >= std::max(gap.voiceFrom, gap.played))
                         {
                             places.push_back(sung);
                             last = std::max(last, sung.endSample);
                         }
                         return {};
                     });
    const auto first = last - std::llround(making_->searchSeconds * voice.analysis->sampleRate);
    making_->searchSeconds *= 2;
    SampleRange where{parts.voice.startSample, parts.voice.endSample};
    for (const auto &place : places)
        if (place.startSample >= first)
            where = {std::min(where.startSample, place.startSample), std::max(where.endSample, place.endSample)};
    return where;
}

std::optional<CommandError> Mashups::separateMissing()
{
    const auto &[voice, base, parts, isBridge] = making_->recipe;
    auto &[sung, played] = making_->separations;
    making_->before = progress();
    sung.work = played.work = 0;
    // Separating takes nearly all of the time, so only what is heard of each song (#537).
    if (!has(sung.stems.get(), readOf(parts.voice, *voice.analysis)))
        if (auto error = separate(
                0, media::withVoiceMargin(isBridge ? whereToListen()
                                                   : SampleRange{parts.voice.startSample, parts.voice.endSample},
                                          voice.analysis->sampleRate)))
            return error;
    const SampleRange heard{parts.backing.startSample, parts.backing.endSample};
    return has(played.stems.get(), heard) ? std::nullopt : separate(1, heard);
}

std::optional<CommandError> Mashups::separate(std::size_t which, const SampleRange &part)
{
    const auto &song = which == 0 ? making_->recipe.voice : making_->recipe.base;
    auto &separation = making_->separations[which];
    separation.wanted = {song.mediaId, part};
    const auto others = jobs_.list();
    // Also for a song that is ready, because its files may have been deleted since. It takes a moment.
    const auto started = jobs_.start(separation.wanted);
    if (const auto *error = std::get_if<JobError>(&started))
        return CommandError{error->code, whyNotSeparated(*error, song.name)};
    separation.job = std::get<Id>(started);
    separation.own = std::ranges::find(others, separation.job, &JobStatus::id) == others.end();
    separation.work = tools_.stems(separation.wanted) ? 0 : kSeparationWork;
    separation.done = 0;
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
    const auto wanted = separation->wanted.part.value().within(song.analysis->durationSamples);
    auto stems = status.state == JobState::Done ? tools_.stems(separation->wanted) : nullptr;
    if (!has(stems.get(), wanted))
        return stop(Notice::Tone::Error, whyNotSeparated(status.error.value_or(JobError{}), song.name));
    separation->stems = std::move(stems);
    separation->job.clear();
    const bool isReady = std::ranges::all_of(separations, [](const Separation &one) { return one.job.empty(); });
    return isReady ? goOn() : std::nullopt;
}

std::optional<MashupGap> Mashups::gapOf(const Recipe &recipe) const
{
    return recipe.isBridge && gapBetween_ ? gapBetween_(recipe.voice.entry, recipe.base.entry) : std::nullopt;
}

std::optional<Mashups::End> Mashups::checkTime()
{
    // While the new song is being made, only its place in the end tells.
    if (!making_ || !making_->building.empty())
        return {};
    auto &recipe = making_->recipe;
    const auto gap = gapOf(recipe);
    if (!gap || gap->played <= recipe.parts.voice.startSample)
        return {};
    // There may still be another one further ahead.
    auto parts = partsBetween(recipe.voice, recipe.base, *gap, making_->separations[0].stems.get());
    if (auto *found = std::get_if<mix::MashupSuggestion>(&parts))
    {
        recipe.parts = std::move(*found);
        return {};
    }
    return refuse(std::get<std::string>(std::move(parts)));
}

std::optional<Mashups::End> Mashups::goOn()
{
    auto &recipe = making_->recipe;
    if (recipe.isBridge)
    {
        const auto found = gapOf(recipe);
        // Nothing to join any more, and the person did not ask for a song at the end of the queue (#595).
        if (!found)
        {
            // What is between them may be another one of the same pair, which an undo brought back.
            auto why = whyRepeated_ ? whyRepeated_(recipe) : std::nullopt;
            return refuse(why ? *std::move(why) : cameApart(recipe.voice.name, recipe.base.name));
        }
        const auto &gap = *found;
        const auto &song = *recipe.voice.analysis;
        auto later = gap;
        // Only a song that plays goes on meanwhile. One that is over has the largest number there.
        if (gap.played > 0 && gap.played < song.durationSamples)
            later.played += std::llround(kBuildSeconds * song.sampleRate);
        const auto *heard = making_->separations[0].stems.get();
        auto parts = partsBetween(recipe.voice, recipe.base, later, heard);
        // The playback may be paused.
        if (std::holds_alternative<std::string>(parts))
            parts = partsBetween(recipe.voice, recipe.base, gap, heard);
        if (auto *reason = std::get_if<std::string>(&parts))
            return refuse(std::move(*reason));
        recipe.parts = std::get<mix::MashupSuggestion>(std::move(parts));
    }
    if (auto error = separateMissing())
        return stop(Notice::Tone::Error, std::move(error->message));
    const bool isReady =
        std::ranges::all_of(making_->separations, [](const Separation &one) { return one.job.empty(); });
    return isReady ? build() : std::nullopt;
}

std::optional<Mashups::End> Mashups::build()
{
    const auto &[voice, base, parts, isBridge] = making_->recipe;
    const auto &[sung, played] = making_->separations;
    media::MashupOptions mashup;
    mashup.voice = {parts.voice.startSample, parts.voice.endSample, sung.stems, voice.name};
    mashup.backing = {parts.backing.startSample, parts.backing.endSample, played.stems, base.name};
    mashup.backingSongPath = tools_.files.find(base.path);
    mashup.voiceSpeed = parts.reason.voiceSpeed;
    mashup.voiceSemitones = parts.reason.voiceSemitones;
    // Each part goes on as loud as its song plays. In the file, and not in the volume of the track, because a track has
    // only one volume and a limit for it.
    if (isBridge)
        mashup.volumes = media::MashupVolumes{voice.volumeDb, base.volumeDb};
    auto prepared = media::prepareMashupJob(
        std::move(mashup),
        {parts.voice, parts.backing, parts.reason.voiceSpeed, parts.reason.voiceSemitones, 0, 0, isBridge},
        tools_.render, bus_, tools_.files.directory());
    auto *job = std::get_if<JobDefinition>(&prepared);
    if (!job)
        return stop(Notice::Tone::Error, media::kMashupFailed);
    // Known before the job ends, for the notice.
    making_->entry = generateId();
    making_->building = job->id = generateId();
    // The song that plays is getting there, and the analysis of another one could take all the time that is left.
    job->urgent = isBridge;
    job->beforeEdit = [this, alive = std::weak_ptr(alive_),
                       entry = making_->entry](JobSuccess &song) -> std::optional<JobError> {
        if (!alive.expired())
            return place(song);
        enterQueue(song, entry);
        return {};
    };
    jobs_.start(std::move(*job));
    return {};
}

std::optional<JobError> Mashups::place(JobSuccess &song)
{
    const auto &made = std::get<ImportMediaCommand>(song.commands.front());
    // An undo may have brought back another one of the same pair meanwhile.
    if (auto why = whyRepeated_ ? whyRepeated_(making_->recipe) : std::nullopt)
    {
        media::discardMashup(made, tools_.files);
        return JobError{ErrorCode::InvalidTarget, "job", *std::move(why)};
    }
    const auto gap = gapOf(making_->recipe);
    if (gap && gap->played > made.mashup->voice.startSample)
    {
        media::discardMashup(made, tools_.files);
        return JobError{ErrorCode::InvalidTarget, "job", tooLate(making_->recipe.voice.name)};
    }
    // They may have come apart while the file was being made.
    if (making_->recipe.isBridge && !gap)
    {
        media::discardMashup(made, tools_.files);
        return JobError{ErrorCode::InvalidTarget, "job",
                        cameApart(making_->recipe.voice.name, making_->recipe.base.name)};
    }
    // The file already has the volumes of the two songs.
    if (gap)
        std::get<ImportResult>(song.result).gainDb = 0;
    enterQueue(song, making_->entry, gap ? std::optional(making_->recipe.voice.entry) : std::nullopt);
    return {};
}

Mashups::End Mashups::finish(const JobStatus &status)
{
    auto making = leave();
    const auto &[voice, base, parts, isBridge] = making.recipe;
    if (status.state == JobState::Done)
        return {Notice::Tone::Success,
                isBridge ? "Mashup adicionado entre “" + voice.name + "” e “" + base.name + "”."
                         : "Mashup adicionado ao fim da fila.",
                making.entry};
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

Mashups::End Mashups::refuse(std::string reason)
{
    auto end = stop(Notice::Tone::Error, std::move(reason));
    end.again.reset();
    return end;
}

Mashups::Making Mashups::leave()
{
    // Cancelling announces the change, which may come back to jobChanged().
    auto making = *std::exchange(making_, std::nullopt);
    for (const auto &separation : making.separations)
        if (separation.own && !separation.job.empty())
            jobs_.cancel(separation.job);
    return making;
}

double Mashups::progress() const
{
    double all = kBuildingWork, done = kBuildingWork * making_->built;
    for (const auto &separation : making_->separations)
    {
        all += separation.work;
        done += separation.work * separation.done;
    }
    return std::lerp(making_->before, 1.0, done / all);
}

std::optional<Mashup> Mashups::state() const
{
    if (!making_)
        return choice_ ? std::optional(Mashup{Mashup::Step::Choosing, choice_->pairs}) : std::nullopt;
    Mashup now;
    now.step = making_->building.empty() ? Mashup::Step::Separating : Mashup::Step::Building;
    now.voice = making_->recipe.voice.name;
    now.base = making_->recipe.base.name;
    now.progress = std::floor(100 * progress()) / 100;
    return now;
}
} // namespace deejai::room
