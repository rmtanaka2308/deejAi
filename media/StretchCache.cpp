#include "StretchCacheInternal.h"

namespace deejai::media
{
StretchCacheResult prepareStretchedWav(const StretchCacheOptions &options)
{
    return detail::prepareStretchedWavWithHooks(options, {});
}

namespace detail
{
std::string stretcherVersion()
{
    return {};
}

StretchCacheResult prepareStretchedWavWithHooks(const StretchCacheOptions &, const StretchCacheHooks &)
{
    return {StretchStatus::Error, {}, StretchError{StretchErrorCode::InternalError, "Not implemented yet"}, false, 0};
}
} // namespace detail
} // namespace deejai::media
