#include "ProjectAnalyses.h"
#include "ClipTime.h"
#include "PlatformFile.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <iterator>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace deejai::media
{
namespace
{
JobError jobError(AnalyzeErrorCode code)
{
    switch (code)
    {
    case AnalyzeErrorCode::ModelUnavailable:
        return {ErrorCode::AnalysisUnavailable, "job",
                "A análise de músicas não está funcionando. Instale o deejAi de novo."};
    case AnalyzeErrorCode::FileNotFoundOrAccess:
    case AnalyzeErrorCode::InvalidAudio:
        return {ErrorCode::MediaUnreadable, "job.mediaId",
                "Não foi possível ler o áudio desta música no projeto. Importe o arquivo de novo."};
    case AnalyzeErrorCode::InvalidArgument:
    case AnalyzeErrorCode::InternalError:
        break;
    }
    return {ErrorCode::InternalError, "job", "Algo deu errado ao analisar a música. Tente de novo."};
}

const char *patternName(BeatPattern pattern)
{
    switch (pattern)
    {
    case BeatPattern::Steady:
        return "steady";
    case BeatPattern::TempoChanges:
        return "tempo_changes";
    case BeatPattern::LongGap:
        return "long_gap";
    case BeatPattern::NoClearBeat:
        return "no_clear_beat";
    }
    throw std::logic_error("Unmapped beat pattern");
}

SongAnalyses::Key describe(MusicalKey key)
{
    constexpr std::array tonics{"C", "C#", "D", "D#", "E", "F", "F#", "G", "G#", "A", "A#", "B"};
    SongAnalyses::Key result{tonics.at(static_cast<std::size_t>(key.tonic)),
                             key.mode == Mode::Major ? "major" : "minor",
                             std::string(camelot(key)),
                             {},
                             {}};
    for (std::size_t tonic = 0; tonic < tonics.size(); ++tonic)
        for (const auto mode : {Mode::Major, Mode::Minor})
            if (const MusicalKey other{static_cast<PitchClass>(tonic), mode}; keysCompatible(key, other))
                result.matches.emplace_back(camelot(other));
    // By number: 9A comes before 10A.
    std::ranges::sort(result.matches, {}, [](const std::string &code) { return std::pair(code.size(), code); });
    return result;
}

SongAnalyses::Detail cut(const AudioAnalysis &analysis, const SongAnalyses::Range &range)
{
    const auto inside = [&](std::int64_t start) { return start >= range.startSample && start < range.endSample; };
    const auto positions = [&](const std::vector<std::int64_t> &values) {
        std::vector<std::int64_t> result;
        std::ranges::copy_if(values, std::back_inserter(result), inside);
        return result;
    };
    const auto blocks = [&](const std::vector<BeatBlock> &values) {
        std::vector<SongAnalyses::Block> result;
        for (const auto &block : values)
            if (inside(block.startSample))
                result.emplace_back(block.startSample, block.endSample);
        return result;
    };
    SongAnalyses::Detail detail{positions(analysis.beats.beats), positions(analysis.beats.downbeats),
                                blocks(analysis.grid.blocks8),   blocks(analysis.grid.blocks16),
                                blocks(analysis.grid.blocks32),  {}};
    for (const auto &point : analysis.keyEnergy.energy)
        if (inside(point.startSample))
            detail.energy.emplace_back(point.startSample, point.rmsDbfs);
    return detail;
}
} // namespace

SongAnalyses::Summary detail::summarize(const AudioAnalysis &analysis)
{
    SongAnalyses::Summary summary;
    summary.sampleRate = analysis.sampleRate;
    summary.durationSamples = analysis.durationSamples;
    if (analysis.beats.bpm > 0)
        summary.bpm = analysis.beats.bpm;
    summary.beatsPerBar = analysis.grid.beatsPerBar;
    summary.beatPattern = patternName(analysis.grid.confidence.pattern);
    summary.steadyShare = analysis.grid.confidence.steadyShare;
    if (const auto &key = analysis.keyEnergy.key)
    {
        summary.key = describe(*key);
        summary.key->agreement = analysis.keyEnergy.sectionAgreement;
    }
    return summary;
}

ProjectAnalyses::ProjectAnalyses(JobManager &jobs, const CommandBus &bus, const ProjectFolder &files,
                                 std::filesystem::path modelPath, Analyze analyze)
    : jobs_(jobs), bus_(bus), files_(files), modelPath_(std::move(modelPath)), analyze_(std::move(analyze)),
      spectra_(jobs, bus, files)
{
    const auto project = bus_.snapshot();
    for (const auto &media : project.media)
        jobs_.start(define(media, true));
}

ProjectAnalyses::~ProjectAnalyses()
{
    // Cancelling announces the change, which may come back to jobChanged().
    spectra_.stop();
    for (const auto &[mediaId, song] : std::exchange(songs_, {}))
        if (!song.jobId.empty())
            jobs_.cancel(song.jobId);
}

JobDefinition ProjectAnalyses::define(const MediaItem &media, bool automatic)
{
    auto found = std::make_shared<AudioAnalysis>();
    JobDefinition job;
    job.kind = JobKind::AnalyzeMedia;
    job.background = job.canStartOver = true;
    job.automatic = automatic;
    job.id = generateId();
    // Every file that this leaves behind is a whole cache entry, so cancelling is fine at any moment.
    job.run = [found, mediaId = media.id, wav = files_.find(media.path),
               cache = files_.directory() / "cache" / "analise", model = modelPath_,
               analyze = analyze_](JobContext &context) -> JobOutcome {
        auto result = analyze(
            {wav,
             cache,
             model,
             {[&](double fraction) { context.setProgress(fraction); }, [&] { return context.cancelRequested(); }}});
        if (result.status == AnalyzeStatus::Cancelled)
            return JobCancelled{};
        if (result.status == AnalyzeStatus::Error)
            return jobError(result.error->code);
        *found = std::move(*result.analysis);
        return JobSuccess{AnalyzeJobResult{mediaId}, {}, {}};
    };
    auto &song = songs_[media.id];
    const auto last = std::exchange(song.jobId, job.id);
    song.found = std::move(found);
    song.asked = !automatic;
    // Nobody waits for it anymore, and it could hold the only thread of the analyses for seconds. Cancelling announces
    // the change, which may come back to jobChanged().
    if (!last.empty())
        jobs_.cancel(last);
    return job;
}

JobManager::Preparation ProjectAnalyses::prepare(const AnalyzeJob &request)
{
    const auto project = bus_.snapshot();
    const auto media = std::ranges::find(project.media, request.mediaId, &MediaItem::id);
    if (media == project.media.end())
        return JobError{ErrorCode::NotFound, "job.mediaId", "Esta música não está no projeto."};
    return define(*media, false);
}

void ProjectAnalyses::jobChanged(const JobStatus &status)
{
    if (!status.finished())
        return;
    spectra_.jobChanged(status);
    if (const auto *imported = status.result ? std::get_if<ImportResult>(&*status.result) : nullptr)
    {
        const auto project = bus_.snapshot();
        const auto media = std::ranges::find(project.media, imported->mediaId, &MediaItem::id);
        if (media != project.media.end())
            jobs_.start(define(*media, true));
        return;
    }
    const auto it = std::ranges::find_if(songs_, [&](const auto &item) { return item.second.jobId == status.id; });
    if (it == songs_.end())
        return;
    auto &song = it->second;
    song.jobId.clear();
    // A cancelled analysis says nothing new about the song.
    if (status.state != JobState::Cancelled)
    {
        song.analysis = status.state == JobState::Done ? std::move(song.found) : nullptr;
        song.error = status.error;
    }
    song.found.reset();
}

void ProjectAnalyses::readQueue()
{
    // Copying the project is expensive, and most of the time nothing changed.
    if (revision_ == bus_.revision())
        return;
    revision_ = bus_.revision();
    queue_.clear();
    const auto project = bus_.snapshot();
    std::map<Id, const Clip *> clips;
    for (const auto &track : project.tracks)
        for (const auto &clip : track.clips)
            clips.emplace(clip.id, &clip);
    for (const auto &entry : project.queue)
    {
        if (!entry.mediaId)
            continue;
        Place place{*entry.mediaId};
        if (const auto clip = entry.clipId ? clips.find(*entry.clipId) : clips.end(); clip != clips.end())
        {
            // The project accepts any beat, even one that no integer can count in samples.
            constexpr double farAway = 1e15;
            place.start = static_cast<std::int64_t>(
                std::min(startSample(clip->second->startBeat, project.sampleRate, project.tempo.bpm), farAway));
            place.end = place.start + heardRange(*clip->second).length();
        }
        queue_.push_back(std::move(place));
    }
}

void ProjectAnalyses::update(std::int64_t sample)
{
    readQueue();
    std::vector<Id> needed, first, asked, rest;
    bool isNextKnown = false;
    for (const auto &place : queue_)
    {
        if (place.end <= sample)
            continue;
        const bool isNeeded = !isNextKnown;
        isNextKnown = isNextKnown || place.start > sample;
        if (isNeeded)
            needed.push_back(place.mediaId);
        if (const auto song = songs_.find(place.mediaId); song != songs_.end() && !song->second.jobId.empty())
            (isNeeded ? first : rest).push_back(song->second.jobId);
    }
    for (const auto &[mediaId, song] : songs_)
        if (song.asked && !song.jobId.empty() && std::ranges::find(first, song.jobId) == first.end())
            asked.push_back(song.jobId);
    const bool isSame = needed == needed_;
    needed_ = std::move(needed);
    const auto count = isSame ? first.size() : 0;
    // The first place of a job is the one that counts.
    first.insert(first.end(), asked.begin(), asked.end());
    first.insert(first.end(), rest.begin(), rest.end());
    if (!first.empty())
        jobs_.runFirst(first, count);
}

std::shared_ptr<const AudioAnalysis> ProjectAnalyses::find(const Id &mediaId) const
{
    const auto it = songs_.find(mediaId);
    return it == songs_.end() ? nullptr : it->second.analysis;
}

SongAnalyses::Status ProjectAnalyses::read(const Id &mediaId, const std::optional<Range> &range) const
{
    Status status;
    const auto it = songs_.find(mediaId);
    if (it == songs_.end())
        return status;
    const auto &song = it->second;
    if (!song.jobId.empty())
    {
        status.state = State::Pending;
        status.jobId = song.jobId;
    }
    else if (song.analysis)
    {
        status.state = State::Ready;
        status.summary = detail::summarize(*song.analysis);
        if (range)
            status.detail = cut(*song.analysis, *range);
    }
    else if (song.error)
    {
        status.state = State::Failed;
        status.error = song.error;
    }
    return status;
}

SongAnalyses::Spectrum ProjectAnalyses::readSpectrum(const Id &mediaId, const Range &range)
{
    return spectra_.read(mediaId, range);
}
} // namespace deejai::media
