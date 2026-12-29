#include "AudioAnalysis.h"
#include "AnalysisCache.h"
#include "MediaImporter.h"
#include "Sha256.h"
#include "WavReader.h"

#include <cmath>
#include <exception>
#include <span>
#include <utility>
#include <vector>

namespace deejai::media
{
namespace
{
struct Failure
{
    AnalyzeErrorCode code;
    std::string message;
};

struct Song
{
    std::string sha256;
    int sampleRate = 0;
    std::int64_t frames = 0;
    std::vector<float> mono;
    Loudness loudness;
};

// Maps the progress of one step to its part of the whole.
AnalysisControl step(const AnalysisControl &control, double from, double to)
{
    return {[&control, from, to](double fraction) { control.report(std::lerp(from, to, fraction)); },
            [&control] { return control.isCancelled && control.isCancelled(); }};
}

// The hash and the samples come from the same bytes, read once, so they always belong together even if another program
// is changing the file. Without keepAudio only the hash counts, and memory use does not depend on the length of the
// song.
Song readSong(const std::filesystem::path &path, bool keepAudio, const AnalysisControl &control)
{
    constexpr std::size_t blockFrames = 64 * 1024;
    detail::Sha256 hash;
    detail::WavReader reader([&](std::span<const std::uint8_t> bytes) {
        hash.update(bytes.data(), bytes.size());
        control.throwIfCancelled();
    });
    std::string message;
    const auto check = [&](bool ok) {
        if (!ok)
            throw Failure{reader.diskFailed() ? AnalyzeErrorCode::FileNotFoundOrAccess : AnalyzeErrorCode::InvalidAudio,
                          message};
    };

    const auto status = reader.open(path, blockFrames, message);
    if (status == detail::WavOpenStatus::CannotOpen)
        throw Failure{AnalyzeErrorCode::FileNotFoundOrAccess, message};
    check(status == detail::WavOpenStatus::Ok);
    if (reader.sampleRate() < kMinSampleRate || reader.sampleRate() > kMaxSampleRate || reader.frames() == 0)
        throw Failure{AnalyzeErrorCode::InvalidAudio, "WAV file has no audio or an unsupported sample rate"};

    Song song{{}, reader.sampleRate(), reader.frames(), {}, {}};
    if (keepAudio) // WavReader has checked that the file is large enough to have these frames.
        song.mono.reserve(static_cast<std::size_t>(song.frames));
    const auto channels = static_cast<std::size_t>(reader.channels());
    LoudnessMeter meter(song.sampleRate, reader.channels());
    std::int64_t done = 0;
    for (std::span<const float> block; done < song.frames; done += static_cast<std::int64_t>(block.size() / channels))
    {
        control.report(static_cast<double>(done) / static_cast<double>(song.frames));
        check(reader.nextBlock(block, message));
        if (!keepAudio)
            continue;
        meter.add(block); // Here, because the mono mix loses what the channels cancel.
        for (std::size_t i = 0; i < block.size(); i += channels)
            song.mono.push_back(channels == 2 ? (block[i] + block[i + 1]) / 2 : block[i]);
    }
    check(reader.readRest(message));
    song.sha256 = hash.hexDigest();
    song.loudness = meter.result();
    return song;
}

// Everything is done by now, so an exception from the callback has nothing left to stop.
void reportDone(const AnalysisControl &control) noexcept
{
    try
    {
        control.report(1);
    }
    catch (...)
    {
    }
}

AnalyzeResult failed(AnalyzeErrorCode code, const char *message)
{
    AnalyzeResult result;
    result.error.emplace().code = code;
    try
    {
        result.error->message = message;
    }
    catch (...) // Memory may be what ran out. The code alone still says what happened.
    {
    }
    return result;
}

AnalyzeResult analyze(const AnalyzeOptions &options)
{
    if (options.wavPath.empty() || options.cacheDirectory.empty() || options.modelPath.empty())
        throw Failure{AnalyzeErrorCode::InvalidArgument, "WAV, cache and model paths are required"};
    const auto &control = options.control;
    control.throwIfCancelled();

    const auto found = readSong(options.wavPath, false, step(control, 0, 0.05));
    bool needsHarmony = false;
    auto previous = detail::loadAnalysis(options.cacheDirectory, found.sha256, found.sampleRate, found.frames,
                                         &needsHarmony);
    if (previous && !needsHarmony)
    {
        control.throwIfCancelled();
        reportDone(control);
        return {AnalyzeStatus::Ok, std::move(previous), {}, true};
    }

    // The file may have changed since the first reading, so from here on only the hash of this one counts.
    const auto song = readSong(options.wavPath, true, step(control, 0.05, 0.1));
    AudioAnalysis analysis{song.sha256, song.sampleRate, song.frames, {}, {}, {}, song.loudness};
    if (previous && previous->audioSha256 == song.sha256)
        analysis = std::move(*previous);
    else
    {
        analysis.beats = analyzeBeats(song.mono, song.sampleRate, options.modelPath, step(control, 0.1, 0.90));
        analysis.keyEnergy = analyzeKeyEnergy(song.mono, song.sampleRate, step(control, 0.90, 0.95));
        analysis.grid = buildBeatGrid(analysis.beats, analysis.keyEnergy.energy, song.frames, song.sampleRate);
    }
    analysis.harmony = analyzeChords(song.mono, song.sampleRate, analysis.beats.downbeats, step(control, 0.95, 0.99));

    const bool cached = detail::saveAnalysis(options.cacheDirectory, analysis, control);
    reportDone(control);
    return {AnalyzeStatus::Ok, std::move(analysis), {}, cached};
}
} // namespace

AnalyzeResult analyzeAudio(const AnalyzeOptions &options)
{
    try
    {
        return analyze(options);
    }
    catch (const AnalysisCancelled &)
    {
        return {AnalyzeStatus::Cancelled, {}, {}, false};
    }
    catch (const Failure &failure)
    {
        return failed(failure.code, failure.message.c_str());
    }
    catch (const BeatModelUnavailable &error)
    {
        return failed(AnalyzeErrorCode::ModelUnavailable, error.what());
    }
    catch (const std::exception &error)
    {
        return failed(AnalyzeErrorCode::InternalError, error.what());
    }
    catch (...)
    {
        return failed(AnalyzeErrorCode::InternalError, "Unknown failure during the analysis");
    }
}
} // namespace deejai::media
