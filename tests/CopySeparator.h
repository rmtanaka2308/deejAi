#pragma once

#include "StemSeparator.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <atomic>
#include <cmath>
#include <filesystem>
#include <span>
#include <string>
#include <system_error>
#include <vector>

namespace deejai::media::test
{
// In the place of the real separator, which takes minutes and needs a model. Each stem is the whole song.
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

  private:
    static bool writeCenter(const std::filesystem::path &from, const std::filesystem::path &to)
    {
        detail::WavReader song;
        detail::WavWriter center;
        std::string error;
        if (song.open(from, 65536, error) != detail::WavOpenStatus::Ok || song.channels() != 2 ||
            !center.open(to, song.sampleRate(), 2, 0xFFFFFFFF, {}, error))
            return false;
        std::vector<float> frames;
        std::span<const float> block;
        while (song.nextBlock(block, error) && !block.empty())
        {
            frames.assign(block.begin(), block.end());
            for (std::size_t i = 0; i < frames.size(); i += 2)
                frames[i] = frames[i + 1] = (frames[i] + frames[i + 1]) / 2;
            if (!center.writeInterleavedFrames(frames.data(), frames.size() / 2, error))
                return false;
        }
        bool usedRf64 = false;
        return error.empty() && center.finalize(usedRf64, error) &&
               center.publishNoOverwrite(to, error) == detail::PublishStatus::Ok;
    }
    SeparationResult copy(const SeparationRequest &request)
    {
        for (std::size_t i = 0; i < kStemCount; ++i)
        {
            std::error_code error;
            if (i > 0 || !centerIsVoice)
                std::filesystem::copy_file(request.input, request.outputs[i], error);
            else if (!writeCenter(request.input, request.outputs[i]))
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
