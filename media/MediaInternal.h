#pragma once

#include "MediaImporter.h"

#include <cstdint>
#include <functional>
#include <optional>

namespace deejai::media::detail
{
// Internal hooks used by tests to exercise RF64 (> 4 GiB) header upgrades,
// mid-stream write/disk-full failures, and TOCTOU output creation races
// without writing gigabytes to disk or exposing test knobs in MediaImporter.h.
struct DecodeHooks
{
    std::uint64_t rf64ThresholdBytes = 0xFFFFFFFFULL;
    std::optional<std::uint64_t> failWriteAfterBytes;
    std::function<void()> beforePublish;
};

DecodeResult decodeToWavWithHooks(const DecodeOptions &options, const DecodeHooks &hooks);
} // namespace deejai::media::detail
