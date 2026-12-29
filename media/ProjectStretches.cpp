#include "ProjectStretches.h"
#include "PlatformFile.h"

#include <algorithm>
#include <system_error>
#include <tuple>

namespace deejai::media
{
namespace
{
namespace fs = std::filesystem;

// Besides the songs that are playing. ADR 0009 prepares two ahead, so that a change of plans never stops the music.
constexpr int kAlwaysReady = 2;
// When the queue changes, the Sala puts the mix together again in several steps, and a speed may leave the project and
// come back. For this many calls of update(), about 2 s, a file that is ready stays and no distant song gets a new one.
constexpr int kSettling = 8;
// What WavWriter puts before the audio.
constexpr std::uint64_t kHeaderBytes = 80;
constexpr double kFarAway = 1e15;

JobError jobError(StretchErrorCode code)
{
    switch (code)
    {
    case StretchErrorCode::FileNotFoundOrAccess:
    case StretchErrorCode::UnsupportedFormat:
    case StretchErrorCode::SampleRateMismatch:
    case StretchErrorCode::CorruptedData:
    case StretchErrorCode::SourceChanged:
        return {ErrorCode::MediaUnreadable, "job.mediaId",
                "Não foi possível ler o áudio desta música no projeto. Importe o arquivo de novo."};
    case StretchErrorCode::OutputAlreadyExists:
    case StretchErrorCode::WriteFailed:
        return {ErrorCode::MediaWriteFailed, "job",
                "Não foi possível guardar a música na nova velocidade. Libere espaço no disco e tente de novo."};
    case StretchErrorCode::InvalidArgument:
    case StretchErrorCode::RatioOutOfRange:
    case StretchErrorCode::PitchOutOfRange:
    case StretchErrorCode::StemsMissing:
    case StretchErrorCode::StemsUnreadable:
    case StretchErrorCode::NoMemory:
    case StretchErrorCode::InternalError:
        break;
    }
    return {ErrorCode::InternalError, "job", "Algo deu errado ao preparar a música na nova velocidade. Tente de novo."};
}
} // namespace

std::optional<std::int64_t> ProjectStretches::Entry::nextStart(std::int64_t sample) const
{
    std::optional<std::int64_t> start;
    for (const auto &place : places)
        if (place.end > sample)
            start = std::min(start.value_or(place.start), place.start);
    return start;
}

ProjectStretches::ProjectStretches(JobManager &jobs, const CommandBus &bus, Options options)
    : jobs_(jobs), bus_(bus), options_(std::move(options))
{
}

ProjectStretches::~ProjectStretches()
{
    // Cancelling announces the change, which may come back to jobChanged().
    auto songs = std::exchange(songs_, {});
    for (auto &[song, entry] : songs)
        cancel(entry);
}

void ProjectStretches::cancel(Entry &entry)
{
    entry.found.reset();
    entry.running = entry.stopping = false;
    if (const auto id = std::exchange(entry.jobId, {}); !id.empty())
        jobs_.cancel(id);
}

void ProjectStretches::readProject()
{
    // Copying the project is expensive, and most of the time nothing changed.
    if (revision_ == bus_.revision())
        return;
    revision_ = bus_.revision();
    const auto project = bus_.snapshot();
    sampleRate_ = project.sampleRate;
    hasQueue_ = !project.queue.empty();
    for (auto &[song, entry] : songs_)
        entry.places.clear();
    for (const auto &track : project.tracks)
        for (const auto &clip : track.clips)
        {
            const auto media = std::ranges::find(project.media, clip.mediaId, &MediaItem::id);
            if (clip.speed == 1.0 || media == project.media.end())
                continue;
            auto &entry = songs_[{clip.mediaId, clip.speed}];
            entry.wav = options_.projectDirectory.find(media->path);
            const auto frames = heardRange(0, media->durationSamples, clip.speed).end;
            entry.bytes = kHeaderBytes + static_cast<std::uint64_t>(frames) * 2 * sizeof(float);
            // The project accepts any beat, even one that no integer can count in samples.
            const auto start = static_cast<std::int64_t>(
                std::min(startSample(clip.startBeat, project.sampleRate, project.tempo.bpm), kFarAway));
            entry.places.push_back({start, start + heardRange(clip).length()});
        }
    for (auto it = songs_.begin(); it != songs_.end();)
    {
        // The engine already has the project without it, so there is nothing to tell it.
        if (!it->second.places.empty() || it->second.file)
        {
            // Nobody waits for what is left of its work.
            if (it->second.places.empty())
                cancel(it->second);
            ++it;
            continue;
        }
        auto gone = std::move(it->second);
        it = songs_.erase(it);
        cancel(gone);
    }
}

std::vector<ProjectStretches::Song> ProjectStretches::songsToHold(std::int64_t sample) const
{
    std::vector<std::tuple<std::int64_t, Song, std::uint64_t>> ahead;
    for (const auto &[song, entry] : songs_)
        if (const auto start = entry.nextStart(sample))
            ahead.emplace_back(*start, song, entry.bytes);
    std::ranges::sort(ahead);
    std::vector<Song> hold;
    std::uint64_t total = 0;
    int next = 0;
    for (const auto &[start, song, bytes] : ahead)
    {
        total += bytes;
        if (start > sample && ++next > kAlwaysReady && total > options_.maxCacheBytes)
            break;
        hold.push_back(song);
    }
    return hold;
}

void ProjectStretches::letGoOfAbsent(const std::vector<Song> &hold)
{
    std::uint64_t total = 0;
    for (const auto &song : hold)
        total += songs_.at(song).bytes;
    std::erase_if(songs_, [&](auto &item) {
        auto &entry = item.second;
        if (!entry.places.empty())
        {
            entry.absent = 0;
            return false;
        }
        // A file that is held cannot leave the cache, so together they never go over its limit.
        total += entry.bytes;
        return ++entry.absent > kSettling || total > options_.maxCacheBytes;
    });
}

bool ProjectStretches::isOrderSettled()
{
    const auto jobs = jobs_.list();
    const bool isBusy =
        hasQueue_ && std::ranges::any_of(jobs, [](const JobStatus &job) {
            return !job.finished() && (job.kind == JobKind::ImportMedia || job.kind == JobKind::AnalyzeMedia);
        });
    calm_ = isBusy ? 0 : std::min(calm_ + 1, kSettling);
    return !hasQueue_ || calm_ == kSettling;
}

JobDefinition ProjectStretches::define(const Song &song, Entry &entry, bool automatic)
{
    cancel(entry);
    JobDefinition job;
    job.kind = JobKind::StretchMedia;
    job.subject = JobSubject{song.first, song.second};
    job.background = job.urgent = true;
    job.canStartOver = !entry.gaveWay;
    job.automatic = automatic;
    job.id = entry.jobId = generateId();
    entry.found = std::make_shared<File>();
    entry.gaveUp = false;
    const auto cache = options_.cacheDirectory.empty() ? options_.projectDirectory.directory() / "cache" / "velocidade"
                                                       : options_.cacheDirectory;
    // It may outlive this object, so it only has copies. The file goes from hand to hand without a moment in which
    // nobody has it, or the cache could delete it.
    job.run = [song, found = entry.found, wav = entry.wav, rate = sampleRate_, cache, limit = options_.maxCacheBytes,
               stretch = options_.stretch](JobContext &context) -> JobOutcome {
        StretchCacheOptions request;
        request.sourcePath = wav;
        request.cacheDirectory = cache;
        request.speedRatio = song.second;
        request.projectSampleRate = rate;
        request.maxCacheBytes = limit;
        request.onProgress = [&](double fraction) { context.setProgress(fraction); };
        request.isCancelled = [&] { return context.cancelRequested(); };
        auto result = stretch(request);
        if (result.status == StretchStatus::Cancelled)
            return JobCancelled{};
        if (result.status == StretchStatus::Error)
            return jobError(result.error->code);
        *found = std::move(result.file);
        return JobSuccess{StretchJobResult{song.first, song.second}, {}, {}};
    };
    return job;
}

void ProjectStretches::update(std::int64_t sample)
{
    for (auto &[song, entry] : songs_)
        entry.settled = true;
    readProject();

    const auto hold = songsToHold(sample);
    letGoOfAbsent(hold);
    for (auto &[song, entry] : songs_)
    {
        if (entry.places.empty() || std::ranges::find(hold, song) != hold.end())
            continue;
        // What is half done and will still be heard is not wasted: it waits for its turn in the cache.
        if (!entry.running || !entry.nextStart(sample))
            cancel(entry);
        changed_ |= std::exchange(entry.file, nullptr) != nullptr;
    }

    // Someone may have deleted a file. Only one each time, because it asks the disk.
    if (!hold.empty())
    {
        const auto &song = hold[checks_++ % hold.size()];
        auto &entry = songs_.at(song);
        std::error_code error;
        // The engine may still be playing it, so it is not taken back.
        if (entry.file && entry.jobId.empty() && !entry.gaveUp &&
            fs::status(detail::toNativeLongPath(entry.file->path), error).type() == fs::file_type::not_found)
            jobs_.start(define(song, entry, true));
    }

    const bool isSettled = isOrderSettled();
    std::vector<Id> order;
    std::vector<Song> needed;
    std::size_t neededJobs = 0;
    int next = 0;
    for (const auto &song : hold)
    {
        auto &entry = songs_.at(song);
        // They are in the order in which they play.
        if (entry.nextStart(sample) > sample)
            ++next;
        if (!entry.file && entry.jobId.empty() && entry.settled && !entry.gaveUp && (isSettled || next <= kAlwaysReady))
            jobs_.start(define(song, entry, true));
        if (next <= 1)
            needed.push_back(song);
        if (entry.jobId.empty())
            continue;
        order.push_back(entry.jobId);
        neededJobs += next <= 1 ? 1 : 0;
    }
    // A next song that is there for only a moment stops nothing.
    const bool isSame = needed == needed_;
    needed_ = std::move(needed);
    jobs_.runFirst(order, isSame ? neededJobs : 0);

    if (std::exchange(changed_, false) && options_.onChange)
        options_.onChange();
}

std::shared_ptr<const CachedStretch> ProjectStretches::find(const Id &mediaId, double speed) const
{
    const auto it = songs_.find({mediaId, speed});
    return it == songs_.end() ? nullptr : it->second.file;
}

JobManager::Preparation ProjectStretches::prepare(const StretchJob &request)
{
    readProject();
    // The grid of the model, in case the speed was written by hand.
    const Song song{request.mediaId, quantizeDouble(request.speed)};
    if (const auto it = songs_.find(song); it != songs_.end() && !it->second.places.empty())
    {
        auto &entry = it->second;
        if (!entry.jobId.empty() && !entry.stopping)
            return entry.jobId;
        return define(song, entry, false);
    }
    const auto project = bus_.snapshot();
    if (std::ranges::find(project.media, song.first, &MediaItem::id) == project.media.end())
        return JobError{ErrorCode::NotFound, "job.mediaId", "Esta música não está no projeto."};
    return JobError{ErrorCode::NotFound, "job.speed", "Nenhum trecho do projeto toca esta música nesta velocidade."};
}

void ProjectStretches::jobChanged(const JobStatus &status)
{
    if (status.kind != JobKind::StretchMedia)
        return;
    const auto it = std::ranges::find_if(songs_, [&](const auto &item) { return item.second.jobId == status.id; });
    if (it == songs_.end())
        return;
    auto &entry = it->second;
    entry.gaveWay |= entry.running && status.state == JobState::Queued;
    entry.running = status.state == JobState::Running;
    entry.stopping = !status.cancellable;
    if (!status.finished())
        return;
    entry.jobId.clear();
    const auto found = std::exchange(entry.found, nullptr);
    if (status.state != JobState::Done)
    {
        entry.gaveUp = true;
        return;
    }
    entry.gaveWay = false;
    entry.file = std::move(*found);
    changed_ = true;
}
} // namespace deejai::media
