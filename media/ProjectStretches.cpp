#include "ProjectStretches.h"

namespace deejai::media
{
// Only the interface, for the acceptance tests to compile. The code comes after they are approved.
ProjectStretches::ProjectStretches(JobManager &, const CommandBus &, Options)
{
}

ProjectStretches::~ProjectStretches() = default;

void ProjectStretches::update(std::int64_t)
{
}

std::shared_ptr<const CachedStretch> ProjectStretches::find(const Id &, double) const
{
    return nullptr;
}

JobManager::Preparation ProjectStretches::prepare(const StretchJob &)
{
    return JobError{ErrorCode::JobUnavailable, "job.kind", "Not written yet"};
}

void ProjectStretches::jobChanged(const JobStatus &)
{
}
} // namespace deejai::media
