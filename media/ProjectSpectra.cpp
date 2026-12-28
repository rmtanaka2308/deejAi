#include "ProjectSpectra.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <utility>

namespace deejai::media
{
namespace
{
// The name comes from the original file, whose hash the project already has, so that finding the levels does not read
// the whole song. Empty when the project has no such hash: it may come from another program, and must not choose
// where files are written.
std::filesystem::path cacheName(const MediaItem &media, int sampleRate)
{
    constexpr std::string_view prefix = "sha256:";
    const auto isDigit = [](char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); };
    if (!media.hash.starts_with(prefix) || media.hash.size() != prefix.size() + 64 ||
        !std::all_of(media.hash.begin() + prefix.size(), media.hash.end(), isDigit))
        return {};
    return media.hash.substr(prefix.size()) + "-" + std::to_string(sampleRate) + ".bin";
}
} // namespace

ProjectSpectra::ProjectSpectra(JobManager &jobs, const CommandBus &bus, const ProjectFolder &files)
    : jobs_(jobs), bus_(bus), files_(files)
{
}

ProjectSpectra::~ProjectSpectra()
{
    stop();
}

void ProjectSpectra::stop()
{
    waiting_.clear();
    // Cancelling announces the change, which may come back to jobChanged().
    if (const auto stopped = std::exchange(running_, {}); !stopped.jobId.empty())
        jobs_.cancel(stopped.jobId);
}

JobDefinition ProjectSpectra::define(const MediaItem &media)
{
    SpectrumRequest request;
    request.wavPath = files_.find(media.path);
    request.sampleRate = bus_.sampleRate();
    if (const auto name = cacheName(media, request.sampleRate); !name.empty())
        request.cachePath = files_.directory() / "cache" / "espectro" / name;

    running_ = {generateId(), media.id, files_.directory(), std::make_shared<SpectrumLevels>()};
    JobDefinition job;
    job.kind = JobKind::MeasureMedia;
    job.subject = JobSubject{media.id, {}};
    // Not in the background, where it would wait for the analyses of all the songs before this one.
    job.automatic = true;
    job.id = running_.jobId;
    job.run = [request = std::move(request), mediaId = media.id,
               found = running_.found](JobContext &context) -> JobOutcome {
        if (auto levels = prepareSpectrum(request, [&] { return context.cancelRequested(); }))
        {
            *found = std::move(*levels);
            return JobSuccess{MeasureJobResult{mediaId}, {}, {}};
        }
        if (context.cancelRequested())
            return JobCancelled{};
        return JobError{ErrorCode::MediaUnreadable, "job.mediaId",
                        "Não foi possível ler o áudio desta música no projeto. Importe o arquivo de novo."};
    };
    return job;
}

void ProjectSpectra::startNext()
{
    if (!running_.jobId.empty() || waiting_.empty())
        return;
    const auto project = bus_.snapshot();
    while (running_.jobId.empty() && !waiting_.empty())
    {
        const auto media = std::ranges::find(project.media, waiting_.front(), &MediaItem::id);
        waiting_.pop_front();
        // Whoever reads a song that left the project and came back asks for it again.
        if (media != project.media.end())
            jobs_.start(define(*media));
    }
}

void ProjectSpectra::jobChanged(const JobStatus &status)
{
    if (!status.finished())
        return;
    if (const auto *imported = status.result ? std::get_if<ImportResult>(&*status.result) : nullptr)
        waiting_.push_back(imported->mediaId);
    else if (status.id == running_.jobId)
    {
        auto done = std::exchange(running_, {});
        if (status.state == JobState::Done)
            songs_[done.mediaId] = std::move(done.found);
        // If the project moved meanwhile, the cache was written in the folder of before, or the song is not there any
        // more. Doing it again takes a moment, and only this song needs it: the others get their paths when they start.
        if (done.folder != files_.directory())
            waiting_.push_front(done.mediaId);
        else
            songs_.try_emplace(done.mediaId, nullptr);
    }
    startNext();
}

SongAnalyses::Spectrum ProjectSpectra::read(const Id &mediaId, const SongAnalyses::Range &range)
{
    SongAnalyses::Spectrum result;
    const auto song = songs_.find(mediaId);
    if (song == songs_.end())
    {
        if (mediaId != running_.mediaId)
        {
            std::erase(waiting_, mediaId);
            waiting_.push_front(mediaId);
            startNext();
        }
        // Whatever is being measured may still wait for imports, and this song waits for it.
        jobs_.runFirst({running_.jobId}, 1);
        result.state = SongAnalyses::State::Pending;
        return result;
    }
    if (!song->second)
        return result;
    const auto &levels = *song->second;
    const auto offset = [&](std::int64_t sample) {
        const auto steps = static_cast<std::int64_t>(levels.size() / kSpectrumBars);
        return std::min(spectrumStepAt(sample, bus_.sampleRate()), steps);
    };
    const auto first = offset(range.startSample), last = offset(range.endSample);
    result.state = SongAnalyses::State::Ready;
    result.stepsPerSecond = kSpectrumStepsPerSecond;
    result.firstStep = first;
    result.edgesHz.assign(spectrumEdgesHz().begin(), spectrumEdgesHz().end());
    result.unitDb = kSpectrumUnitDb;
    result.levels.assign(levels.begin() + first * kSpectrumBars, levels.begin() + last * kSpectrumBars);
    return result;
}
} // namespace deejai::media
