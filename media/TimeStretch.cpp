#include "TimeStretchInternal.h"

namespace deejai::media
{
std::int64_t stretchedLength(std::int64_t, double) noexcept
{
    return 0;
}

StretchResult stretchWav(const StretchOptions &options)
{
    return detail::stretchWavWithHooks(options, {});
}

namespace detail
{
StretchResult stretchWavWithHooks(const StretchOptions &, const StretchHooks &)
{
    return StretchResult::failure(StretchErrorCode::InternalError, "Not implemented yet");
}
} // namespace detail
} // namespace deejai::media
