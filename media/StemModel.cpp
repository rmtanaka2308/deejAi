#include "StemModel.h"

#include "CacheFiles.h"
#include "ChildProgram.h"
#include "PlatformFile.h"
#include "Sha256.h"

#include <system_error>
#include <utility>
#include <variant>
#include <vector>

namespace deejai::media
{
namespace
{
namespace fs = std::filesystem;

// How download.mjs ends.
constexpr int kArrived = 0, kNoInternet = 20, kSomethingElse = 21;

struct Cancelled
{
};

JobError diskFull()
{
    return {ErrorCode::MediaWriteFailed, "job",
            "Não foi possível guardar o modelo. Libere espaço no disco e tente de novo."};
}

JobError wrongFile()
{
    return {ErrorCode::MediaUnreadable, "job", "O modelo chegou com defeito e foi apagado. Tente baixar de novo."};
}

// Empty when all that the address had went through.
std::optional<JobError> problemOf(const detail::ChildProgram::End &end)
{
    if (end.cause == detail::ChildProgram::End::Cause::Exited)
        switch (end.code)
        {
        case kArrived:
            return {};
        case kNoInternet:
            return JobError{ErrorCode::JobUnavailable, "job",
                            "Não foi possível baixar o modelo. Confira a internet e tente de novo."};
        case kSomethingElse:
            return JobError{ErrorCode::JobUnavailable, "job",
                            "O endereço oficial do modelo não respondeu como esperado. Tente de novo mais tarde."};
        default:
            break;
        }
    // Something of the app itself is missing, and trying again does not bring it back.
    return JobError{ErrorCode::JobUnavailable, "job.kind",
                    "A separação de voz e instrumentos ainda não está disponível neste computador."};
}

void removeLeftovers(const fs::path &folder)
{
    std::vector<fs::path> leftovers;
    detail::forEachName(folder, [&](const fs::path &path, const std::string &name) {
        if (detail::isTemporaryName(name))
            leftovers.push_back(path);
    });
    std::error_code ignored;
    for (const auto &path : leftovers)
        fs::remove(path, ignored);
}

// Reads it whole, because the size alone says little.
bool isModel(const fs::path &file, const StemModelSource &source, const std::function<void()> &poll)
{
    std::string ignored;
    const auto use = detail::inspectFileUse(file);
    return use && use->size == source.bytes &&
           detail::hashFile<detail::Sha256>(file, [&](double) { poll(); }, ignored) == source.sha256;
}

JobOutcome download(JobContext &context, const StemModel::Options &options, const fs::path &model)
{
    const auto poll = [&] {
        if (context.cancelRequested())
            throw Cancelled{};
    };
    const auto &source = options.source;
    const auto target = detail::toNativeLongPath(model);
    std::error_code ignored; // Without the folder, creating the file below fails.
    fs::create_directories(target.parent_path(), ignored);
    const detail::FolderPresence presence(target.parent_path(), [&] { removeLeftovers(target.parent_path()); });
    // Another open app may have brought it in the meantime.
    if (isModel(target, source, poll))
        return JobSuccess{DownloadStemModelResult{}, {}, {}};

    // A busy disk may take seconds to confirm a file, and whoever cancels or closes the app would wait for it. If the
    // power goes out before that, the separator notices the damage and the model is offered again.
    detail::AtomicTempFile file(detail::Durability::Rebuildable);
    std::string message;
    if (!file.createForTarget(target, options.failWriteAfterBytes, message))
        return diskFull();
    // The certificates of the system also count, because an antivirus or a company may look into every connection.
    detail::ChildProgram program({options.node, "--use-system-ca", options.script, source.url});
    detail::Sha256 hash;
    std::uint64_t received = 0;
    std::string bytes;
    for (bool running = true; running; bytes.clear())
    {
        running = program.follow(bytes);
        poll();
        received += bytes.size();
        if (received > source.bytes)
            return wrongFile();
        hash.update(bytes.data(), bytes.size());
        if (!file.writeAll(bytes.data(), bytes.size(), message))
            return diskFull();
        // The rest is for keeping it.
        context.setProgress(0.99 * static_cast<double>(received) / static_cast<double>(source.bytes));
    }
    if (const auto problem = problemOf(program.end()))
        return *problem;
    if (received != source.bytes || hash.hexDigest() != source.sha256)
        return wrongFile();
    if (!file.flushAndClose(message))
        return diskFull();
    if (!context.enterFinalStage())
        return JobCancelled{};
    // It cannot take the place of a file that another program has open, but that may be the model from another app.
    if (file.publishReplacing(target, message) != detail::PublishStatus::Ok && !isModel(target, source, [] {}))
        return diskFull();
    return JobSuccess{DownloadStemModelResult{}, {}, {}};
}
} // namespace

StemModelSource officialStemModel()
{
    return {"https://dl.fbaipublicfiles.com/demucs/hybrid_transformer/955717e8-8726e21a.th", 84'141'911,
            "8726e21a993978c7ba086d3872e7608d7d5bfca646ca4aca459ffda844faa8b4"};
}

StemModel::StemModel(Options options) : options_(std::move(options))
{
}

std::filesystem::path StemModel::file() const
{
    return options_.folder / "955717e8-8726e21a.th";
}

StemModelStatus StemModel::status() const
{
    using enum StemModelStatus::State;
    StemModelStatus status{Missing, options_.accepted, options_.source.bytes};
    // Reading it whole would take too long here. Each separation does it before it starts.
    const auto use = detail::inspectFileUse(detail::toNativeLongPath(file()));
    if (!jobId_.empty() && !stopping_)
    {
        status.state = Downloading;
        status.jobId = jobId_;
    }
    else if (use && use->size == options_.source.bytes && !*unreadable_)
        status.state = Ready;
    return status;
}

std::function<void()> StemModel::whenUnreadable() const
{
    return [unreadable = unreadable_] { *unreadable = true; };
}

JobManager::Preparation StemModel::prepare(const DownloadStemModelJob &request)
{
    if (request.accepted && !options_.accepted)
    {
        options_.accepted = true;
        if (options_.keepAccepted)
            options_.keepAccepted();
    }
    if (!options_.accepted)
        return JobError{ErrorCode::JobUnavailable, "job.accepted",
                        "Antes de baixar o modelo, é preciso aceitar o uso pessoal e de pesquisa."};
    if (!jobId_.empty() && !stopping_)
        return jobId_;

    stopping_ = false;
    JobDefinition job;
    job.kind = JobKind::DownloadStemModel;
    // So that it takes turns with the separations, which read the file.
    job.lengthy = true;
    job.id = jobId_ = generateId();
    job.run = [options = options_, model = file(), unreadable = unreadable_](JobContext &context) -> JobOutcome {
        try
        {
            auto outcome = download(context, options, model);
            if (std::holds_alternative<JobSuccess>(outcome))
                *unreadable = false;
            return outcome;
        }
        catch (const Cancelled &)
        {
            return JobCancelled{};
        }
    };
    return job;
}

void StemModel::jobChanged(const JobStatus &status)
{
    if (status.id != jobId_)
        return;
    stopping_ = !status.cancellable;
    if (status.finished())
        jobId_.clear();
}
} // namespace deejai::media
