#pragma once
#include "Fixture.h"
#include "Observe.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <iostream>
#include <juce_audio_devices/juce_audio_devices.h>
#include <string>
#include <thread>
#include <vector>

#if JUCE_WINDOWS
// Keeps captured input in RAM only and never writes device names to output.
// A physical output-to-input cable enables roundtrip measurement; without one,
// loopback_roundtrip_frames and loopback_roundtrip_ms are null.
struct Loopback : juce::AudioIODeviceCallback
{
    static constexpr std::size_t maxRecordedIntervals = 4096;
    static constexpr int markerLength = 1024;
    static constexpr int captureLength = 16384;

    juce::AudioIODeviceCallback &renderer;
    std::array<float, markerLength> marker{};
    std::array<float, captureLength> captured{};
    std::array<float, maxRecordedIntervals> intervalMs{};
    std::array<float, maxRecordedIntervals> renderMs{};

    int markerStartFrames = Fixture::rate;
    int position = 0;
    uint64_t callbacks = 0;
    uint64_t recordedCount = 0;
    uint64_t callbackGaps = 0;
    uint64_t lateCallbacks = 0;
    uint64_t overrunCallbacks = 0;
    double expectedBlockMs = 1000.0 * Fixture::block / Fixture::rate;
    double minIntervalMs = 1e9;
    double maxIntervalMs = 0.0;
    double maxRenderMs = 0.0;
    double lastScore = 0.0;
    float enginePeak = 0.0f;
    bool hasLastTimestamp = false;
    std::chrono::steady_clock::time_point lastTimestamp{};
    Counts counts{};

    explicit Loopback(juce::AudioIODeviceCallback &r) : renderer(r)
    {
        uint32_t state = 17;
        for (auto &v : marker)
        {
            state = 1664525u * state + 1013904223u;
            v = (state >> 31) ? 0.007f : -0.007f;
        }
    }

    void audioDeviceAboutToStart(juce::AudioIODevice *d) override
    {
        const double rate =
            (d && d->getCurrentSampleRate() > 0) ? d->getCurrentSampleRate() : static_cast<double>(Fixture::rate);
        const int block =
            (d && d->getCurrentBufferSizeSamples() > 0) ? d->getCurrentBufferSizeSamples() : Fixture::block;
        markerStartFrames = static_cast<int>(std::lround(rate));
        expectedBlockMs = 1000.0 * block / rate;
        position = 0;
        callbacks = 0;
        recordedCount = 0;
        callbackGaps = 0;
        lateCallbacks = 0;
        overrunCallbacks = 0;
        minIntervalMs = 1e9;
        maxIntervalMs = 0.0;
        maxRenderMs = 0.0;
        enginePeak = 0.0f;
        hasLastTimestamp = false;
        counts.reset();
        captured.fill(0.0f);
        renderer.audioDeviceAboutToStart(d);
    }

    void audioDeviceStopped() override
    {
        renderer.audioDeviceStopped();
    }

    void audioDeviceIOCallbackWithContext(const float *const *in, int ni, float *const *out, int no, int n,
                                          const juce::AudioIODeviceCallbackContext &ctx) override
    {
        const auto start = std::chrono::steady_clock::now();
        double dtMs = 0.0;
        const bool haveDt = hasLastTimestamp;
        if (haveDt)
        {
            dtMs = std::chrono::duration<double, std::milli>(start - lastTimestamp).count();
            minIntervalMs = std::min(minIntervalMs, dtMs);
            maxIntervalMs = std::max(maxIntervalMs, dtMs);
            if (dtMs > expectedBlockMs * 1.5)
                ++callbackGaps;
            if (dtMs > expectedBlockMs * 2.0)
                ++lateCallbacks;
        }
        lastTimestamp = start;
        hasLastTimestamp = true;

        // Observe allocations, locks, and waits strictly inside the engine callback.
        activeCounts = &counts;
        renderer.audioDeviceIOCallbackWithContext(nullptr, 0, out, no, n, ctx);
        activeCounts = nullptr;

        const auto end = std::chrono::steady_clock::now();
        const double procMs = std::chrono::duration<double, std::milli>(end - start).count();
        maxRenderMs = std::max(maxRenderMs, procMs);
        if (procMs > expectedBlockMs)
            ++overrunCallbacks;

        if (haveDt && recordedCount < maxRecordedIntervals)
        {
            intervalMs[static_cast<std::size_t>(recordedCount)] = static_cast<float>(dtMs);
            renderMs[static_cast<std::size_t>(recordedCount)] = static_cast<float>(procMs);
            ++recordedCount;
        }

        ++callbacks;
        for (int i = 0; i < n; ++i, ++position)
        {
            const int offset = position - markerStartFrames;
            if (ni > 0 && in && in[0] && offset >= 0 && offset < captureLength)
                captured[static_cast<std::size_t>(offset)] = in[0][i];
            for (int ch = 0; ch < no; ++ch)
            {
                if (!out || !out[ch])
                    continue;
                if (std::isfinite(out[ch][i]))
                    enginePeak = std::max(enginePeak, std::abs(out[ch][i]));
                const float value =
                    (offset >= 0 && offset < markerLength) ? marker[static_cast<std::size_t>(offset)] : out[ch][i];
                out[ch][i] = std::isfinite(value) ? std::clamp(value, -Fixture::ceiling, Fixture::ceiling) : 0.0f;
            }
        }
    }

    int latency()
    {
        int best = -1;
        double highest = 0.65;
        lastScore = 0.0;
        const double markerEnergy = static_cast<double>(markerLength) * 0.007 * 0.007;
        for (int lag = 0; lag <= captureLength - markerLength; ++lag)
        {
            double dot = 0.0;
            double energy = 0.0;
            for (int i = 0; i < markerLength; ++i)
            {
                const double v = captured[static_cast<std::size_t>(i + lag)];
                dot += v * marker[static_cast<std::size_t>(i)];
                energy += v * v;
            }
            if (energy < 1e-10)
                continue;
            const double score = std::abs(dot) / std::sqrt(energy * markerEnergy);
            if (score > lastScore)
                lastScore = score;
            if (score > highest)
            {
                highest = score;
                best = lag;
            }
        }
        return best;
    }
};

// Keep dispatching messages while measuring, as the real app does.
inline void waitDispatchingMessages(int seconds)
{
#if JUCE_MODAL_LOOPS_PERMITTED
    const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(seconds);
    while (std::chrono::steady_clock::now() < end)
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
#else
    std::this_thread::sleep_for(std::chrono::seconds(seconds));
#endif
}

inline double percentileOf(std::vector<float> &values, double p)
{
    if (values.empty())
        return 0.0;
    const auto idx = static_cast<std::size_t>(std::clamp(std::ceil(p * static_cast<double>(values.size())) - 1.0, 0.0,
                                                         static_cast<double>(values.size() - 1)));
    std::nth_element(values.begin(), values.begin() + static_cast<std::ptrdiff_t>(idx), values.end());
    return static_cast<double>(values[idx]);
}

inline bool measureWasapiMode(juce::WASAPIDeviceMode mode, juce::AudioIODeviceCallback &player, int durationSeconds,
                              bool withInput, int requestedBlock)
{
    std::unique_ptr<juce::AudioIODeviceType> type(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(mode));
    if (!type)
    {
        std::cout << "{\"status\":\"backend_unavailable\"}";
        return false;
    }
    type->scanForDevices();
    const auto outputNames = type->getDeviceNames(false);
    const int outputIndex = type->getDefaultDeviceIndex(false);
    if (outputIndex < 0 || outputIndex >= outputNames.size())
    {
        std::cout << "{\"status\":\"no_output_device\"}";
        return false;
    }
    const auto inputNames = withInput ? type->getDeviceNames(true) : juce::StringArray{};
    const int inputIndex = withInput ? type->getDefaultDeviceIndex(true) : -1;
    const bool hasInput = inputIndex >= 0 && inputIndex < inputNames.size();

    juce::BigInteger inputs, outputs;
    inputs.setBit(0);
    outputs.setRange(0, 2, true);

    bool duplexOpened = false;
    auto tryOpen = [&](bool duplex) -> std::unique_ptr<juce::AudioIODevice> {
        if (duplex && !hasInput)
            return nullptr;
        std::unique_ptr<juce::AudioIODevice> d(
            type->createDevice(outputNames[outputIndex], duplex ? inputNames[inputIndex] : juce::String{}));
        if (!d)
            return nullptr;
        if (d->open(duplex ? inputs : juce::BigInteger{}, outputs, Fixture::rate, requestedBlock).isNotEmpty())
        {
            return nullptr;
        }
        duplexOpened = duplex;
        return d;
    };

    auto device = tryOpen(true);
    if (!device)
        device = tryOpen(false);
    if (!device)
    {
        std::cout << "{\"status\":\"open_failed\"}";
        return false;
    }

    Loopback capture(player);
    const int xrunsBefore = device->getXRunCount();
    device->start(&capture);
    waitDispatchingMessages(durationSeconds);
    device->stop();
    const int xrunsAfter = device->getXRunCount();
    const double rate = device->getCurrentSampleRate();
    const int bufferFrames = device->getCurrentBufferSizeSamples();
    const int outLatFrames = device->getOutputLatencyInSamples();
    const int inLatFrames = duplexOpened ? device->getInputLatencyInSamples() : -1;
    device->close();

    const int loopbackFrames = duplexOpened ? capture.latency() : -1;
    const auto framesToMs = [rate](int frames) -> double {
        return rate > 0.0 ? (1000.0 * static_cast<double>(frames) / rate) : 0.0;
    };

    std::vector<float> intervals(capture.intervalMs.begin(),
                                 capture.intervalMs.begin() + static_cast<std::ptrdiff_t>(capture.recordedCount));
    std::vector<float> renders(capture.renderMs.begin(),
                               capture.renderMs.begin() + static_cast<std::ptrdiff_t>(capture.recordedCount));

    std::cout << std::setprecision(6);
    const bool audible = capture.enginePeak > 0.001f;
    std::cout << "{\"status\":\"" << (audible ? "ok" : "engine_silent") << "\""
              << ",\"engine_peak\":" << capture.enginePeak << ",\"requested_rate_hz\":" << Fixture::rate
              << ",\"requested_buffer_frames\":" << requestedBlock << ",\"accepted_rate_hz\":" << rate
              << ",\"accepted_buffer_frames\":" << bufferFrames
              << ",\"duplex_opened\":" << (duplexOpened ? "true" : "false")
              << ",\"driver_output_latency_frames\":" << outLatFrames
              << ",\"driver_output_latency_ms\":" << framesToMs(outLatFrames) << ",\"driver_input_latency_frames\":";
    if (inLatFrames >= 0)
        std::cout << inLatFrames << ",\"driver_input_latency_ms\":" << framesToMs(inLatFrames);
    else
        std::cout << "null,\"driver_input_latency_ms\":null";

    std::cout << ",\"loopback_roundtrip_frames\":";
    if (loopbackFrames >= 0)
        std::cout << loopbackFrames << ",\"loopback_roundtrip_ms\":" << framesToMs(loopbackFrames);
    else
        std::cout << "null,\"loopback_roundtrip_ms\":null";

    std::cout << ",\"loopback_correlation\":" << capture.lastScore << ",\"callbacks\":" << capture.callbacks
              << ",\"callbacks_expected\":" << std::lround(1000.0 * durationSeconds / capture.expectedBlockMs)
              << ",\"expected_block_ms\":" << capture.expectedBlockMs
              << ",\"interval_p50_ms\":" << percentileOf(intervals, 0.50)
              << ",\"interval_p95_ms\":" << percentileOf(intervals, 0.95)
              << ",\"interval_p99_ms\":" << percentileOf(intervals, 0.99)
              << ",\"interval_max_ms\":" << capture.maxIntervalMs
              << ",\"interval_min_ms\":" << (capture.recordedCount > 0 ? capture.minIntervalMs : 0.0)
              << ",\"render_p50_ms\":" << percentileOf(renders, 0.50)
              << ",\"render_p95_ms\":" << percentileOf(renders, 0.95)
              << ",\"render_p99_ms\":" << percentileOf(renders, 0.99) << ",\"render_max_ms\":" << capture.maxRenderMs
              << ",\"callback_gaps_over_1_5x\":" << capture.callbackGaps
              << ",\"late_callbacks_over_2x\":" << capture.lateCallbacks
              << ",\"overrun_callbacks\":" << capture.overrunCallbacks << ",\"driver_xruns_input\":";
    if (duplexOpened && xrunsBefore >= 0 && xrunsAfter >= xrunsBefore)
        std::cout << (xrunsAfter - xrunsBefore);
    else
        std::cout << "null";
    std::cout << ",\"audio_thread\":";
    writeCountsJson(std::cout, capture.counts);
    std::cout << "}";
    return capture.callbacks > 0 && audible;
}

inline int runWasapi(const char *engineName, juce::AudioIODeviceCallback &player, const ControlReport &controls,
                     int durationSeconds, bool withInput)
{
    durationSeconds = std::clamp(durationSeconds, 2, 15);
    std::cout << "{\"engine\":\"" << engineName << "\",\"duration_seconds_per_mode\":" << durationSeconds
              << ",\"signal_ceiling_dbfs\":" << (20.0 * std::log10(Fixture::ceiling))
              << ",\"captured_in_ram_only\":true"
              << ",\"driver_xruns_note\":\"JUCE WASAPI getXRunCount() only counts input "
                 "AUDCLNT_BUFFERFLAGS_DATA_DISCONTINUITY and returns -1 for output-only\""
              << ",\"controls\":";
    controls.writeJson(std::cout);
    std::cout << ",\"shared_256\":";
    const bool sharedOk =
        measureWasapiMode(juce::WASAPIDeviceMode::shared, player, durationSeconds, withInput, Fixture::block);
    std::cout << ",\"exclusive_256\":";
    const bool exclusiveOk =
        measureWasapiMode(juce::WASAPIDeviceMode::exclusive, player, durationSeconds, withInput, Fixture::block);
    // 10 ms, the usual Windows period, shows whether the driver keeps up when 256 frames do not work.
    std::cout << ",\"exclusive_480\":";
    const bool exclusive480Ok =
        measureWasapiMode(juce::WASAPIDeviceMode::exclusive, player, durationSeconds, withInput, 480);
    std::cout << "}\n";
    return !(sharedOk && exclusiveOk && exclusive480Ok);
}
#endif
