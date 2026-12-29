#pragma once

#include "ProjectModel.h"
#include "StemCache.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace deejai::media::detail
{
// Says what is wrong with levels that the project would refuse.
std::optional<std::string> findLevelsProblem(const StemLevels &levels);

// The same volumes without the parts that stay at 0 dB, which are the ones that change nothing. Empty for the song as
// it is.
StemLevels withoutUnchanged(const StemLevels &levels);

// Names these volumes and the rules that turn them into sound, for the key of a cache.
std::string describeLevels(const StemLevels &levels);

// Changes the volume of the parts of a song while it is read (ADR 0016). What is added to the song is only what
// changes, and "other" is the song minus the voice, the drums and the bass. So where every part is at 0 dB, the song
// comes out bit by bit as it was. Uses the disk for the parts that it needs and little memory. Reports what goes wrong
// by throwing StretchError. Not for the audio thread.
class StemMix final
{
  public:
    // Expects valid levels and a song with this shape. Reads nothing yet.
    StemMix(StemLevels levels, std::shared_ptr<const CachedStems> stems, int sampleRate, int channels,
            std::int64_t frames);
    ~StemMix();

    StemMix(const StemMix &) = delete;
    StemMix &operator=(const StemMix &) = delete;

    // Call it once, before apply(). Writes temporary files in the folder, with names that the caches know as such, and
    // they are gone with this object. Returns false when it was cancelled.
    bool prepare(const std::filesystem::path &folder, const std::function<void(double)> &onProgress,
                 const std::function<bool()> &isCancelled);

    // The next interleaved samples of the song, from its start to its end. Changes them in place.
    void apply(std::int64_t firstFrame, std::span<float> block);

  private:
    // The volume of one part. Asked in the order of the song.
    class Line
    {
      public:
        explicit Line(std::vector<StemLevelPoint> points = {});
        double gainAt(std::int64_t frame);
        // Outside of it the part is at 0 dB.
        SampleRange changed(std::int64_t frames) const;

      private:
        std::vector<StemLevelPoint> points_;
        std::size_t next_ = 0; // the first point after the last frame asked
        double flat_ = 1;      // the gain before the first point, after the last one or between two equal ones
    };
    struct Part;

    const std::shared_ptr<const CachedStems> stems_;
    const int sampleRate_, channels_;
    std::array<Line, kStemCount> lines_;
    // Where some part is not at 0 dB.
    SampleRange changed_{0, 0};
    // The stems that are heard in the change, each one with its place in lines_.
    std::vector<std::size_t> needed_;
    std::vector<std::unique_ptr<Part>> parts_;
};
} // namespace deejai::media::detail
