#include "BeatAnalysis.h"
#include "BeatAttacks.h"
#include "LogMel.h"
#include "PlatformFile.h"
#include "Sha256.h"

#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>
extern "C"
{
#include <libswresample/swresample.h>
}

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace deejai::media
{
std::string_view beatRuntimeVersion()
{
    // Windows can load its older system DLL. Check before any C++ wrapper dereferences the API.
    // Function-local static initialization serializes concurrent first calls.
    static const auto version = [] {
        const auto *base = OrtGetApiBase();
        const auto *api = base->GetApi(ORT_API_VERSION);
        if (!api)
            throw BeatModelUnavailable(std::string("Incompatible ONNX Runtime version: ") + base->GetVersionString());
        Ort::InitApi(api);
        return std::string_view(base->GetVersionString());
    }();
    return version;
}

namespace
{
using namespace detail;

std::vector<float> resample(std::span<const float> mono, int rate)
{
    AVChannelLayout layout = AV_CHANNEL_LAYOUT_MONO;
    SwrContext *raw = nullptr;
    const int status =
        swr_alloc_set_opts2(&raw, &layout, AV_SAMPLE_FMT_FLT, modelRate, &layout, AV_SAMPLE_FMT_FLT, rate, 0, nullptr);
    const auto release = [](SwrContext *p) { swr_free(&p); };
    std::unique_ptr<SwrContext, decltype(release)> context(raw, release);
    if (status < 0 || swr_init(raw) < 0)
        throw std::runtime_error("Cannot initialize beat resampler");

    std::vector<float> output;
    constexpr int blockSize = 32768;
    // A null input drains the filter delay after the final block.
    for (;;)
    {
        const int count = static_cast<int>(std::min<std::size_t>(mono.size(), blockSize));
        const int capacity = swr_get_out_samples(raw, count);
        if (capacity < 0)
            throw std::runtime_error("Invalid beat resampler capacity");
        const auto offset = output.size();
        output.resize(offset + capacity);
        auto *dst = reinterpret_cast<uint8_t *>(output.data() + offset);
        const auto *src = reinterpret_cast<const uint8_t *>(mono.data());
        const int written = swr_convert(raw, &dst, capacity, count ? &src : nullptr, count);
        if (written < 0)
            throw std::runtime_error("Beat resampling failed");
        output.resize(offset + written);
        if (!count && !written)
            return output;
        mono = mono.subspan(count);
    }
}

std::vector<std::uint8_t> readPinnedModel(const std::filesystem::path &path, const AnalysisControl &control)
{
    SourceFile file;
    std::string message;
    if (!file.open(path, message))
        throw BeatModelUnavailable(message);
    // Another file may be huge.
    constexpr std::uint64_t largestModel = 256U << 20;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(std::min(file.size(), largestModel)));
    Sha256 hash;
    std::size_t done = 0;
    for (std::size_t got = 0; done < bytes.size(); done += got)
    {
        control.throwIfCancelled();
        if (!file.read(bytes.data() + done, std::min<std::size_t>(bytes.size() - done, 1U << 20), got, message))
            throw BeatModelUnavailable(message);
        if (got == 0)
            break;
        hash.update(bytes.data() + done, got);
    }
    // The file may have become shorter meanwhile. Only what was read was checked.
    bytes.resize(done);
    if (hash.hexDigest() != DEEJAI_BEAT_MODEL_SHA256)
        throw BeatModelUnavailable("The file is not the expected beat model");
    return bytes;
}

#if defined(_WIN32)
// On Windows, unlike on Linux, a thread does not inherit the priority of the one that creates it. Without this, the
// workers of an analysis in the background would compete with the sound as equals.
OrtCustomThreadHandle startWorker(void *, OrtThreadWorkerFn work, void *argument)
{
    try
    {
        const int priority = ::GetThreadPriority(::GetCurrentThread());
        auto worker = std::make_unique<std::thread>([=] {
            ::SetThreadPriority(::GetCurrentThread(), priority);
            work(argument);
        });
        return reinterpret_cast<OrtCustomThreadHandle>(worker.release());
    }
    catch (...) // The runtime turns a null worker into its own error.
    {
        return nullptr;
    }
}

void joinWorker(OrtCustomThreadHandle handle)
{
    const std::unique_ptr<std::thread> worker(const_cast<std::thread *>(reinterpret_cast<const std::thread *>(handle)));
    worker->join();
}
#endif

// The runtime copies the weights, so the bytes of the file are gone before the memory peak of the analysis.
Ort::Session openModel(const Ort::Env &env, const std::filesystem::path &path, const AnalysisControl &control)
{
    const auto bytes = readPinnedModel(path, control);
    Ort::SessionOptions options;
    options.SetIntraOpNumThreads(4);
    options.DisableCpuMemArena();
#if defined(_WIN32)
    options.SetCustomCreateThreadFn(startWorker);
    options.SetCustomJoinThreadFn(joinWorker);
#endif
    return Ort::Session(env, bytes.data(), bytes.size(), options);
}

struct Logits
{
    std::vector<float> beats, downbeats;
};

Logits infer(std::span<const float> mel, Ort::Session &session, const AnalysisControl &control)
{
    const auto memory = Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeDefault);
    const char *inputs[] = {"spectrogram"};
    const char *outputs[] = {"beat_logits", "downbeat_logits"};

    constexpr int border = 6;
    constexpr int step = 1500 - 2 * border;
    const auto frames = static_cast<std::int64_t>(mel.size() / bands);
    Logits logits;
    logits.beats.resize(frames);
    logits.downbeats.resize(frames);
    // Align the last window to the end, then let earlier windows win overlaps as in final0.
    const auto windows = (frames - 1) / step + 1;
    for (auto index = windows - 1; index >= 0; --index)
    {
        control.throwIfCancelled();
        const auto length = std::min<std::int64_t>(frames, step);
        const auto start = std::min(index * step, frames - length);
        const auto first = std::max<std::int64_t>(0, start - border);
        const auto last = std::min(frames, start + length + border);
        const std::array<std::int64_t, 3> shape{1, length + 2 * border, bands};
        std::vector<float> chunk(shape[1] * bands);
        std::copy(mel.data() + first * bands, mel.data() + last * bands,
                  chunk.data() + (first - start + border) * bands);
        auto tensor = Ort::Value::CreateTensor<float>(memory, chunk.data(), chunk.size(), shape.data(), shape.size());
        auto result = session.Run(Ort::RunOptions{nullptr}, inputs, &tensor, 1, outputs, 2);
        std::copy_n(result[0].GetTensorData<float>() + border, length, logits.beats.data() + start);
        std::copy_n(result[1].GetTensorData<float>() + border, length, logits.downbeats.data() + start);
        control.report(static_cast<double>(windows - index) / static_cast<double>(windows));
    }
    return logits;
}

std::vector<double> peaks(std::span<const float> logits)
{
    std::vector<double> frames;
    for (std::size_t i = 0; i < logits.size(); ++i)
    {
        const auto first = i > 3 ? i - 3 : 0;
        const auto last = std::min(i + 4, logits.size());
        if (logits[i] <= 0 || logits[i] != *std::max_element(logits.data() + first, logits.data() + last))
            continue;

        const double frame = static_cast<double>(i);
        if (!frames.empty() && frame - frames.back() <= 1)
            frames.back() = (frame + frames.back()) / 2;
        else
            frames.push_back(frame);
    }
    for (auto &f : frames)
        f /= framesPerSecond;
    return frames;
}

double tempo(const std::vector<double> &beats)
{
    if (beats.size() < 2)
        return 0;
    std::vector<double> intervals;
    for (std::size_t i = 1; i < beats.size(); ++i)
        intervals.push_back(beats[i] - beats[i - 1]);
    auto valid = intervals;
    std::erase_if(valid, [](double d) { return d <= 0.15 || d >= 2; });
    auto &sorted = valid.empty() ? intervals : valid;
    std::sort(sorted.begin(), sorted.end());
    const double median = (sorted[(sorted.size() - 1) / 2] + sorted[sorted.size() / 2]) / 2;

    // Average regular intervals to reduce the 20 ms frame quantization error.
    double total = 0;
    int regular = 0;
    for (double d : valid)
        if (std::abs(d - median) <= 0.12 * median)
        {
            total += d;
            ++regular;
        }
    return 60 / (regular >= 4 ? total / regular : median);
}
} // namespace

BeatAnalysis detail::markBeats(std::span<const float> mono, int sampleRate, const std::filesystem::path &modelPath,
                               const AnalysisControl &control)
{
    if (sampleRate <= 0)
        throw std::invalid_argument("Invalid audio sample rate");
    if (mono.empty())
        return {};
    control.throwIfCancelled();
    beatRuntimeVersion();
    const Ort::Env env(ORT_LOGGING_LEVEL_WARNING, "deejAi");
    auto session = openModel(env, modelPath, control);
    const auto audio = resample(mono, sampleRate);
    if (audio.empty())
        return {};
    const auto logits = infer(detail::logMel(audio), session, control);
    const auto beats = peaks(logits.beats);
    BeatAnalysis result;
    result.bpm = tempo(beats);
    for (const double beat : beats)
        result.beats.push_back(std::llround(beat * sampleRate));

    // Snap bar starts to the closest beat, preferring the earlier beat on ties.
    for (double time : peaks(logits.downbeats))
    {
        auto it = std::lower_bound(beats.begin(), beats.end(), time);
        if (it != beats.begin() && (it == beats.end() || time - it[-1] <= *it - time))
            --it;
        if (it != beats.end())
            time = *it;
        const auto sample = std::llround(time * sampleRate);
        if (result.downbeats.empty() || sample != result.downbeats.back())
            result.downbeats.push_back(sample);
    }
    return result;
}

BeatAnalysis analyzeBeats(std::span<const float> mono, int sampleRate, const std::filesystem::path &modelPath,
                          const AnalysisControl &control)
{
    auto result = detail::markBeats(mono, sampleRate, modelPath, control);
    const auto moved = detail::moveToAttacks(result.beats, mono, sampleRate);
    if (moved == result.beats)
        return result;
    // Every bar start is one of the beats.
    for (auto &downbeat : result.downbeats)
        downbeat =
            moved[static_cast<std::size_t>(std::ranges::lower_bound(result.beats, downbeat) - result.beats.begin())];
    result.beats = moved;
    result.bpm = detail::steadyTempo(moved, sampleRate, result.bpm).value_or(result.bpm);
    return result;
}
} // namespace deejai::media
