#include "CoverArt.h"
#include "ImportJob.h"
#include "MediaImporter.h"
#include "MediaInternal.h"
#include "PlatformFile.h"

#include <fstream>

namespace deejai::media
{
namespace
{
JobError writeError()
{
    return {ErrorCode::MediaWriteFailed, "job.path",
            "Não foi possível guardar o áudio. Confira o espaço livre e a permissão da pasta."};
}
} // namespace

namespace detail
{
JobError importDecodeError(DecodeErrorCode code)
{
    switch (code)
    {
    case DecodeErrorCode::OutputAlreadyExists:
    case DecodeErrorCode::WriteFailed:
        return writeError();
    case DecodeErrorCode::InternalError:
        return JobError{ErrorCode::InternalError, "job.path", "Algo deu errado ao importar. Tente de novo."};
    case DecodeErrorCode::InvalidArgument:
    case DecodeErrorCode::FileNotFoundOrAccess:
    case DecodeErrorCode::UnsupportedFormat:
    case DecodeErrorCode::NoAudioStream:
    case DecodeErrorCode::CorruptedData:
        break;
    }
    return JobError{ErrorCode::MediaUnreadable, "job.path",
                    "Não foi possível ler o áudio. Confira se o arquivo está acessível e se toca até o fim."};
}
} // namespace detail

namespace
{
JobOutcome runImport(JobContext &context, const std::filesystem::path &source, const std::filesystem::path &project,
                     int rate, const detail::ImportTestHooks &hooks)
{
    if (context.cancelRequested())
        return JobCancelled{};
    const auto id = generateId();
    const auto relative = "media/" + id + ".wav";
    const auto output = project / relative;
    std::error_code ec;
    std::filesystem::create_directories(detail::toNativeLongPath(output.parent_path()), ec);
    if (ec)
        return writeError();

    DecodeOptions options;
    options.sourcePath = source;
    options.outputPath = output;
    options.targetSampleRate = rate;
    options.onProgress = [&](double fraction) { context.setProgress(fraction); };
    options.isCancelled = [&] { return context.cancelRequested(); };
    const auto decoded = decodeToWav(options);
    if (decoded.cancelled())
        return JobCancelled{};
    if (!decoded.ok())
        return detail::importDecodeError(decoded.error->code);

    if (hooks.beforeFinalStage)
        hooks.beforeFinalStage();

    // Only a successful decode gives this job ownership of the published WAV.
    if (!context.enterFinalStage())
    {
        std::filesystem::remove(detail::toNativeLongPath(output), ec);
        if (ec)
            return writeError();
        return JobCancelled{};
    }
    // Preserve embedded cover art in cache/covers/<id>.cover so it remains available after decoding to WAV (#269).
    if (const auto cover = readCoverArt(source))
    {
        const auto coverDir = detail::toNativeLongPath(project / "cache" / "covers");
        std::error_code ignored;
        std::filesystem::create_directories(coverDir, ignored);
        if (std::ofstream out(detail::toNativeLongPath(project / "cache" / "covers" / (id + ".cover")),
                              std::ios::binary);
            out)
            out.write(reinterpret_cast<const char *>(cover->bytes.data()),
                      static_cast<std::streamsize>(cover->bytes.size()));
    }
    const auto &info = *decoded.info;
    ImportMediaCommand command{id,         relative,   "sha256:" + info.sourceSha256, info.durationSamples,
                               info.title, info.artist};
    ImportResult result{id, {}, gainToTarget(info.loudness), info.firstSoundSample};
    if (info.warningCount > 0 || info.truncated)
        result.warning = "O arquivo está danificado. Alguns trechos podem estar em silêncio ou faltar no final.";
    return JobSuccess{std::move(result), "Importar áudio", {std::move(command)}};
}
} // namespace

namespace detail
{
JobManager::Preparation prepareImportJobForTest(const JobRequest &request, const CommandBus &bus,
                                                const std::filesystem::path &projectDirectory, ImportTestHooks hooks)
{
    const auto *job = std::get_if<ImportJob>(&request);
    if (!job || job->path.empty() || job->path.find('\0') != std::string::npos)
        return JobError{ErrorCode::InvalidValue, "job.path", "Escolha um arquivo de áudio ou vídeo."};
    const auto source = utf8ToPath(job->path);
    if (!source.is_absolute())
        return JobError{ErrorCode::InvalidValue, "job.path", "Escolha o caminho completo do arquivo."};
    if (!projectDirectory.is_absolute())
        return JobError{ErrorCode::InternalError, "$", "Algo deu errado ao preparar a importação. Tente de novo."};

    auto run = [source, projectDirectory, rate = bus.sampleRate(), hooks = std::move(hooks)](JobContext &ctx) {
        return runImport(ctx, source, projectDirectory, rate, hooks);
    };
    return JobDefinition{JobKind::ImportMedia, true, std::move(run)};
}
} // namespace detail

JobManager::Preparation prepareImportJob(const JobRequest &request, const CommandBus &bus,
                                         const std::filesystem::path &projectDirectory)
{
    return detail::prepareImportJobForTest(request, bus, projectDirectory, {});
}
} // namespace deejai::media
