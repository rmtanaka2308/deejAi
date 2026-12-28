// In Debug this file alone is optimized, because the stretcher is several times slower without it. MSVC refuses /O2
// together with the /RTC1 of Debug builds, so it is done here. Other compilers get -O2 from CMakeLists.txt.
#if defined(_MSC_VER) && defined(_DEBUG)
#pragma runtime_checks("", off)
#pragma optimize("gt", on)
#endif

#include "ClipTime.h"
#include "Resampler.h"
#include "TimeStretchInternal.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring> // signalsmith-linear/fft.h uses std::memcpy without including it.
#include <new>
#include <string>
#include <vector>

// Tracktion compiles the same header with its own flags. Renaming the namespace gives our copy its own symbols, so
// the linker can never mix the two.
#define signalsmith deejai_signalsmith
#include <signalsmith-stretch.h>
#undef signalsmith

namespace deejai::media
{
namespace
{
// Raise this when a change below, in Resampler or in WavReader makes the same song sound different. Otherwise the cache
// goes on giving the files made before it. A new version of the library already counts by itself.
constexpr int kRules = 1;
// Fixed, so that the same song always gives the same file.
constexpr long kSeed = 0xDEEA1;
// Steps of silence before the song. The stretcher's own way to start, exact() and outputSeek(), folds what comes
// before the first sample back onto it, which doubles the level of a song that starts loud.
constexpr int kRunInSteps = 8;

// Turns a WavReader into a stream of stretched audio, always one step of the stretcher (30 ms) at a time.
class StretchedReader
{
  public:
    StretchedReader(detail::WavReader &reader, double speedRatio)
        : reader_(reader), speedRatio_(speedRatio), channels_(static_cast<std::size_t>(reader.channels())),
          stretch_(kSeed)
    {
        stretch_.presetDefault(reader.channels(), static_cast<float>(reader.sampleRate()));
        step_ = stretch_.intervalSamples();
        // The stretcher works around the middle of a window, so it needs the song this far ahead of what it returns.
        lead_ = stretch_.inputLatency() + std::llround(speedRatio * stretch_.outputLatency());
        position_ = -kRunInSteps * step_;
        consumed_ = sourceNeededFor(position_);

        const auto outputFrames = static_cast<std::size_t>(step_);
        const auto inputFrames = static_cast<std::size_t>(std::ceil(static_cast<double>(step_) * speedRatio)) + 1;
        interleaved_.resize(std::max(inputFrames, outputFrames) * channels_);
        for (std::size_t c = 0; c < channels_; ++c)
        {
            input_[c].resize(inputFrames);
            output_[c].resize(outputFrames);
            inputs_[c] = input_[c].data();
            outputs_[c] = output_[c].data();
        }
    }

    // Position in the stretched song of the next step. Steps before zero are silence to throw away.
    std::int64_t position() const noexcept
    {
        return position_;
    }

    std::int64_t stepFrames() const noexcept
    {
        return step_;
    }

    // Returns stepFrames() interleaved frames, or nullptr when the source cannot be read.
    const float *next(std::string &message)
    {
        const auto target = sourceNeededFor(position_ + step_);
        const auto frames = static_cast<std::size_t>(target - consumed_);
        const auto silent = static_cast<std::size_t>(std::clamp<std::int64_t>(-consumed_, 0, target - consumed_));
        std::fill_n(interleaved_.begin(), silent * channels_, 0.0f);
        if (!reader_.readInterleaved(interleaved_.data() + silent * channels_, frames - silent, message))
            return nullptr;
        for (std::size_t c = 0; c < channels_; ++c)
            for (std::size_t i = 0; i < frames; ++i)
                inputs_[c][i] = interleaved_[i * channels_ + c];

        stretch_.process(inputs_, static_cast<int>(frames), outputs_, static_cast<int>(step_));

        const auto outputFrames = static_cast<std::size_t>(step_);
        for (std::size_t c = 0; c < channels_; ++c)
            for (std::size_t i = 0; i < outputFrames; ++i)
                interleaved_[i * channels_ + c] = outputs_[c][i];
        consumed_ = target;
        position_ += step_;
        return interleaved_.data();
    }

  private:
    // Always computed from the start of the song, so rounding never adds up.
    std::int64_t sourceNeededFor(std::int64_t outputPosition) const
    {
        return lead_ + std::llround(static_cast<double>(outputPosition) * speedRatio_);
    }

    detail::WavReader &reader_;
    double speedRatio_;
    std::size_t channels_;
    deejai_signalsmith::stretch::SignalsmithStretch<float> stretch_;
    std::int64_t step_ = 0;
    std::int64_t lead_ = 0;
    std::int64_t position_ = 0;
    std::int64_t consumed_ = 0; // source frames given to the stretcher, negative while still in the run-in
    std::vector<float> interleaved_;
    std::array<std::vector<float>, 2> input_;
    std::array<std::vector<float>, 2> output_;
    std::array<float *, 2> inputs_{};
    std::array<float *, 2> outputs_{};
};

// Moves the pitch and the speed of a song. The stretcher has its own transposition, but it is up to 1.4 Hz off, which
// puts a bass almost half a semitone out of tune (ADR 0004). Changing only the speed is exact, so the song is first
// stretched to the length that, read like a record at another speed, ends with both the pitch and the length asked.
class PitchedReader
{
  public:
    PitchedReader(detail::WavReader &reader, double speedRatio, int pitchSemitones)
        : PitchedReader(reader, speedRatio, std::exp2(pitchSemitones / 12.0))
    {
    }

    // The same as in StretchedReader, which gives the silence at the start.
    std::int64_t position() const noexcept
    {
        return std::min<std::int64_t>(stretched_.position(), position_);
    }

    std::int64_t stepFrames() const noexcept
    {
        return stretched_.stepFrames();
    }

    const float *next(std::string &message)
    {
        const auto frames = static_cast<std::size_t>(stepFrames());
        if (position() < 0)
            return pull(message);
        while (resampler_.inputEnd() < resampler_.inputNeededFor(frames))
            if (pull(message) == nullptr)
                return nullptr;
        resampler_.read(output_.data(), frames);
        position_ += stepFrames();
        return output_.data();
    }

  private:
    PitchedReader(detail::WavReader &reader, double speedRatio, double pitch)
        : stretched_(reader, speedRatio / pitch),
          resampler_(static_cast<std::size_t>(reader.channels()), pitch, stretched_.position()),
          output_(static_cast<std::size_t>(stretched_.stepFrames() * reader.channels()))
    {
    }

    const float *pull(std::string &message)
    {
        const auto *samples = stretched_.next(message);
        if (samples != nullptr)
            resampler_.push(samples, static_cast<std::size_t>(stepFrames()));
        return samples;
    }

    StretchedReader stretched_;
    detail::Resampler resampler_;
    std::int64_t position_ = 0;
    std::vector<float> output_;
};

using Code = StretchErrorCode;

StretchResult fail(Code code, std::string message)
{
    return StretchResult::failure(code, std::move(message));
}

StretchResult fail(const StretchError &error)
{
    return fail(error.code, error.message);
}

std::optional<StretchError> findOutputProblem(const std::filesystem::path &path)
{
    if (path.empty())
        return StretchError{Code::InvalidArgument, "Output path is required"};
    std::string message;
    const auto output = detail::inspectPathNoFollow(path, message);
    if (output == detail::PathStatus::Exists)
        return StretchError{Code::OutputAlreadyExists, "Output file already exists and will not be overwritten"};
    if (output == detail::PathStatus::Error)
        return StretchError{Code::WriteFailed, message};
    return std::nullopt;
}
} // namespace

std::string detail::stretcherVersion()
{
    std::string version = "signalsmith-stretch";
    for (const auto number : deejai_signalsmith::stretch::SignalsmithStretch<float>::version)
        version += " " + std::to_string(number);
    return version + ", rules " + std::to_string(kRules);
}

std::optional<StretchError> detail::findRequestProblem(const StretchOptions &options)
{
    if (options.sourcePath.empty())
        return StretchError{Code::InvalidArgument, "Source path is required"};
    if (options.projectSampleRate < 8000 || options.projectSampleRate > 192000)
        return StretchError{Code::InvalidArgument, "Project sample rate must be between 8000 and 192000 Hz"};
    if (!(options.speedRatio >= kMinSpeedRatio && options.speedRatio <= kMaxSpeedRatio)) // also true for NaN
        return StretchError{Code::RatioOutOfRange, "Speed ratio must be between 2/3 and 3/2"};
    if (options.pitchSemitones < -kMaxPitchSemitones || options.pitchSemitones > kMaxPitchSemitones)
        return StretchError{Code::PitchOutOfRange, "Pitch must be moved by -2 to 2 semitones"};
    return std::nullopt;
}

std::optional<StretchError> detail::openStretchSource(WavReader &reader, const StretchOptions &options,
                                                      std::size_t blockFrames)
{
    std::string message;
    switch (reader.open(options.sourcePath, blockFrames, message))
    {
    case WavOpenStatus::CannotOpen:
        return StretchError{Code::FileNotFoundOrAccess, message};
    case WavOpenStatus::Unsupported:
        return StretchError{Code::UnsupportedFormat, message};
    case WavOpenStatus::Corrupted:
        return StretchError{Code::CorruptedData, message};
    case WavOpenStatus::Ok:
        break;
    }
    if (reader.sampleRate() != options.projectSampleRate)
        return StretchError{Code::SampleRateMismatch, "Source is at " + std::to_string(reader.sampleRate()) +
                                                          " Hz and the project at " +
                                                          std::to_string(options.projectSampleRate) + " Hz"};
    if (reader.frames() == 0)
        return StretchError{Code::CorruptedData, "Source has no audio"};
    return std::nullopt;
}

std::int64_t stretchedLength(std::int64_t sourceSamples, double speedRatio) noexcept
{
    if (sourceSamples <= 0)
        return 0;
    // The project counts on finding each sample of the song here, so both use the same rounding.
    static_assert(kMinSpeedRatio == kMinClipSpeed && kMaxSpeedRatio == kMaxClipSpeed);
    static_assert(kMaxPitchSemitones == kMaxVoiceSemitones);
    return std::max<std::int64_t>(1, heardSample(sourceSamples, speedRatio));
}

StretchResult stretchWav(const StretchOptions &options)
{
    return detail::stretchWavWithHooks(options, {});
}

StretchResult detail::stretchInto(WavReader &reader, WavWriter &writer, const StretchOptions &options)
{
    const auto cancelled = [&] { return options.isCancelled && options.isCancelled(); };
    const auto total = stretchedLength(reader.frames(), options.speedRatio);
    std::string message;
    std::optional<StretchedReader> stretched;
    std::optional<PitchedReader> pitched;
    // The same 30 ms as the stretcher, at any sample rate, because the cancellation is polled once per block.
    const auto copyFrames = static_cast<std::size_t>(reader.sampleRate()) * 3 / 100;
    std::vector<float> copy;
    if (options.pitchSemitones != 0)
        pitched.emplace(reader, options.speedRatio, options.pitchSemitones);
    else if (options.speedRatio == 1.0)
        copy.resize(copyFrames * static_cast<std::size_t>(reader.channels()));
    else
        stretched.emplace(reader, options.speedRatio);

    while (writer.framesWritten() < total)
    {
        if (cancelled())
            return StretchResult::cancelledResult();

        const float *samples = nullptr;
        auto available = static_cast<std::int64_t>(copyFrames);
        bool runIn = false;
        const auto pull = [&](auto &source) {
            runIn = source.position() < 0;
            available = source.stepFrames();
            samples = source.next(message);
        };
        if (pitched)
            pull(*pitched);
        else if (stretched)
            pull(*stretched);
        else if (reader.readInterleaved(copy.data(), copyFrames, message))
            samples = copy.data();
        if (samples == nullptr) // The header was whole, so without a disk failure the file has shrunk since.
            return fail(reader.diskFailed() ? Code::FileNotFoundOrAccess : Code::CorruptedData, message);
        if (runIn)
            continue;

        const auto frames = std::min(available, total - writer.framesWritten());
        if (!writer.writeInterleavedFrames(samples, static_cast<std::size_t>(frames), message))
            return fail(Code::WriteFailed, message);
        if (options.onProgress && writer.framesWritten() < total)
            options.onProgress(static_cast<double>(writer.framesWritten()) / static_cast<double>(total));
    }

    if (cancelled())
        return StretchResult::cancelledResult();
    StretchedAudioInfo info{reader.sampleRate(), reader.channels(), reader.frames(), total, false};
    if (!writer.finalize(info.usedRf64, message))
        return fail(Code::WriteFailed, message);
    return StretchResult::success(info);
}

StretchResult detail::stretchWavWithHooks(const StretchOptions &options, const StretchHooks &hooks)
{
    try
    {
        if (const auto problem = findRequestProblem(options))
            return fail(*problem);
        if (const auto problem = findOutputProblem(options.outputPath))
            return fail(*problem);
        const auto cancelled = [&] { return options.isCancelled && options.isCancelled(); };
        if (cancelled())
            return StretchResult::cancelledResult();

        WavReader reader;
        if (const auto problem = openStretchSource(reader, options, hooks.readBlockFrames))
            return fail(*problem);

        std::string message;
        // Deletes its temporary file on every way out except a successful publish.
        WavWriter writer(options.rebuildable ? Durability::Rebuildable : Durability::Durable);
        if (!writer.open(options.outputPath, reader.sampleRate(), reader.channels(), kRf64ThresholdBytes,
                         hooks.failWriteAfterBytes, message))
            return fail(Code::WriteFailed, message);

        auto result = stretchInto(reader, writer, options);
        if (!result.ok())
            return result;
        // Nothing below may throw or cancel once the file is published.
        if (options.onProgress)
            options.onProgress(1.0);
        if (cancelled())
            return StretchResult::cancelledResult();
        if (hooks.beforePublish)
            hooks.beforePublish();
        const auto published = writer.publishNoOverwrite(options.outputPath, message);
        if (published == PublishStatus::AlreadyExists)
            return fail(Code::OutputAlreadyExists, message);
        if (published == PublishStatus::IoError)
            return fail(Code::WriteFailed, message);
        return result;
    }
    catch (const std::bad_alloc &)
    {
        return fail(Code::InternalError, "Out of memory while stretching");
    }
}
} // namespace deejai::media
