#include "StemCacheInternal.h"

namespace deejai::media
{
StemCacheResult prepareStems(const StemCacheOptions &options)
{
    return detail::prepareStemsWithHooks(options, {});
}

// Placeholder of #434: the acceptance tests come first, and this is written after they are approved.
StemCacheResult detail::prepareStemsWithHooks(const StemCacheOptions &, const StemCacheHooks &)
{
    return {StemStatus::Error, {}, StemError{StemErrorCode::InternalError, "Not written yet"}, false, 0};
}
} // namespace deejai::media
