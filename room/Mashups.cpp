#include "Mashups.h"

#include "MashupJob.h"
#include "ProjectStems.h"
#include "QueueChanges.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <map>
#include <set>
#include <tuple>
#include <utility>

namespace deejai::room
{
namespace
{
constexpr std::size_t kShownPairs = 4;
// Small queues keep queue order within quality tiers; larger sets distribute candidates from start to end.
constexpr std::size_t kSpreadMinNeighbours = 6;
// Within this score margin in the same quality tier, prefer spreading pairs across the set (including the end).
constexpr double kScoreTie = 1.5;
constexpr std::size_t kMaxBridgeCache = 512;
// How many pairs that are not in a row are looked at for the ones to show. Not all of them have a place in the queue.
constexpr std::size_t kTriedPairs = 64;

// What the progress counts. A separation takes much longer than the rest, but the person should see the rest move too.
constexpr double kSeparationWork = 4, kBuildingWork = 1;
// The song plays on while the job makes the sound.
constexpr double kBuildSeconds = 10;
// How far from the end of its song the voice is looked for at first. Each time that nobody sings there, it is looked
// for twice as far, because separating takes longer the more there is of the song.
constexpr double kSearchSeconds = 48;
// The same when the person chose where it ends. The place is already known, so this is only enough for the longest one.
constexpr double kChosenSearchSeconds = 30;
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

// The point where the person wants the voice to end leaves no place for it.
std::string tooSoon(const std::string &voice)
{
    return "Até o ponto escolhido de “" + voice + "” não há " + std::to_string(mix::kMinMashupSeconds) +
           " segundos que sirvam para um mashup. Escolha um ponto mais adiante.";
}

std::string nobodySingsBefore(const std::string &voice)
{
    return "Ninguém canta em “" + voice +
           "” antes do ponto escolhido. Escolha um ponto mais adiante ou outra música para a voz.";
}

std::string alreadyMade(const std::string &voice, const std::string &base)
{
    if (!voice.empty() && !base.empty())
        return "Já existe um mashup com a voz de “" + voice + "” e a base de “" + base + "” na fila.";
    return "Já existe um mashup deste par na fila.";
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

// Whether the song has this point, in seconds of its file.
bool isInside(double seconds, const media::AudioAnalysis &song)
{
    return std::isfinite(seconds) && seconds > 0 && seconds * song.sampleRate < double(song.durationSamples) + 0.5;
}

// In the file of the song that gives the voice.
mix::BridgeLimits limitsIn(const media::AudioAnalysis &song, const MashupLimits &limits)
{
    mix::BridgeLimits found{{}, limits.isShort};
    if (limits.voiceEndSeconds)
        found.voiceUntil = std::llround(*limits.voiceEndSeconds * song.sampleRate);
    return found;
}

// The parts of a mashup that goes between these two songs, or why there are none, in words for the person. `heard` is
// what is separated of the first one. While that is nothing, any place will do. Later, a place outside it is only for
// when nobody sings in the others.
std::variant<mix::MashupSuggestion, std::string> partsBetween(const Mashups::Song &voice, const Mashups::Song &base,
                                                              const MashupGap &gap, const MashupLimits &limits = {},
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
    auto answer = mix::matchBridge(
        {voice.mediaId, &song}, {base.mediaId, base.analysis.get()},
        [&](const MashupExcerpt &sung) -> std::optional<double> {
            if (sung.startSample < gap.voiceFrom)
                return {};
            const auto wrong = cost(sung);
            if (sung.startSample >= gap.played)
                return wrong;
            wentBy = wentBy || (wrong && *wrong < kNotHeard);
            return {};
        },
        limitsIn(song, limits));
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
        return limits.voiceEndSeconds ? nobodySingsBefore(voice.name) : media::nobodySings(voice.name).message;
    if (!limits.voiceEndSeconds)
        return whyNot(refusal.obstacle, refusal.mediaId == base.mediaId ? base.name : voice.name);
    // Another point only helps when the two songs fit without this one.
    auto anywhere = partsBetween(voice, base, gap, {{}, limits.isShort}, heard);
    if (auto *reason = std::get_if<std::string>(&anywhere))
        return std::move(*reason);
    return tooSoon(voice.name);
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

// In the same step of undo that brings the song.
void enterQueue(JobSuccess &song, const Id &entry, const Id &after)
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
    song.commands.push_back(MoveInQueueCommand{entry, after, true});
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
    choice_->pairs = evaluateCached(songs, neighbours, made, true).shown;
    choice_->songs = std::move(songs);
    choice_->neighbours = std::move(neighbours);
    choice_->made = std::move(made);
}

Mashups::Evaluation Mashups::evaluateImpl(const std::vector<Song> &songs, const std::vector<Neighbours> &neighbours,
                                          const Made &made, bool includeNonNeighbors,
                                          std::map<BridgeKey, CachedBridge> &cache)
{
    std::map<Id, const Song *> songByEntry;
    for (const auto &song : songs)
        songByEntry.emplace(song.entry, &song);

    if (cache.size() > kMaxBridgeCache)
    {
        std::erase_if(cache, [](const auto &item) {
            return item.second.voiceAnalysis.expired() || item.second.baseAnalysis.expired();
        });
        if (cache.size() > kMaxBridgeCache)
            cache.clear();
    }

    struct Compatible
    {
        std::size_t index = 0;
        bool clashing = false;
        bool shifted = false;
        double score = 0;
        Mashup::Pair pair{};
    };

    Evaluation result;
    result.evaluations.reserve(neighbours.size());
    std::vector<Compatible> compatible;
    auto leftOut = made;

    const auto evaluatePair = [&](const Song &sung, const Song &played, const MashupGap &gap) -> BridgeResult {
        const BridgeKey key{sung.mediaId, played.mediaId, gap};
        if (const auto found = cache.find(key);
            found != cache.end() && found->second.voiceAnalysis.lock() == sung.analysis &&
            found->second.baseAnalysis.lock() == played.analysis && found->second.voiceName == sung.name &&
            found->second.baseName == played.name)
            return found->second.result;

        BridgeResult computed;
        if (!mix::voiceShift(*sung.analysis, *played.analysis))
            computed.reason = "As batidas ou os tons não permitem combinar estas músicas.";
        else
        {
            auto parts = partsBetween(sung, played, gap);
            if (auto *reason = std::get_if<std::string>(&parts))
                computed.reason = std::move(*reason);
            else
            {
                const auto &matched = std::get<mix::MashupSuggestion>(parts);
                computed.accepted = true;
                computed.clashing = mix::chordsClash(matched.reason);
                computed.shifted = matched.reason.voiceSemitones != 0;
                computed.score = matched.score;
                computed.reason = matched.reason.text;
            }
        }
        cache[key] = CachedBridge{sung.analysis, played.analysis, sung.name, played.name, computed};
        return computed;
    };

    for (std::size_t i = 0; i < neighbours.size(); ++i)
    {
        const auto &pair = neighbours[i];
        if (pair.unavailableStatus)
        {
            result.evaluations.push_back({pair.voice, pair.base, *pair.unavailableStatus, pair.unavailableReason});
            continue;
        }
        const auto sungIt = songByEntry.find(pair.voice);
        const auto playedIt = songByEntry.find(pair.base);
        if (sungIt == songByEntry.end() || !sungIt->second->analysis || playedIt == songByEntry.end() ||
            !playedIt->second->analysis)
        {
            result.evaluations.push_back({pair.voice, pair.base, PairEvaluation::Status::Pending, "Análise pendente."});
            continue;
        }
        const auto &sung = *sungIt->second;
        const auto &played = *playedIt->second;
        const std::pair media{sung.mediaId, played.mediaId};
        if (made.contains(media))
        {
            result.evaluations.push_back(
                {pair.voice, pair.base, PairEvaluation::Status::Refused, alreadyMade(sung.name, played.name)});
            continue;
        }
        leftOut.insert(media);
        const auto evaluated = evaluatePair(sung, played, pair.gap);
        if (evaluated.accepted)
        {
            result.evaluations.push_back({pair.voice, pair.base, PairEvaluation::Status::Accepted, evaluated.reason});
            compatible.push_back(
                {i, evaluated.clashing, evaluated.shifted, evaluated.score, {pair.voice, pair.base, evaluated.reason}});
        }
        else
        {
            result.evaluations.push_back({pair.voice, pair.base, PairEvaluation::Status::Refused, evaluated.reason});
        }
    }

    result.candidates.reserve(compatible.size());
    const bool spread = neighbours.size() >= kSpreadMinNeighbours;
    std::ranges::stable_sort(compatible, {}, [spread](const Compatible &candidate) {
        return std::tuple{candidate.clashing, candidate.shifted, spread ? -candidate.score : 0.0};
    });
    // First pick the best match. For comparable matches prefer the one furthest from any previous pick.
    // Only the leading suggestions need this ranking. The batch planner spaces the remaining pairs itself.
    std::vector<std::size_t> chosen;
    while (!compatible.empty() && spread && chosen.size() < kShownPairs)
    {
        auto best = compatible.begin();
        std::size_t farthest = 0;
        for (auto it = compatible.begin(); it != compatible.end(); ++it)
        {
            const auto &top = compatible.front();
            if (it->clashing != top.clashing || it->shifted != top.shifted || it->score + kScoreTie < top.score)
                break;
            auto distance = neighbours.size();
            for (const auto index : chosen)
                distance = std::min(distance, std::max(index, it->index) - std::min(index, it->index));
            if (distance > farthest)
            {
                best = it;
                farthest = distance;
            }
        }
        chosen.push_back(best->index);
        result.candidates.push_back(std::move(best->pair));
        compatible.erase(best);
    }
    for (auto &candidate : compatible)
        result.candidates.push_back(std::move(candidate.pair));

    const auto shownNeighbors = std::min(kShownPairs, result.candidates.size());
    result.shown.assign(result.candidates.begin(), result.candidates.begin() + std::ptrdiff_t(shownNeighbors));
    if (!includeNonNeighbors || result.shown.size() == kShownPairs)
        return result;

    std::vector<mix::MashupSong> analyzed;
    analyzed.reserve(songs.size());
    std::map<Id, std::vector<const Song *>> songsByMedia;
    for (const auto &song : songs)
    {
        // One that already played gives nothing.
        if (!song.analysis || (!song.place.leads && !song.place.follows))
            continue;
        songsByMedia[song.mediaId].push_back(&song);
        analyzed.push_back({song.mediaId, song.analysis.get()});
    }
    const auto songFor = [&](const Id &mediaId, bool Place::*role) -> const Song * {
        const auto &places = songsByMedia.at(mediaId);
        const auto found = std::ranges::find_if(places, [&](const Song *song) { return song->place.*role; });
        return found == places.end() ? nullptr : *found;
    };
    // The neighbours that did not go in would be refused, and they may be the best ones.
    for (const auto &pair : mix::suggestMashups(analyzed, kTriedPairs + leftOut.size()))
    {
        if (result.shown.size() == kShownPairs)
            break;
        if (leftOut.contains({pair.voice.mediaId, pair.backing.mediaId}))
            continue;
        const auto *sung = songFor(pair.voice.mediaId, &Place::leads);
        const auto *played = songFor(pair.backing.mediaId, &Place::follows);
        // Two songs that move together never come one right after the other.
        if (!sung || !played || (!sung->place.block.empty() && sung->place.block == played->place.block))
            continue;
        const auto found = evaluatePair(
            *sung, *played, {sung->place.gap.voiceFrom, played->place.gap.baseUntil, sung->place.gap.played});
        if (found.accepted)
            result.shown.push_back({sung->entry, played->entry, found.reason});
    }
    return result;
}

std::vector<Mashup::Pair> Mashups::pairs(const std::vector<Song> &songs, const std::vector<Neighbours> &neighbours,
                                         const Made &made)
{
    std::map<BridgeKey, CachedBridge> cache;
    return evaluateImpl(songs, neighbours, made, true, cache).shown;
}

Mashups::Evaluation Mashups::evaluateCached(const std::vector<Song> &songs, const std::vector<Neighbours> &neighbours,
                                            const Made &made, bool includeNonNeighbors) const
{
    auto evaluated = evaluateImpl(songs, neighbours, made, includeNonNeighbors, bridgeCache_);
    lastEvaluations_ = evaluated.evaluations;
    return evaluated;
}

std::variant<Mashups::Recipe, CommandError> Mashups::match(Song voice, Song base, const MashupGap &gap,
                                                           const MashupLimits &limits)
{
    if (limits.voiceEndSeconds && !isInside(*limits.voiceEndSeconds, *voice.analysis))
        return refused("O ponto escolhido para terminar o mashup fica fora de “" + voice.name + "”. Escolha outro.");
    auto parts = partsBetween(voice, base, gap, limits);
    if (auto *reason = std::get_if<std::string>(&parts))
        return refused(std::move(*reason));
    return Recipe{std::move(voice), std::move(base), std::get<mix::MashupSuggestion>(std::move(parts)), limits, gap};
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
    const double search = recipe.limits.voiceEndSeconds ? kChosenSearchSeconds : kSearchSeconds;
    making_ = Making{.recipe = std::move(recipe), .searchSeconds = search};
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
    const auto &[voice, base, parts, limits, known] = making_->recipe;
    const auto gap = gapOf(making_->recipe).value_or(known);
    std::vector<MashupExcerpt> places;
    std::int64_t last = 0;
    mix::matchBridge(
        {voice.mediaId, voice.analysis.get()}, {base.mediaId, base.analysis.get()},
        [&](const MashupExcerpt &sung) -> std::optional<double> {
            if (sung.startSample >= std::max(gap.voiceFrom, gap.played))
            {
                places.push_back(sung);
                last = std::max(last, sung.endSample);
            }
            return {};
        },
        limitsIn(*voice.analysis, limits));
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
    const auto &voice = making_->recipe.voice;
    const auto &parts = making_->recipe.parts;
    auto &[sung, played] = making_->separations;
    making_->before = progress();
    sung.work = played.work = 0;
    // Separating takes nearly all of the time, so only what is heard of each song (#537).
    if (!has(sung.stems.get(), readOf(parts.voice, *voice.analysis)))
        if (auto error = separate(0, media::withVoiceMargin(whereToListen(), voice.analysis->sampleRate)))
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
    refreshNames();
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
    return gapBetween_ ? gapBetween_(recipe.voice.entry, recipe.base.entry) : std::nullopt;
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
    auto parts = partsBetween(recipe.voice, recipe.base, *gap, recipe.limits, making_->separations[0].stems.get());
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
    const auto gap = gapOf(recipe);
    // Nothing to join any more, and the person did not ask for a song somewhere else in the queue (#595).
    if (!gap)
    {
        // What is between them may be another one of the same pair, which an undo brought back.
        auto why = whyRepeated_ ? whyRepeated_(recipe) : std::nullopt;
        return refuse(why ? *std::move(why) : cameApart(recipe.voice.name, recipe.base.name));
    }
    const auto &song = *recipe.voice.analysis;
    auto later = *gap;
    // Only a song that plays goes on meanwhile. One that is over has the largest number there.
    if (gap->played > 0 && gap->played < song.durationSamples)
        later.played += std::llround(kBuildSeconds * song.sampleRate);
    const auto *heard = making_->separations[0].stems.get();
    auto parts = partsBetween(recipe.voice, recipe.base, later, recipe.limits, heard);
    // The playback may be paused.
    if (std::holds_alternative<std::string>(parts))
        parts = partsBetween(recipe.voice, recipe.base, *gap, recipe.limits, heard);
    if (auto *reason = std::get_if<std::string>(&parts))
        return refuse(std::move(*reason));
    recipe.parts = std::get<mix::MashupSuggestion>(std::move(parts));
    if (auto error = separateMissing())
        return stop(Notice::Tone::Error, std::move(error->message));
    const bool isReady =
        std::ranges::all_of(making_->separations, [](const Separation &one) { return one.job.empty(); });
    return isReady ? build() : std::nullopt;
}

std::optional<Mashups::End> Mashups::build()
{
    const auto &voice = making_->recipe.voice, &base = making_->recipe.base;
    const auto &parts = making_->recipe.parts;
    const auto &[sung, played] = making_->separations;
    media::MashupOptions mashup;
    mashup.voice = {parts.voice.startSample, parts.voice.endSample, sung.stems, voice.name};
    mashup.backing = {parts.backing.startSample, parts.backing.endSample, played.stems, base.name};
    mashup.backingSongPath = tools_.files.find(base.path);
    mashup.voiceSpeed = parts.reason.voiceSpeed;
    mashup.voiceSemitones = parts.reason.voiceSemitones;
    // Each part goes on as loud as its song plays. In the file, and not in the volume of the track, because a track has
    // only one volume and a limit for it.
    mashup.volumes = media::MashupVolumes{voice.volumeDb, base.volumeDb};
    auto prepared = media::prepareMashupJob(
        std::move(mashup),
        {parts.voice, parts.backing, parts.reason.voiceSpeed, parts.reason.voiceSemitones, 0, 0, true}, tools_.render,
        bus_, tools_.files.directory());
    auto *job = std::get_if<JobDefinition>(&prepared);
    if (!job)
        return stop(Notice::Tone::Error, media::kMashupFailed);
    // Known before the job ends, for the notice.
    making_->entry = generateId();
    making_->building = job->id = generateId();
    // The song that plays is getting there, and the analysis of another one could take all the time that is left.
    job->urgent = true;
    job->beforeEdit = [this, alive = std::weak_ptr(alive_),
                       files = tools_.files](JobSuccess &song) -> std::optional<JobError> {
        if (!alive.expired())
            return place(song);
        // Nobody is left to say whether its two songs still are in a row.
        media::discardMashup(std::get<ImportMediaCommand>(song.commands.front()), files);
        return JobError{ErrorCode::SessionChanged, "job", media::kMashupFailed};
    };
    jobs_.start(std::move(*job));
    return {};
}

void Mashups::refreshNames()
{
    const auto project = bus_.snapshot();
    for (auto *song : {&making_->recipe.voice, &making_->recipe.base})
    {
        const auto entry = std::ranges::find(project.queue, song->entry, &QueueEntry::id);
        const auto media = std::ranges::find(project.media, song->mediaId, &MediaItem::id);
        if (entry != project.queue.end() && media != project.media.end())
            song->name = shownName(&*media, entry->fileName);
    }
}

std::optional<JobError> Mashups::place(JobSuccess &song)
{
    refreshNames();
    const auto &made = std::get<ImportMediaCommand>(song.commands.front());
    const auto &recipe = making_->recipe;
    // An undo may have brought back another one of the same pair meanwhile.
    auto why = whyRepeated_ ? whyRepeated_(recipe) : std::nullopt;
    const auto gap = gapOf(recipe);
    // They may have come apart while the file was being made.
    if (!why && !gap)
        why = cameApart(recipe.voice.name, recipe.base.name);
    if (!why && gap->played > made.mashup->voice.startSample)
        why = tooLate(recipe.voice.name);
    if (why)
    {
        media::discardMashup(made, tools_.files);
        return JobError{ErrorCode::InvalidTarget, "job", *std::move(why)};
    }
    // The file already has the volumes of the two songs.
    std::get<ImportResult>(song.result).gainDb = 0;
    enterQueue(song, making_->entry, recipe.voice.entry);
    return {};
}

std::string Mashups::bridgeNotice(const std::string &voice, const std::string &base)
{
    return "Mashup adicionado entre “" + voice + "” e “" + base + "”.";
}

Mashups::End Mashups::finish(const JobStatus &status)
{
    auto making = leave();
    if (status.state == JobState::Done)
        return {Notice::Tone::Success,
                bridgeNotice(making.recipe.voice.name, making.recipe.base.name), making.entry};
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
