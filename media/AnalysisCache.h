#pragma once

#include "AudioAnalysis.h"

#include <string>

namespace deejai::media::detail
{
struct CacheVersion
{
    int format = 0;
    // Names the model and every algorithm whose change must redo the analysis.
    std::string algorithm;
};

CacheVersion currentCacheVersion();

// Exposed so tests can write well-formed files with an old version or impossible values.
std::string encodeAnalysis(const AudioAnalysis &analysis, const CacheVersion &version);
} // namespace deejai::media::detail
