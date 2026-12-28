#include "ProjectStems.h"

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

namespace deejai::media
{
namespace
{
JobError jobError(StemErrorCode code)
{
    switch (code)
    {
    case StemErrorCode::SourceUnreadable:
    case StemErrorCode::SourceChanged:
        return {ErrorCode::MediaUnreadable, "job.mediaId",
                "Não foi possível ler o áudio desta música no projeto. Importe o arquivo de novo."};
    case StemErrorCode::WriteFailed:
        return {ErrorCode::MediaWriteFailed, "job",
                "Não foi possível guardar a voz e os instrumentos separados. Libere espaço no disco e tente de novo."};
    case StemErrorCode::UnsupportedDisk:
        return {ErrorCode::MediaWriteFailed, "job",
                "Não dá para separar a voz e os instrumentos com o projeto neste disco. Salve o projeto no disco do "
                "computador e tente de novo."};
    case StemErrorCode::NoMemory:
        return {ErrorCode::InternalError, "job", kNoMemoryToSeparate};
    case StemErrorCode::SeparatorUnavailable:
        return {ErrorCode::JobUnavailable, "job.kind",
                "A separação de voz e instrumentos ainda não está disponível neste computador."};
    case StemErrorCode::ModelMissing:
        return {ErrorCode::JobUnavailable, "job.kind",
                "Falta baixar o modelo que separa a voz e os instrumentos. Baixe e tente de novo."};
    case StemErrorCode::InvalidArgument:
    case StemErrorCode::SeparatorFailed:
    case StemErrorCode::NotReady:
    case StemErrorCode::InternalError:
        break;
    }
    return {ErrorCode::InternalError, "job",
            "Algo deu errado ao separar a voz e os instrumentos desta música. Tente de novo."};
}
} // namespace

ProjectStems::ProjectStems(JobManager &jobs, const CommandBus &bus, Options options)
    : jobs_(jobs), bus_(bus), options_(std::move(options))
{
}

ProjectStems::~ProjectStems()
{
    {
        const std::lock_guard lock(waiting_->mutex);
        waiting_->songs.clear();
    }
    // Cancelling announces the change, which may come back to jobChanged().
    for (const auto &[media, song] : std::exchange(songs_, {}))
        if (!song.jobId.empty())
            jobs_.cancel(song.jobId);
}

JobManager::Preparation ProjectStems::prepare(const StemJob &request)
{
    if (!options_.separator)
        return jobError(StemErrorCode::SeparatorUnavailable);
    const auto project = bus_.snapshot();
    const auto media = std::ranges::find(project.media, request.mediaId, &MediaItem::id);
    if (media == project.media.end())
        return JobError{ErrorCode::NotFound, "job.mediaId", "Esta música não está no projeto."};
    auto &song = songs_[request.mediaId];
    if (!song.jobId.empty() && !song.stopping)
        return song.jobId;

    const bool othersFirst = std::ranges::any_of(songs_, [](const auto &item) { return !item.second.jobId.empty(); });
    const auto wav = options_.projectDirectory.find(media->path);
    {
        const std::lock_guard lock(waiting_->mutex);
        waiting_->songs[request.mediaId] = wav;
    }
    song.stopping = false;
    song.found = std::make_shared<Stems>();
    JobDefinition job;
    job.kind = JobKind::SeparateStems;
    job.subject = JobSubject{request.mediaId, {}};
    job.lengthy = true;
    job.id = song.jobId = generateId();
    // It may outlive this object, so it only has copies.
    const auto prepare = [mediaId = request.mediaId, found = song.found, wav, waiting = waiting_,
                          cache = options_.projectDirectory.directory() / "stems", separator = options_.separator,
                          limit = options_.maxCacheBytes, prepareStems = options_.prepareStems](
                             JobContext &context, bool onlyReady) -> std::optional<JobOutcome> {
        StemCacheOptions options{wav, cache, separator, limit, {}, [&] { return context.cancelRequested(); }};
        options.onlyReady = onlyReady;
        // Also for a song that is ready, because giving it may take others out of a full cache.
        options.waitingSongs = [&] {
            const std::lock_guard lock(waiting->mutex);
            std::vector<std::filesystem::path> songs;
            for (const auto &[id, path] : waiting->songs)
                songs.push_back(path);
            return songs;
        };
        // If it is not ready the work starts over, and progress never goes back.
        if (!onlyReady)
            options.onProgress = [&](double fraction) { context.setProgress(fraction); };
        auto result = prepareStems(options);
        if (result.status == StemStatus::Cancelled)
            return JobCancelled{};
        if (onlyReady && result.error && result.error->code == StemErrorCode::NotReady)
            return std::nullopt;
        if (result.status == StemStatus::Error)
            return jobError(result.error->code);
        *found = std::move(result.stems);
        return JobSuccess{StemJobResult{mediaId}, {}, {}};
    };
    job.run = [prepare](JobContext &context) { return *prepare(context, false); };
    // Only then is there someone to pass, and the songs that are not ready keep their order.
    if (othersFirst)
        job.tryFirst = [prepare](JobContext &context) { return prepare(context, true); };
    return job;
}

void ProjectStems::jobChanged(const JobStatus &status)
{
    if (status.kind != JobKind::SeparateStems)
        return;
    const auto it = std::ranges::find_if(songs_, [&](const auto &item) { return item.second.jobId == status.id; });
    if (it == songs_.end())
        return;
    auto &song = it->second;
    song.stopping = !status.cancellable;
    if (!status.finished())
        return;
    song.jobId.clear();
    const auto found = std::exchange(song.found, nullptr);
    if (status.state == JobState::Done)
        song.stems = std::move(*found);
    const std::lock_guard lock(waiting_->mutex);
    waiting_->songs.erase(it->first);
}

std::shared_ptr<const CachedStems> ProjectStems::find(const Id &mediaId) const
{
    const auto it = songs_.find(mediaId);
    return it == songs_.end() ? nullptr : it->second.stems;
}

std::shared_ptr<const CachedStems> ProjectStems::find(const StemJob &request) const
{
    return find(request.mediaId);
}
} // namespace deejai::media
