#pragma once

#include "StemSeparator.h"

#include <atomic>
#include <cmath>
#include <filesystem>
#include <system_error>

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
    std::atomic_bool running = false;
    std::atomic_int runs = 0;

  private:
    SeparationResult copy(const SeparationRequest &request)
    {
        for (std::size_t i = 0; i < kStemCount; ++i)
        {
            std::error_code error;
            std::filesystem::copy_file(request.input, request.outputs[i], error);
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
