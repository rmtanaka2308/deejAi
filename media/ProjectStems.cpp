#include "ProjectStems.h"

#include <utility>

namespace deejai::media
{
// Placeholder of #434: the acceptance tests come first, and this is written after they are approved.
ProjectStems::ProjectStems(JobManager &jobs, const CommandBus &bus, Options options)
    : jobs_(jobs), bus_(bus), options_(std::move(options))
{
}

ProjectStems::~ProjectStems() = default;

JobManager::Preparation ProjectStems::prepare(const StemJob &)
{
    return JobError{ErrorCode::JobUnavailable, "job.kind", "Not written yet"};
}

void ProjectStems::jobChanged(const JobStatus &)
{
}

std::shared_ptr<const CachedStems> ProjectStems::find(const Id &) const
{
    return nullptr;
}
} // namespace deejai::media
