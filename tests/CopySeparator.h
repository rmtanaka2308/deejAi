#pragma once

#include "StemSeparator.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace deejai::media::test
{
// In the place of the real separator, which takes minutes and needs a model. Each stem is the song, or the part of it
// that was asked for.
class CopySeparator final : public StemSeparator
{
  public:
    SeparatorIdentity identity() const override
    {
        return {"copy", "1", 48000};
    }

    SeparationResult separate(const SeparationRequest &request) override
    {
        ++runs;
        running = true;
        const auto result = copy(request);
        running = false;
        return result;
    }

    // While true, a separation stays halfway, using the processor like the real one.
    std::atomic_bool hold = false;
    std::atomic_bool fail = false;
    // While true, the vocals are only what the two sides of the song have in common.
    std::atomic_bool centerIsVoice = false;
    std::atomic_bool running = false;
    std::atomic_int runs = 0;
    // Of all the songs together. The time that the real one takes depends on it.
    std::atomic<std::int64_t> askedFrames = 0;

  private:
    // Only what the two sides have in common, if `center`.
    static bool write(const std::filesystem::path &from, const SampleRange &part, bool center,
                      const std::filesystem::path &to)
    {
        detail::WavReader song;
        detail::WavWriter stem;
        std::string error;
        if (song.open(from, 65536, error) != detail::WavOpenStatus::Ok || song.channels() != 2 ||
            !song.skipFrames(part.startSample, error) || !stem.open(to, song.sampleRate(), 2, 0xFFFFFFFF, {}, error))
            return false;
        std::vector<float> frames;
        for (auto left = part.length(); left > 0; left -= static_cast<std::int64_t>(frames.size() / 2))
        {
            frames.resize(static_cast<std::size_t>(2 * std::min<std::int64_t>(left, 32768)));
            if (!song.readInterleaved(frames.data(), frames.size() / 2, error))
                return false;
            for (std::size_t i = 0; center && i < frames.size(); i += 2)
                frames[i] = frames[i + 1] = (frames[i] + frames[i + 1]) / 2;
            if (!stem.writeInterleavedFrames(frames.data(), frames.size() / 2, error))
                return false;
        }
        bool usedRf64 = false;
        return stem.finalize(usedRf64, error) && stem.publishNoOverwrite(to, error) == detail::PublishStatus::Ok;
    }
    SeparationResult copy(const SeparationRequest &request)
    {
        std::string problem;
        detail::WavReader song;
        if (song.open(request.input, 1, problem) != detail::WavOpenStatus::Ok)
            return {SeparationStatus::Error, SeparationError{SeparationErrorCode::Failed, problem}};
        const auto part = request.part.value_or(SampleRange{0, song.frames()});
        askedFrames += part.length();
        for (std::size_t i = 0; i < kStemCount; ++i)
        {
            std::error_code error;
            const bool center = i == 0 && centerIsVoice;
            if (!center && !request.part)
                std::filesystem::copy_file(request.input, request.outputs[i], error);
            else if (!write(request.input, part, center, request.outputs[i]))
                error = std::make_error_code(std::errc::io_error);
            if (error)
                return {SeparationStatus::Error, SeparationError{SeparationErrorCode::WriteFailed, error.message()}};
            request.onProgress((static_cast<double>(i) + 1) / kStemCount);
            volatile double work = 1;
            while (i == 1 && hold && !request.isCancelled())
                for (int step = 0; step < 10000; ++step)
                    work = std::sin(work) + 1;
            if (request.isCancelled())
                return {SeparationStatus::Cancelled, {}};
            if (fail)
                return {SeparationStatus::Error, SeparationError{SeparationErrorCode::Failed, "gave up"}};
        }
        return {SeparationStatus::Ok, {}};
    }
};
} // namespace deejai::media::test
