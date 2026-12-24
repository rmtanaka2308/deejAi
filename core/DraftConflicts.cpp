#include "DraftConflicts.h"

// Only the shape, for the acceptance tests to compile. It answers what the app does today, when nobody compares.
namespace deejai
{
std::vector<DraftConflict> findDraftConflicts(const ProjectSnapshot &, const ProjectSnapshot &, const ProjectSnapshot &,
                                              const std::vector<Command> &)
{
    return {};
}
} // namespace deejai
