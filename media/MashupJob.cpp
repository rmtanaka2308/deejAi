#include "MashupJob.h"

#include "ImportJob.h"
#include "PlatformFile.h"

#include <string>
#include <system_error>
#include <utility>

namespace deejai::media
{
namespace
{
namespace fs = std::filesystem;

// Of the whole job. The rest is the import, which reads the new file once.
constexpr double kMade = 0.9;

// A place for a file that nobody wants after the job.
class WorkFile
{
  public:
    explicit WorkFile(const fs::path &file) : path(detail::toNativeLongPath(file))
    {
        fs::create_directories(path.parent_path(), error);
    }
    ~WorkFile()
    {
        detail::retry([this](std::error_code &failure) { fs::remove(path, failure); });
        // Only when it is empty.
        std::error_code ignored;
        fs::remove(path.parent_path(), ignored);
    }
    WorkFile(const WorkFile &) = delete;
    WorkFile &operator=(const WorkFile &) = delete;

    const fs::path path;
    // Why the folder cannot be there.
    std::error_code error;
};

JobError writeError()
{
    return {ErrorCode::MediaWriteFailed, "job",
            "Não foi possível guardar o mashup. Libere espaço no disco e tente de novo."};
}

JobError internalError()
{
    return {ErrorCode::InternalError, "job", kMashupFailed};
}

JobError jobError(MashupErrorCode code, const MashupOptions &mashup)
{
    switch (code)
    {
    case MashupErrorCode::SilentVoice:
        return nobodySings(mashup.voice.songTitle);
    case MashupErrorCode::SilentBacking:
        return {ErrorCode::InvalidTarget, "job",
                "Sem a voz, não sobra som no trecho escolhido de “" + mashup.backing.songTitle +
                    "”. Escolha outra música para a base."};
    // Another try separates again what was deleted or changed since.
    case MashupErrorCode::SourceUnreadable:
    case MashupErrorCode::SourceMismatch:
        return {ErrorCode::MediaUnreadable, "job",
                "Não foi possível ler a voz e os instrumentos separados. Tente de novo."};
    case MashupErrorCode::WriteFailed:
        return writeError();
    case MashupErrorCode::InvalidArgument:
    case MashupErrorCode::OutputAlreadyExists:
    case MashupErrorCode::InternalError:
        break;
    }
    return internalError();
}
} // namespace

JobManager::Preparation prepareMashupJob(MashupOptions mashup, MashupRecipe recipe,
                                         std::function<MashupResult(const MashupOptions &)> render,
                                         const CommandBus &bus, const fs::path &projectDirectory)
{
    const auto file = mashupFolder(projectDirectory) / (generateId() + ".wav");
    auto prepared = prepareImportJob(ImportJob{detail::pathToUtf8(file)}, bus, projectDirectory);
    auto *job = std::get_if<JobDefinition>(&prepared);
    if (!job)
        return internalError();
    // Makes the sound out of whole songs, which takes the processor for a few seconds.
    job->background = true;
    job->run = [mashup = std::move(mashup), recipe = std::move(recipe), render = std::move(render), file,
                bringIn = std::move(job->run)](JobContext &context) -> JobOutcome {
        const WorkFile work(file);
        if (work.error)
            return writeError();
        auto options = mashup;
        options.bridge = recipe.bridge;
        options.outputPath = file;
        options.onProgress = [&](double fraction) { context.setProgress(fraction * kMade); };
        options.isCancelled = [&] { return context.cancelRequested(); };
        const auto made = render(options);
        if (made.status == MashupStatus::Cancelled)
            return JobCancelled{};
        if (made.status == MashupStatus::Error)
            return jobError(made.error->code, mashup);
        // Its progress starts over, and the one of the job never goes back.
        auto outcome = bringIn(context);
        if (const auto *error = std::get_if<JobError>(&outcome))
            return error->code == ErrorCode::MediaWriteFailed ? writeError() : internalError();
        if (auto *song = std::get_if<JobSuccess>(&outcome))
        {
            auto &kept = std::get<ImportMediaCommand>(song->commands.front()).mashup.emplace(recipe);
            kept.voiceVolumeDb = made.info->voiceVolumeDb;
            kept.baseVolumeDb = made.info->baseVolumeDb;
        }
        return outcome;
    };
    return prepared;
}

JobError nobodySings(const std::string &songTitle)
{
    return {ErrorCode::InvalidTarget, "job",
            "Ninguém canta no trecho escolhido de “" + songTitle + "”. Escolha outra música para a voz."};
}

void discardMashup(const ImportMediaCommand &made, const ProjectFolder &files)
{
    const auto file = detail::toNativeLongPath(files.find(made.path));
    detail::retry([&](std::error_code &failure) { fs::remove(file, failure); });
}

fs::path mashupFolder(const fs::path &projectDirectory)
{
    return projectDirectory / "cache" / "mashup";
}

void removeUnfinishedMashups(const fs::path &projectDirectory)
{
    std::error_code ignored;
    fs::remove_all(detail::toNativeLongPath(mashupFolder(projectDirectory)), ignored);
}
} // namespace deejai::media
