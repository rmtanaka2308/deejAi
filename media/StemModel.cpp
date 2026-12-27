#include "StemModel.h"

#include <utility>

namespace deejai::media
{
StemModelSource officialStemModel()
{
    return {};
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
    return {};
}

JobManager::Preparation StemModel::prepare(const DownloadStemModelJob &)
{
    return JobError{ErrorCode::JobUnavailable, "job.kind", "Not written yet (#483)"};
}

void StemModel::jobChanged(const JobStatus &)
{
}
} // namespace deejai::media
