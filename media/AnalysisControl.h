#pragma once

#include <functional>

namespace deejai::media
{
// Thrown by an analysis when isCancelled returns true.
struct AnalysisCancelled
{
};

struct AnalysisControl
{
    // Non-decreasing fraction in [0, 1].
    std::function<void(double)> onProgress;

    // Polled between model windows and between tonal sections.
    std::function<bool()> isCancelled;
};
} // namespace deejai::media
