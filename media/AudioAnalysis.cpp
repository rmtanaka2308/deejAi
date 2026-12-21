#include "AudioAnalysis.h"
#include "AnalysisCache.h"

namespace deejai::media
{
AnalyzeResult analyzeAudio(const AnalyzeOptions &)
{
    return {AnalyzeStatus::Error, {}, AnalyzeError{AnalyzeErrorCode::InternalError, "Not implemented"}, false};
}

namespace detail
{
CacheVersion currentCacheVersion()
{
    return {};
}

std::string encodeAnalysis(const AudioAnalysis &, const CacheVersion &)
{
    return {};
}
} // namespace detail
} // namespace deejai::media
