// Risk test for Tracktion Engine time-stretch (F1-14, RF-17, RNF-03).
// Measures alignment (constant latency vs variable misalignment), gaps/clicks on loops/seeks/splices,
// proxy generation behavior, and real-time audio-thread cost (2 clips and 32 tracks x 4 effects).
#include "Observe.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <cstring> // signalsmith-linear/fft.h uses std::memcpy without including it.
#include <filesystem>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <numeric>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tracktion_engine/3rd_party/signalsmith-stretch/signalsmith-stretch.h>
#include <tracktion_engine/tracktion_engine.h>
#include <utility>
#include <vector>
#if JUCE_WINDOWS
#define NOMINMAX
#include <windows.h>
#endif

#ifndef DEEJAI_TRACKTION_V36_PATCHES
#define DEEJAI_TRACKTION_V36_PATCHES 0
#endif

namespace te = tracktion;
using Clock = std::chrono::steady_clock;

namespace
{
// Pass/fail criteria defined before running measurements (F1-14).
struct StretchCriteria
{
    static constexpr double maxVariableMisalignmentMs = 5.0;
    static constexpr double maxGapMs = 1.0;
    static constexpr int maxExtraClicksOverControl = 0;
    static constexpr int maxBlocksOverDeadline = 0;
    static constexpr std::uint64_t maxAudioThreadAllocations = 0;
};

constexpr int kSampleRate = 48000;
constexpr double kProjectBpm = 120.0;
constexpr double kClipABpm = 100.0;
constexpr double kClipBBpm = 128.0;
constexpr int kSourceBeats = 16;
constexpr int kClipLengthBeats = 20;   // > 16 so each auto-tempo clip also loops internally at beat 16
constexpr int kClipBStartBeat = 12;    // beats 12..20 overlap (8 beats playing together + splice)
constexpr int kRegionLoopBeats = 32;   // transport region loop: 0..32 beats (16.0 s at 120 BPM)
constexpr int kTotalLoopedBeats = 80;  // 2.5 passes of 32-beat loop (>= 64 beats required)
constexpr double kFreqClickA = 2000.0; // exact 1 cycle per 24-sample (0.5 ms) window at 48 kHz
constexpr double kFreqClickB = 4000.0; // exact 2 cycles per 24-sample window (orthogonal to 2000 Hz)
constexpr double kFreqToneA = 400.0;   // exact 240 cyc/beat @100 BPM, 200 cyc/beat @120 BPM
constexpr double kFreqToneB = 640.0;   // exact 300 cyc/beat @128 BPM, 320 cyc/beat @120 BPM
constexpr std::uint32_t kSeed = 0xDEEA1014u;
constexpr int kTimeoutMs = 15000;
constexpr double kClickCurvatureThreshold = 0.025; // ~10x analytic smooth ceiling (0.00244)
constexpr double kGapRmsFraction = 0.10;           // -20 dB drop relative to steady-state baseline
constexpr int kRmsWindowSamples = 24;              // 0.5 ms at 48 kHz
constexpr double kFarStartSeconds = 180.0;

double msBetween(Clock::time_point a, Clock::time_point b)
{
    return std::chrono::duration<double, std::milli>(b - a).count();
}

double beatsToSeconds(double beats, double bpm = kProjectBpm)
{
    return beats * 60.0 / bpm;
}

std::int64_t beatsToSamples(double beats, double bpm = kProjectBpm)
{
    return static_cast<std::int64_t>(std::llround(beatsToSeconds(beats, bpm) * kSampleRate));
}

struct ProbeBehaviour final : te::EngineBehaviour
{
    bool autoInitialiseDeviceManager() override
    {
        return false;
    }
    bool addSystemAudioIODeviceTypes() override
    {
        return false;
    }
};

struct ProbeStorage final : te::PropertyStorage
{
    explicit ProbeStorage(juce::File f) : te::PropertyStorage("deejai_stretch_probe"), folder(std::move(f))
    {
    }
    void flushSettingsToDisk() override
    {
    }
    juce::File getAppPrefsFolder() override
    {
        return folder;
    }
    juce::File folder;
};

double pump(int ms)
{
    const auto start = Clock::now();
    juce::MessageManager::getInstance()->runDispatchLoopUntil(ms);
    return msBetween(start, Clock::now());
}

template <typename Predicate> bool pumpUntil(Predicate &&pred, int maxMs = kTimeoutMs)
{
    const auto start = Clock::now();
    while (!pred())
    {
        if (msBetween(start, Clock::now()) >= maxMs)
            return false;
        juce::MessageManager::getInstance()->runDispatchLoopUntil(10);
    }
    return true;
}

void writeWav24Stereo(const juce::File &file, const juce::AudioBuffer<float> &buffer)
{
    if (file.existsAsFile())
        file.deleteFile();
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto writer = format.createWriterFor(stream, juce::AudioFormatWriterOptions{}
                                                     .withSampleRate(kSampleRate)
                                                     .withNumChannels(buffer.getNumChannels())
                                                     .withBitsPerSample(24));
    if (!writer || !writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()))
        throw std::runtime_error("failed to write synthetic WAV: " + file.getFullPathName().toStdString());
}

// Synthetic click-train: sharp 12 ms percussive tone burst at each beat.
// Tiny seeded dither prevents degenerate all-zero correlation windows in WSOLA stretchers.
juce::AudioBuffer<float> makeClickBuffer(double bpm, int numBeats, double burstFreqHz, std::uint32_t seed)
{
    const int totalSamples = static_cast<int>(beatsToSamples(numBeats, bpm));
    juce::AudioBuffer<float> buf(2, totalSamples);
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dither(-1e-5f, 1e-5f);
    for (int i = 0; i < totalSamples; ++i)
    {
        const float d = dither(rng);
        buf.setSample(0, i, d);
        buf.setSample(1, i, d);
    }

    const int burstLen = static_cast<int>(0.012 * kSampleRate); // 12 ms
    const int rampLen = static_cast<int>(0.0005 * kSampleRate); // 0.5 ms sharp attack
    for (int b = 0; b < numBeats; ++b)
    {
        const int start = static_cast<int>(beatsToSamples(b, bpm));
        for (int j = 0; j < burstLen && start + j < totalSamples; ++j)
        {
            const double t = static_cast<double>(j) / kSampleRate;
            const double env = (j < rampLen) ? (static_cast<double>(j) / rampLen) : std::exp(-(t - 0.0005) / 0.0025);
            const float s = static_cast<float>(0.45 * env * std::sin(2.0 * std::numbers::pi * burstFreqHz * t));
            buf.addSample(0, start + j, s);
            buf.addSample(1, start + j, s);
        }
    }
    return buf;
}

// Synthetic continuous quadrature sine/cosine tone (exact integer cycles per beat and loop).
juce::AudioBuffer<float> makeContinuousToneBuffer(double bpm, int numBeats, double freqHz, bool negateCos)
{
    const int totalSamples = static_cast<int>(beatsToSamples(numBeats, bpm));
    juce::AudioBuffer<float> buf(2, totalSamples);
    const double cosSign = negateCos ? -1.0 : 1.0;
    for (int i = 0; i < totalSamples; ++i)
    {
        const double phase = 2.0 * std::numbers::pi * freqHz * i / kSampleRate;
        buf.setSample(0, i, static_cast<float>(0.25 * std::sin(phase)));
        buf.setSample(1, i, static_cast<float>(0.25 * cosSign * std::cos(phase)));
    }
    return buf;
}

// Musical synthetic listening signal (kick + hi-hat transient + warm chord pad) for Ricardo's ear test.
juce::AudioBuffer<float> makeListeningBuffer(double bpm, int numBeats, double rootHz, std::uint32_t seed)
{
    const int totalSamples = static_cast<int>(beatsToSamples(numBeats, bpm));
    juce::AudioBuffer<float> buf(2, totalSamples);
    buf.clear();
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);

    // Continuous triad pad (root, major third, fifth) with exact loop-friendly ratios
    const std::array<double, 3> chord = {rootHz, rootHz * 1.25, rootHz * 1.5};
    for (int i = 0; i < totalSamples; ++i)
    {
        const double t = static_cast<double>(i) / kSampleRate;
        double l = 0.0, r = 0.0;
        for (std::size_t k = 0; k < chord.size(); ++k)
        {
            const double p = 2.0 * std::numbers::pi * chord[k] * t;
            l += 0.07 * std::sin(p);
            r += 0.07 * std::sin(p + (k == 1 ? 0.35 : -0.25));
        }
        buf.setSample(0, i, static_cast<float>(l));
        buf.setSample(1, i, static_cast<float>(r));
    }

    // Synthetic kick on every beat + crisp hat on offbeats
    const int kickLen = static_cast<int>(0.12 * kSampleRate);
    const int hatLen = static_cast<int>(0.025 * kSampleRate);
    for (int b = 0; b < numBeats; ++b)
    {
        const int kickStart = static_cast<int>(beatsToSamples(b, bpm));
        double phase = 0.0;
        for (int j = 0; j < kickLen && kickStart + j < totalSamples; ++j)
        {
            const double t = static_cast<double>(j) / kSampleRate;
            const double freq = 52.0 + 110.0 * std::exp(-t / 0.025);
            phase += 2.0 * std::numbers::pi * freq / kSampleRate;
            const double env = (j < 24 ? j / 24.0 : 1.0) * std::exp(-t / 0.045);
            const float s = static_cast<float>(0.32 * env * std::sin(phase));
            buf.addSample(0, kickStart + j, s);
            buf.addSample(1, kickStart + j, s);
        }
        const int hatStart = static_cast<int>(beatsToSamples(b + 0.5, bpm));
        float prev = 0.0f;
        for (int j = 0; j < hatLen && hatStart + j < totalSamples; ++j)
        {
            const double t = static_cast<double>(j) / kSampleRate;
            const float n = noise(rng);
            const float hp = n - prev;
            prev = n;
            const float s = static_cast<float>(0.10 * std::exp(-t / 0.008) * hp);
            buf.addSample(0, hatStart + j, s);
            buf.addSample(1, hatStart + j, s);
        }
    }
    return buf;
}

// Our own offline stretch, outside Tracktion: exact() compensates the algorithm latency.
juce::AudioBuffer<float> stretchOffline(const juce::AudioBuffer<float> &in, int outSamples)
{
    juce::AudioBuffer<float> out(in.getNumChannels(), outSamples);
    signalsmith::stretch::SignalsmithStretch<float> stretch(static_cast<long>(kSeed));
    stretch.presetDefault(in.getNumChannels(), static_cast<float>(kSampleRate));
    if (!stretch.exact(in.getArrayOfReadPointers(), in.getNumSamples(), out.getArrayOfWritePointers(), outSamples))
        throw std::runtime_error("source too short to stretch");
    return out;
}

// Stretches a loop so that its end runs into its start. Neighbouring repeats give the stretcher
// context on both sides. Its phases still differ between repeats, so a short crossfade hides the seam.
juce::AudioBuffer<float> stretchLoop(const juce::AudioBuffer<float> &loop, int outSamples)
{
    const int channels = loop.getNumChannels(), inSamples = loop.getNumSamples();
    juce::AudioBuffer<float> tiled(channels, 3 * inSamples);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < 3; ++i)
            tiled.copyFrom(ch, i * inSamples, loop, ch, 0, inSamples);
    const auto stretched = stretchOffline(tiled, 3 * outSamples);

    juce::AudioBuffer<float> out(channels, outSamples);
    constexpr int fade = kSampleRate / 100;
    for (int ch = 0; ch < channels; ++ch)
    {
        out.copyFrom(ch, 0, stretched, ch, outSamples, outSamples);
        for (int i = 0; i < fade; ++i)
        {
            const float mix = static_cast<float>(i + 1) / fade;
            const float lead = stretched.getSample(ch, outSamples - fade + i);
            const int at = outSamples - fade + i;
            out.setSample(ch, at, (1.0f - mix) * out.getSample(ch, at) + mix * lead);
        }
    }
    return out;
}

// The file handed to Tracktion. "prerendered" arrives already stretched and plays as plain audio.
template <typename MakeBuffer>
juce::AudioBuffer<float> makeSource(const std::string &engine, double bpm, MakeBuffer &&make)
{
    if (engine == "control")
        return make(kProjectBpm);
    if (engine == "prerendered")
        return stretchLoop(make(bpm), static_cast<int>(beatsToSamples(kSourceBeats)));
    return make(bpm);
}

// Quadrature demodulator envelope at targetFreqHz using a 24-sample (0.5 ms) boxcar.
// At 48 kHz, 2000 Hz (1 cycle) and 4000 Hz (2 cycles) are exactly orthogonal over 24 samples.
std::vector<double> computeNarrowbandEnvelope(const std::vector<float> &mono, double targetFreqHz)
{
    const std::size_t n = mono.size();
    std::vector<double> env(n, 0.0);
    if (n < static_cast<std::size_t>(kRmsWindowSamples))
        return env;

    std::vector<double> iBuf(n, 0.0);
    std::vector<double> qBuf(n, 0.0);
    const double w = 2.0 * std::numbers::pi * targetFreqHz / kSampleRate;
    for (std::size_t k = 0; k < n; ++k)
    {
        const double x = mono[k];
        iBuf[k] = x * std::cos(w * static_cast<double>(k));
        qBuf[k] = x * std::sin(w * static_cast<double>(k));
    }

    double sumI = 0.0, sumQ = 0.0;
    const double scale = 2.0 / static_cast<double>(kRmsWindowSamples);
    for (std::size_t k = 0; k < n; ++k)
    {
        sumI += iBuf[k];
        sumQ += qBuf[k];
        if (k >= static_cast<std::size_t>(kRmsWindowSamples))
        {
            sumI -= iBuf[k - kRmsWindowSamples];
            sumQ -= qBuf[k - kRmsWindowSamples];
        }
        const std::size_t center = (k >= static_cast<std::size_t>(kRmsWindowSamples / 2))
                                       ? (k - static_cast<std::size_t>(kRmsWindowSamples / 2))
                                       : 0;
        env[center] = scale * std::hypot(sumI, sumQ);
    }
    return env;
}

// Calibrate exact rising-edge 50% crossing offset (ms) on an ideal unstretched burst.
double calibrateOnsetOffsetMs(double freqHz)
{
    auto buf = makeClickBuffer(kProjectBpm, 2, freqHz, kSeed);
    std::vector<float> mono(static_cast<std::size_t>(buf.getNumSamples()));
    for (int i = 0; i < buf.getNumSamples(); ++i)
        mono[static_cast<std::size_t>(i)] = buf.getSample(0, i);
    const auto env = computeNarrowbandEnvelope(mono, freqHz);
    const int beat1 = static_cast<int>(beatsToSamples(1, kProjectBpm));
    int peakIdx = beat1;
    double peakVal = 0.0;
    for (int i = beat1 - 100; i < beat1 + 600 && i < static_cast<int>(env.size()); ++i)
    {
        if (i >= 0 && env[static_cast<std::size_t>(i)] > peakVal)
        {
            peakVal = env[static_cast<std::size_t>(i)];
            peakIdx = i;
        }
    }
    const double half = 0.5 * peakVal;
    int idx = peakIdx;
    while (idx > 0 && env[static_cast<std::size_t>(idx)] > half)
        --idx;
    const double v0 = env[static_cast<std::size_t>(idx)];
    const double v1 = env[static_cast<std::size_t>(idx + 1)];
    const double frac = (v1 > v0) ? (half - v0) / (v1 - v0) : 0.0;
    return (static_cast<double>(idx) + frac - static_cast<double>(beat1)) * 1000.0 / kSampleRate;
}

struct BeatMeasurement
{
    int beatIndex = 0;
    std::string zone;
    char track = 'A';
    bool detected = false;
    double errorMs = 0.0;
    double peakAmp = 0.0;
};

struct TimingSummary
{
    int expectedBeats = 0;
    int detectedBeats = 0;
    int missedBeats = 0;
    double medianMs = 0.0;
    double worstAbsMs = 0.0;
    double worstSignedMs = 0.0;
    double minMs = 0.0;
    double maxMs = 0.0;
    double stdDevMs = 0.0;
    double maxVariableMs = 0.0; // max |error - median|
};

TimingSummary summarizeErrors(const std::vector<BeatMeasurement> &beats, const std::string &zoneFilter = "",
                              char trackFilter = '\0')
{
    TimingSummary s;
    std::vector<double> vals;
    for (const auto &b : beats)
    {
        if (!zoneFilter.empty() && b.zone != zoneFilter)
            continue;
        if (trackFilter != '\0' && b.track != trackFilter)
            continue;
        ++s.expectedBeats;
        if (b.detected)
        {
            ++s.detectedBeats;
            vals.push_back(b.errorMs);
        }
        else
        {
            ++s.missedBeats;
        }
    }
    if (vals.empty())
        return s;

    auto sorted = vals;
    std::sort(sorted.begin(), sorted.end());
    s.minMs = sorted.front();
    s.maxMs = sorted.back();
    const std::size_t mid = sorted.size() / 2;
    s.medianMs = (sorted.size() % 2 == 1) ? sorted[mid] : 0.5 * (sorted[mid - 1] + sorted[mid]);

    double mean = 0.0;
    for (double v : vals)
    {
        mean += v;
        if (std::abs(v) > s.worstAbsMs)
        {
            s.worstAbsMs = std::abs(v);
            s.worstSignedMs = v;
        }
        s.maxVariableMs = std::max(s.maxVariableMs, std::abs(v - s.medianMs));
    }
    mean /= static_cast<double>(vals.size());
    double var = 0.0;
    for (double v : vals)
        var += (v - mean) * (v - mean);
    s.stdDevMs = std::sqrt(var / static_cast<double>(vals.size()));
    return s;
}

void writeTimingJson(std::ostream &out, const TimingSummary &s)
{
    out << "{\"expected\":" << s.expectedBeats << ",\"detected\":" << s.detectedBeats << ",\"missed\":" << s.missedBeats
        << ",\"median_ms\":" << s.medianMs << ",\"worst_abs_ms\":" << s.worstAbsMs
        << ",\"worst_signed_ms\":" << s.worstSignedMs << ",\"min_ms\":" << s.minMs << ",\"max_ms\":" << s.maxMs
        << ",\"stddev_ms\":" << s.stdDevMs << ",\"max_variable_ms\":" << s.maxVariableMs << "}";
}

// Detect onset error (ms) near expectedSample in envelope.
// Search window [-120 ms, +220 ms] catches large constant latencies (like Signalsmith's ~120-150 ms)
// without colliding with adjacent 500 ms beats at 120 BPM.
std::pair<bool, double> detectBeatOnset(const std::vector<double> &env, std::int64_t expectedSample,
                                        double calibratedOffsetMs, double minAmp, double &outPeak)
{
    const std::int64_t n = static_cast<std::int64_t>(env.size());
    const std::int64_t lo = std::max<std::int64_t>(0, expectedSample - static_cast<std::int64_t>(0.120 * kSampleRate));
    const std::int64_t hi =
        std::min<std::int64_t>(n - 1, expectedSample + static_cast<std::int64_t>(0.220 * kSampleRate));
    if (hi <= lo)
    {
        outPeak = 0.0;
        return {false, 0.0};
    }

    std::int64_t peakIdx = lo;
    double peakVal = 0.0;
    for (std::int64_t i = lo; i <= hi; ++i)
    {
        if (env[static_cast<std::size_t>(i)] > peakVal)
        {
            peakVal = env[static_cast<std::size_t>(i)];
            peakIdx = i;
        }
    }
    outPeak = peakVal;
    if (peakVal < minAmp)
        return {false, 0.0};

    const double half = 0.5 * peakVal;
    std::int64_t idx = peakIdx;
    while (idx > lo && env[static_cast<std::size_t>(idx)] > half)
        --idx;
    double pos = static_cast<double>(idx);
    if (idx + 1 <= peakIdx)
    {
        const double v0 = env[static_cast<std::size_t>(idx)];
        const double v1 = env[static_cast<std::size_t>(idx + 1)];
        if (v1 > v0)
            pos += (half - v0) / (v1 - v0);
    }
    const double errMs = (pos - static_cast<double>(expectedSample)) * 1000.0 / kSampleRate - calibratedOffsetMs;
    return {true, errMs};
}

struct ContinuityStats
{
    double maxGapMs = 0.0;
    int gapCountOver1Ms = 0;
    int clickCount = 0;
    double maxCurvature = 0.0;
};

void writeContinuityJson(std::ostream &out, const ContinuityStats &c)
{
    out << "{\"max_gap_ms\":" << c.maxGapMs << ",\"gaps_over_1ms\":" << c.gapCountOver1Ms
        << ",\"clicks\":" << c.clickCount << ",\"max_curvature\":" << c.maxCurvature << "}";
}

// Compute sliding 0.5 ms stereo RMS and global baseline RMS.
std::vector<double> computeStereoRms(const std::vector<float> &left, const std::vector<float> &right,
                                     double &outBaselineRms)
{
    const std::size_t n = std::min(left.size(), right.size());
    std::vector<double> rms(n, 0.0);
    if (n < static_cast<std::size_t>(kRmsWindowSamples))
    {
        outBaselineRms = 0.0;
        return rms;
    }

    double sumSq = 0.0;
    for (std::size_t i = 0; i < n; ++i)
    {
        const double e = static_cast<double>(left[i]) * left[i] + static_cast<double>(right[i]) * right[i];
        sumSq += e;
        if (i >= static_cast<std::size_t>(kRmsWindowSamples))
        {
            const std::size_t old = i - kRmsWindowSamples;
            sumSq -= static_cast<double>(left[old]) * left[old] + static_cast<double>(right[old]) * right[old];
        }
        const std::size_t dst = (i >= static_cast<std::size_t>(kRmsWindowSamples / 2))
                                    ? (i - static_cast<std::size_t>(kRmsWindowSamples / 2))
                                    : 0;
        rms[dst] = std::sqrt(std::max(0.0, sumSq) / static_cast<double>(kRmsWindowSamples));
    }
    // Fill the trailing half-window with the last valid RMS value so buffer tail is not treated as silence.
    const std::size_t lastValid = n - 1 - static_cast<std::size_t>(kRmsWindowSamples / 2);
    for (std::size_t i = lastValid + 1; i < n; ++i)
        rms[i] = rms[lastValid];

    // Median RMS skipping initial 0.5 s startup
    std::vector<double> sample;
    const std::size_t skip = std::min<std::size_t>(n / 4, static_cast<std::size_t>(0.5 * kSampleRate));
    sample.reserve((n - skip) / 16 + 1);
    for (std::size_t i = skip; i < n; i += 16)
        sample.push_back(rms[i]);
    if (sample.empty())
    {
        outBaselineRms = 0.0;
        return rms;
    }
    std::nth_element(sample.begin(), sample.begin() + static_cast<std::ptrdiff_t>(sample.size() / 2), sample.end());
    outBaselineRms = sample[sample.size() / 2];
    return rms;
}

ContinuityStats analyzeContinuityWindow(const std::vector<float> &left, const std::vector<float> &right,
                                        const std::vector<double> &rms, double baselineRms, std::int64_t startSample,
                                        std::int64_t endSample)
{
    ContinuityStats st;
    const std::int64_t n = static_cast<std::int64_t>(std::min(left.size(), right.size()));
    const std::int64_t s = std::max<std::int64_t>(2, startSample);
    const std::int64_t e = std::min<std::int64_t>(n, endSample);
    if (e <= s || baselineRms <= 1e-6)
        return st;

    const double gapThreshold = kGapRmsFraction * baselineRms;
    std::int64_t run = 0;
    const std::int64_t minGapSamples = static_cast<std::int64_t>(StretchCriteria::maxGapMs * kSampleRate / 1000.0);
    const std::int64_t debounceSamples = static_cast<std::int64_t>(0.005 * kSampleRate);
    std::int64_t lastClick = -debounceSamples;

    auto finishRun = [&](std::int64_t r) {
        if (r <= 0)
            return;
        // A W-sample sliding window stays below threshold only while all W samples lie inside the gap,
        // so r consecutive window hits correspond to (r + W - 1) contiguous silent samples.
        const std::int64_t spanSamples = r + kRmsWindowSamples - 1;
        const double ms = static_cast<double>(spanSamples) * 1000.0 / kSampleRate;
        st.maxGapMs = std::max(st.maxGapMs, ms);
        if (spanSamples > minGapSamples)
            ++st.gapCountOver1Ms;
    };

    for (std::int64_t i = s; i < e; ++i)
    {
        if (rms[static_cast<std::size_t>(i)] < gapThreshold)
        {
            ++run;
        }
        else
        {
            finishRun(run);
            run = 0;
        }

        const auto ui = static_cast<std::size_t>(i);
        const double d2L = std::abs(static_cast<double>(left[ui]) - 2.0 * left[ui - 1] + left[ui - 2]);
        const double d2R = std::abs(static_cast<double>(right[ui]) - 2.0 * right[ui - 1] + right[ui - 2]);
        const double d2 = std::max(d2L, d2R);
        st.maxCurvature = std::max(st.maxCurvature, d2);
        if (d2 > kClickCurvatureThreshold && (i - lastClick) >= debounceSamples)
        {
            ++st.clickCount;
            lastClick = i;
        }
    }
    finishRun(run);
    return st;
}

// Estimate pitch preservation (dominant frequency in Hz around expectedHz) using a fine DFT scan.
double measureToneFrequencyHz(const std::vector<float> &mono, std::int64_t startSample, std::int64_t numSamples,
                              double expectedHz)
{
    if (startSample < 0 || startSample + numSamples > static_cast<std::int64_t>(mono.size()) || numSamples < 4096)
        return 0.0;
    double bestFreq = expectedHz;
    double bestMag = -1.0;
    // Scan +-10% around expectedHz in 0.5 Hz steps (captures pitch shift errors cleanly)
    const double lo = expectedHz * 0.90;
    const double hi = expectedHz * 1.10;
    for (double f = lo; f <= hi; f += 0.5)
    {
        double re = 0.0, im = 0.0;
        const double w = 2.0 * std::numbers::pi * f / kSampleRate;
        for (std::int64_t i = 0; i < numSamples; ++i)
        {
            const double x = mono[static_cast<std::size_t>(startSample + i)];
            re += x * std::cos(w * static_cast<double>(i));
            im += x * std::sin(w * static_cast<double>(i));
        }
        const double mag = std::hypot(re, im);
        if (mag > bestMag)
        {
            bestMag = mag;
            bestFreq = f;
        }
    }
    return bestFreq;
}

// Positive control: validate that our timing, gap, and click detectors find known injected defects.
struct PositiveControlResult
{
    bool cleanTimingOk = false;
    bool delayDetectionOk = false;
    bool driftDetectionOk = false;
    bool gapDetectionOk = false;
    bool clickDetectionOk = false;
    double measuredDelayMs = 0.0;
    double measuredDelayVarMs = 0.0;
    double measuredDriftVarMs = 0.0;
    double measuredGapMs = 0.0;
    int measuredClicks = 0;

    bool allPassed() const noexcept
    {
        return cleanTimingOk && delayDetectionOk && driftDetectionOk && gapDetectionOk && clickDetectionOk;
    }
};

PositiveControlResult runPositiveControl()
{
    PositiveControlResult r;
    const double offsetA = calibrateOnsetOffsetMs(kFreqClickA);
    const double offsetB = calibrateOnsetOffsetMs(kFreqClickB);

    // 1. Clean 16-beat click signal at 120 BPM (A + B simultaneous -> verifies orthogonal separation)
    auto bufA = makeClickBuffer(kProjectBpm, 16, kFreqClickA, kSeed);
    auto bufB = makeClickBuffer(kProjectBpm, 16, kFreqClickB, kSeed + 1);
    const int n = bufA.getNumSamples();
    std::vector<float> mix(static_cast<std::size_t>(n), 0.0f);
    for (int i = 0; i < n; ++i)
        mix[static_cast<std::size_t>(i)] = bufA.getSample(0, i) + bufB.getSample(0, i);

    const auto envA = computeNarrowbandEnvelope(mix, kFreqClickA);
    const auto envB = computeNarrowbandEnvelope(mix, kFreqClickB);
    std::vector<BeatMeasurement> cleanBeats;
    for (int b = 0; b < 16; ++b)
    {
        double pk = 0.0;
        const auto [okA, errA] = detectBeatOnset(envA, beatsToSamples(b), offsetA, 0.05, pk);
        cleanBeats.push_back({b, "clean", 'A', okA, errA, pk});
        const auto [okB, errB] = detectBeatOnset(envB, beatsToSamples(b), offsetB, 0.05, pk);
        cleanBeats.push_back({b, "clean", 'B', okB, errB, pk});
    }
    const auto cleanSum = summarizeErrors(cleanBeats);
    r.cleanTimingOk = cleanSum.missedBeats == 0 && std::abs(cleanSum.medianMs) < 0.15 && cleanSum.maxVariableMs < 0.15;

    // 2. Inject constant +7.5 ms delay on Track B
    constexpr double injectedDelayMs = 7.5;
    const int delaySamples = static_cast<int>(std::llround(injectedDelayMs * kSampleRate / 1000.0));
    std::vector<float> delayedB(static_cast<std::size_t>(n + delaySamples), 0.0f);
    for (int i = 0; i < n; ++i)
        delayedB[static_cast<std::size_t>(i + delaySamples)] = bufB.getSample(0, i);
    const auto envDelayed = computeNarrowbandEnvelope(delayedB, kFreqClickB);
    std::vector<BeatMeasurement> delayBeats;
    for (int b = 0; b < 16; ++b)
    {
        double pk = 0.0;
        const auto [ok, err] = detectBeatOnset(envDelayed, beatsToSamples(b), offsetB, 0.05, pk);
        delayBeats.push_back({b, "delay", 'B', ok, err, pk});
    }
    const auto delaySum = summarizeErrors(delayBeats);
    r.measuredDelayMs = delaySum.medianMs;
    r.measuredDelayVarMs = delaySum.maxVariableMs;
    r.delayDetectionOk = delaySum.missedBeats == 0 && std::abs(delaySum.medianMs - injectedDelayMs) < 0.2 &&
                         delaySum.maxVariableMs < 0.2;

    // 3. Inject linear drift from 0 ms to +16.0 ms across 16 beats (variable deviation ~8.0 ms > 5.0 ms)
    std::vector<float> drifted(static_cast<std::size_t>(n + 4096), 0.0f);
    const int burstLen = static_cast<int>(0.012 * kSampleRate);
    const int rampLen = static_cast<int>(0.0005 * kSampleRate);
    for (int b = 0; b < 16; ++b)
    {
        const double shiftMs = static_cast<double>(b) * 1.0; // 0..15 ms -> median 7.5 ms, max deviation 7.5 ms
        const int start =
            static_cast<int>(beatsToSamples(b)) + static_cast<int>(std::llround(shiftMs * kSampleRate / 1000.0));
        for (int j = 0; j < burstLen && start + j < static_cast<int>(drifted.size()); ++j)
        {
            const double t = static_cast<double>(j) / kSampleRate;
            const double env = (j < rampLen) ? (static_cast<double>(j) / rampLen) : std::exp(-(t - 0.0005) / 0.0025);
            drifted[static_cast<std::size_t>(start + j)] +=
                static_cast<float>(0.45 * env * std::sin(2.0 * std::numbers::pi * kFreqClickA * t));
        }
    }
    const auto envDrift = computeNarrowbandEnvelope(drifted, kFreqClickA);
    std::vector<BeatMeasurement> driftBeats;
    for (int b = 0; b < 16; ++b)
    {
        double pk = 0.0;
        const auto [ok, err] = detectBeatOnset(envDrift, beatsToSamples(b), offsetA, 0.05, pk);
        driftBeats.push_back({b, "drift", 'A', ok, err, pk});
    }
    const auto driftSum = summarizeErrors(driftBeats);
    r.measuredDriftVarMs = driftSum.maxVariableMs;
    r.driftDetectionOk = driftSum.missedBeats == 0 && std::abs(driftSum.maxVariableMs - 7.5) < 0.3 &&
                         driftSum.maxVariableMs > StretchCriteria::maxVariableMisalignmentMs;

    // 4 & 5. Continuous tone with known 2.5 ms silence gap and a known step click
    auto tone = makeContinuousToneBuffer(kProjectBpm, 8, kFreqToneA, false);
    const int tn = tone.getNumSamples();
    std::vector<float> tL(static_cast<std::size_t>(tn));
    std::vector<float> tR(static_cast<std::size_t>(tn));
    for (int i = 0; i < tn; ++i)
    {
        tL[static_cast<std::size_t>(i)] = tone.getSample(0, i);
        tR[static_cast<std::size_t>(i)] = tone.getSample(1, i);
    }
    // Check clean tone first
    double baseRms = 0.0;
    auto cleanRms = computeStereoRms(tL, tR, baseRms);
    const auto cleanCont = analyzeContinuityWindow(tL, tR, cleanRms, baseRms, 2400, tn - 2400);

    // Inject 2.5 ms gap (120 samples) at t = 1.0 s
    constexpr double injectedGapMs = 2.5;
    const int gapSamples = static_cast<int>(std::llround(injectedGapMs * kSampleRate / 1000.0));
    for (int i = 0; i < gapSamples; ++i)
    {
        tL[static_cast<std::size_t>(kSampleRate + i)] = 0.0f;
        tR[static_cast<std::size_t>(kSampleRate + i)] = 0.0f;
    }
    // Inject a click (+0.20 impulse) at t = 2.0 s
    tL[static_cast<std::size_t>(2 * kSampleRate)] += 0.20f;

    auto defectRms = computeStereoRms(tL, tR, baseRms);
    const auto gapWin = analyzeContinuityWindow(tL, tR, defectRms, baseRms, kSampleRate - 2400, kSampleRate + 2400);
    const auto clickWin =
        analyzeContinuityWindow(tL, tR, defectRms, baseRms, 2 * kSampleRate - 2400, 2 * kSampleRate + 2400);

    r.measuredGapMs = gapWin.maxGapMs;
    r.measuredClicks = clickWin.clickCount;
    r.gapDetectionOk = cleanCont.maxGapMs == 0.0 && cleanCont.clickCount == 0 &&
                       std::abs(gapWin.maxGapMs - injectedGapMs) < 0.35 && gapWin.maxGapMs > StretchCriteria::maxGapMs;
    r.clickDetectionOk = clickWin.clickCount == 1;
    return r;
}

te::TimeStretcher::Mode parseEngine(std::string_view name)
{
    if (name == "control" || name == "prerendered")
        return te::TimeStretcher::disabled;
    if (name == "soundtouch")
        return te::TimeStretcher::soundtouchBetter;
    if (name == "soundtouch_normal")
        return te::TimeStretcher::soundtouchNormal;
    if (name == "signalsmith")
        return te::TimeStretcher::signalsmithDefault;
    if (name == "signalsmith_cheaper")
        return te::TimeStretcher::signalsmithCheaper;
    throw std::runtime_error("unknown engine: " + std::string(name));
}

bool waitForProxyReady(te::Engine &engine, te::WaveAudioClip &clip, int maxMs = 30000)
{
    if (!clip.usesTimeStretchedProxy())
        return true;
    const te::AudioFile proxyFile = clip.getPlaybackFile();
    clip.beginRenderingNewProxyIfNeeded();
    const bool ready = pumpUntil(
        [&] {
            return proxyFile.getFile().existsAsFile() && proxyFile.isValid() &&
                   !engine.getAudioFileManager().proxyGenerator.isProxyBeingGenerated(proxyFile);
        },
        maxMs);
    if (ready)
    {
        engine.getAudioFileManager().checkFileForChanges(proxyFile);
        pump(30);
    }
    return ready;
}

te::AudioFileCache::Reader::Ptr warmFileInCache(te::Engine &engine, const te::AudioFile &file)
{
    auto &cache = engine.getAudioFileManager().cache;
    auto reader = cache.createReader(file);
    if (!reader)
        return nullptr;
    juce::AudioBuffer<float> buf(std::max(1, file.getNumChannels()), 64);
    const auto ch = te::ChannelConfiguration::canonical(buf.getNumChannels());
    reader->readSamples(64, buf, ch, 0, ch, 5000);
    return reader;
}

struct EditRig
{
    juce::File folder;
    std::unique_ptr<te::Engine> engine;
    std::unique_ptr<te::Edit> edit;
    te::HostedAudioDeviceInterface *hosted = nullptr;
    int blockSize = 256;

    explicit EditRig(int block) : blockSize(block)
    {
        folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                     .getChildFile("deejai_stretch_" + juce::Uuid().toDashedString());
        folder.createDirectory();

        te::SmartThumbnail::setEnabled(false);
        engine = std::make_unique<te::Engine>(std::make_unique<ProbeStorage>(folder), nullptr,
                                              std::make_unique<ProbeBehaviour>());
        auto &h = engine->getDeviceManager().getHostedAudioDeviceInterface();
        te::HostedAudioDeviceInterface::Parameters params;
        params.sampleRate = kSampleRate;
        params.blockSize = blockSize;
        params.useMidiDevices = false;
        params.inputChannels = 0;
        params.outputChannels = 2;
        h.initialise(params);
        h.prepareToPlay(kSampleRate, blockSize);
        hosted = &h;

        edit = te::createEmptyEdit(*engine, folder.getChildFile("stretch.tracktionedit"));
        edit->playInStopEnabled = false;
        edit->tempoSequence.getTempos()[0]->setBpm(kProjectBpm);
    }

    ~EditRig()
    {
        if (edit)
            edit->getTransport().stop(false, false);
        edit.reset();
        engine.reset();
        folder.deleteRecursively();
    }

    void enableAudioOutput()
    {
        pump(150);
        if (auto *out = engine->getDeviceManager().getDefaultWaveOutDevice())
            engine->getDeviceManager().setDeviceEnabled(*out, true);
        edit->getTransport().ensureContextAllocated(true);
        edit->restartPlayback();
        pump(200);
    }

    te::WaveAudioClip *addSpliceClip(te::AudioTrack *track, const juce::String &name, const juce::File &wav,
                                     double startBeat, double lengthBeats, bool useProxy, te::TimeStretcher::Mode mode,
                                     bool applyFadeIn, bool applyFadeOut)
    {
        const auto startTime = te::TimePosition::fromSeconds(beatsToSeconds(startBeat));
        const auto lenDur = te::TimeDuration::fromSeconds(beatsToSeconds(lengthBeats));
        auto clip = track->insertWaveClip(name, wav, {{startTime, lenDur}, {}}, false);
        if (!clip)
            throw std::runtime_error("failed to insert clip");
        clip->setUsesProxy(useProxy);
        clip->setGainDB(0.0f);
        if (mode != te::TimeStretcher::disabled)
        {
            clip->setAutoTempo(true);
            clip->getLoopInfo().setNumBeats(kSourceBeats);
            clip->setTimeStretchMode(mode);
            clip->setLoopRangeBeats(
                {te::BeatPosition::fromBeats(0.0), te::BeatPosition::fromBeats(static_cast<double>(kSourceBeats))});
        }
        else
        {
            // Control: 120 BPM source, exact 16-beat loop, no time-stretch
            clip->setTimeStretchMode(te::TimeStretcher::disabled);
            clip->setLoopRange(
                {te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(beatsToSeconds(kSourceBeats))});
        }
        clip->setPosition({{startTime, startTime + lenDur}});
        if (applyFadeIn)
            clip->setFadeIn(te::TimeDuration::fromSeconds(beatsToSeconds(4.0)));
        if (applyFadeOut)
            clip->setFadeOut(te::TimeDuration::fromSeconds(beatsToSeconds(4.0)));
        return clip.get();
    }
};

struct CapturedStereo
{
    std::vector<float> left;
    std::vector<float> right;
    std::vector<float> mono;
};

CapturedStereo captureBlocks(te::HostedAudioDeviceInterface &hosted, int blockSize, std::int64_t numSamples)
{
    CapturedStereo out;
    out.left.resize(static_cast<std::size_t>(numSamples), 0.0f);
    out.right.resize(static_cast<std::size_t>(numSamples), 0.0f);
    out.mono.resize(static_cast<std::size_t>(numSamples), 0.0f);

    juce::AudioBuffer<float> buf(2, blockSize);
    juce::MidiBuffer midi;
    for (std::int64_t pos = 0; pos < numSamples; pos += blockSize)
    {
        const int count = static_cast<int>(std::min<std::int64_t>(blockSize, numSamples - pos));
        buf.clear();
        midi.clear();
        juce::AudioBuffer<float> view(buf.getArrayOfWritePointers(), 2, count);
        hosted.processBlock(view, midi);
        for (int i = 0; i < count; ++i)
        {
            const float l = view.getSample(0, i);
            const float r = view.getSample(1, i);
            const auto idx = static_cast<std::size_t>(pos + i);
            out.left[idx] = l;
            out.right[idx] = r;
            out.mono[idx] = 0.5f * (l + r);
        }
    }
    return out;
}

struct ProxyTimingReport
{
    double render16BeatsMs = 0.0;
    double render64BeatsMs = 0.0;
    double renderTwoClipsMs = 0.0;
    double whileGeneratingPeak = 0.0;
    int whileGeneratingBlocks = 0;
    int whileGeneratingSilentBlocks = 0;
    double timeToFirstAudioMs = -1.0;
    double switchMaxCurvature = 0.0;
    bool proxyReadyOk = false;
};

ProxyTimingReport measureProxyGeneration(te::TimeStretcher::Mode mode, int blockSize)
{
    ProxyTimingReport rep;
    if (mode == te::TimeStretcher::disabled)
    {
        rep.proxyReadyOk = true;
        return rep;
    }

    EditRig rig(blockSize);
    const auto wav16A = rig.folder.getChildFile("proxy16A.wav");
    const auto wav16B = rig.folder.getChildFile("proxy16B.wav");
    const auto wav64A = rig.folder.getChildFile("proxy64A.wav");
    writeWav24Stereo(wav16A, makeContinuousToneBuffer(kClipABpm, kSourceBeats, kFreqToneA, false));
    writeWav24Stereo(wav16B, makeContinuousToneBuffer(kClipBBpm, kSourceBeats, kFreqToneB, true));
    writeWav24Stereo(wav64A, makeContinuousToneBuffer(kClipABpm, 64, kFreqToneA, false));

    rig.edit->ensureNumberOfAudioTracks(3);
    auto tracks = te::getAudioTracks(*rig.edit);
    for (auto *t : tracks)
        t->getOutput().setOutputToDefaultDevice(false);

    // 1. Single 16-beat clip proxy render time
    {
        const auto t0 = Clock::now();
        auto *clip = rig.addSpliceClip(tracks[0], "p16", wav16A, 0.0, kSourceBeats, true, mode, false, false);
        const bool ok = waitForProxyReady(*rig.engine, *clip, 30000);
        rep.render16BeatsMs = msBetween(t0, Clock::now());
        rep.proxyReadyOk = ok;
        clip->removeFromParent();
    }

    // 2. Single 64-beat clip proxy render time
    {
        const auto t0 = Clock::now();
        auto clip = tracks[0]->insertWaveClip(
            "p64", wav64A,
            {{te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(beatsToSeconds(64))}, {}}, false);
        clip->setUsesProxy(true);
        clip->setAutoTempo(true);
        clip->getLoopInfo().setNumBeats(64);
        clip->setTimeStretchMode(mode);
        clip->setPosition({{te::TimePosition::fromSeconds(0.0), te::TimePosition::fromSeconds(beatsToSeconds(64))}});
        const bool ok = waitForProxyReady(*rig.engine, *clip, 30000);
        rep.render64BeatsMs = msBetween(t0, Clock::now());
        rep.proxyReadyOk = rep.proxyReadyOk && ok;
        clip->removeFromParent();
    }

    // 3. Two simultaneous clips + what is heard while proxy is generating and when it completes
    {
        // Use fresh files so proxy hashes cannot hit the previous cache
        const auto wavLiveA = rig.folder.getChildFile("proxyLiveA.wav");
        const auto wavLiveB = rig.folder.getChildFile("proxyLiveB.wav");
        writeWav24Stereo(wavLiveA, makeContinuousToneBuffer(kClipABpm, kSourceBeats, kFreqToneA, false));
        writeWav24Stereo(wavLiveB, makeContinuousToneBuffer(kClipBBpm, kSourceBeats, kFreqToneB, true));

        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setLoopRange(
            {te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats))});
        transport.looping = true;

        const auto t0 = Clock::now();
        auto *clipA = rig.addSpliceClip(tracks[0], "liveA", wavLiveA, 0.0, kClipLengthBeats, true, mode, false, false);
        auto *clipB = rig.addSpliceClip(tracks[1], "liveB", wavLiveB, kClipBStartBeat, kClipLengthBeats, true, mode,
                                        false, false);
        const te::AudioFile proxyA = clipA->getPlaybackFile();
        const te::AudioFile proxyB = clipB->getPlaybackFile();
        clipA->beginRenderingNewProxyIfNeeded();
        clipB->beginRenderingNewProxyIfNeeded();

        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);

        juce::AudioBuffer<float> buf(2, blockSize);
        juce::MidiBuffer midi;
        std::array<double, 2> prevL{0.0, 0.0};
        std::array<double, 2> prevR{0.0, 0.0};
        int sampleCount = 0;
        bool bothReady = false;
        int postReadyBlocks = 0;

        while (msBetween(t0, Clock::now()) < 20000.0)
        {
            juce::MessageManager::getInstance()->runDispatchLoopUntil(5);
            const bool aReady = proxyA.getFile().existsAsFile() && proxyA.isValid() &&
                                !rig.engine->getAudioFileManager().proxyGenerator.isProxyBeingGenerated(proxyA);
            const bool bReady = proxyB.getFile().existsAsFile() && proxyB.isValid() &&
                                !rig.engine->getAudioFileManager().proxyGenerator.isProxyBeingGenerated(proxyB);

            buf.clear();
            midi.clear();
            rig.hosted->processBlock(buf, midi);

            float peak = 0.0f;
            double blockCurv = 0.0;
            for (int i = 0; i < blockSize; ++i)
            {
                const double l = buf.getSample(0, i);
                const double r = buf.getSample(1, i);
                peak = std::max(peak, static_cast<float>(std::max(std::abs(l), std::abs(r))));
                if (sampleCount >= 2)
                {
                    blockCurv = std::max(blockCurv, std::abs(l - 2.0 * prevL[0] + prevL[1]));
                    blockCurv = std::max(blockCurv, std::abs(r - 2.0 * prevR[0] + prevR[1]));
                }
                prevL = {l, prevL[0]};
                prevR = {r, prevR[0]};
                ++sampleCount;
            }

            if (peak > 1e-4f && rep.timeToFirstAudioMs < 0.0)
                rep.timeToFirstAudioMs = msBetween(t0, Clock::now());

            if (!aReady)
            {
                ++rep.whileGeneratingBlocks;
                rep.whileGeneratingPeak = std::max(rep.whileGeneratingPeak, static_cast<double>(peak));
                if (peak < 1e-6f)
                    ++rep.whileGeneratingSilentBlocks;
            }

            if (aReady && bReady)
            {
                if (!bothReady)
                {
                    bothReady = true;
                    rep.renderTwoClipsMs = msBetween(t0, Clock::now());
                }
                rep.switchMaxCurvature = std::max(rep.switchMaxCurvature, blockCurv);
                if (++postReadyBlocks >= 40)
                    break;
            }
        }
        rep.proxyReadyOk = rep.proxyReadyOk && bothReady;
        transport.stop(false, false);
    }

    return rep;
}

struct AlignmentAndGlitchReport
{
    std::string engineName;
    std::string modeName;
    int blockSize = 256;
    bool v36Patches = DEEJAI_TRACKTION_V36_PATCHES != 0;
    bool proxyReadyOk = true;
    TimingSummary allBeats;
    TimingSummary trackABeats;
    TimingSummary trackBBeats;
    TimingSummary clipStart;
    TimingSummary middle;
    TimingSummary clipLoop;
    TimingSummary splice;
    TimingSummary afterLoop;
    TimingSummary afterSeek;
    double interClipLatencyDiffMs = 0.0;

    double baselineToneRms = 0.0;
    double measuredFreqA = 0.0;
    double measuredFreqB = 0.0;
    ContinuityStats playStart;
    ContinuityStats clipLoopCont;
    ContinuityStats spliceCont;
    ContinuityStats loopWrapCont;
    ContinuityStats seekCont;
    ContinuityStats overallSteady;

    ProxyTimingReport proxyReport;
};

AlignmentAndGlitchReport runAlignmentAndGlitch(const std::string &engineName, const std::string &modeName,
                                               int blockSize, const std::string &exportWavDir = "")
{
    AlignmentAndGlitchReport rep;
    rep.engineName = engineName;
    rep.modeName = modeName;
    rep.blockSize = blockSize;

    const auto mode = parseEngine(engineName);
    const bool useProxy = (modeName == "proxy");

    // --- Part 1: Click-train timing measurement (hosted block-by-block) ---
    {
        EditRig rig(blockSize);
        const auto wavA = rig.folder.getChildFile("clickA.wav");
        const auto wavB = rig.folder.getChildFile("clickB.wav");
        writeWav24Stereo(wavA, makeSource(engineName, kClipABpm, [](double bpm) {
                             return makeClickBuffer(bpm, kSourceBeats, kFreqClickA, kSeed);
                         }));
        writeWav24Stereo(wavB, makeSource(engineName, kClipBBpm, [](double bpm) {
                             return makeClickBuffer(bpm, kSourceBeats, kFreqClickB, kSeed + 1);
                         }));

        rig.edit->ensureNumberOfAudioTracks(2);
        auto tracks = te::getAudioTracks(*rig.edit);
        tracks[0]->getOutput().setOutputToDefaultDevice(false);
        tracks[1]->getOutput().setOutputToDefaultDevice(false);

        auto *clipA = rig.addSpliceClip(tracks[0], "A", wavA, 0.0, kClipLengthBeats, useProxy, mode, false, false);
        auto *clipB =
            rig.addSpliceClip(tracks[1], "B", wavB, kClipBStartBeat, kClipLengthBeats, useProxy, mode, false, false);

        if (useProxy && mode != te::TimeStretcher::disabled)
        {
            rep.proxyReadyOk = waitForProxyReady(*rig.engine, *clipA) && waitForProxyReady(*rig.engine, *clipB);
        }

        // Warm readers so cold disk mapping doesn't mask stretcher behavior (issue #556 noted separately).
        auto warmA = warmFileInCache(*rig.engine, clipA->getPlaybackFile());
        auto warmB = warmFileInCache(*rig.engine, clipB->getPlaybackFile());

        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setLoopRange(
            {te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats))});
        transport.looping = true;
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(100);

        // Capture 80 beats (2.5 passes of 32-beat loop) + 0.5 s tail for delayed beats
        const std::int64_t loopedSamples = beatsToSamples(kTotalLoopedBeats) + kSampleRate / 2;
        const auto loopedCap = captureBlocks(*rig.hosted, blockSize, loopedSamples);

        const double offA = calibrateOnsetOffsetMs(kFreqClickA);
        const double offB = calibrateOnsetOffsetMs(kFreqClickB);
        const auto envA = computeNarrowbandEnvelope(loopedCap.mono, kFreqClickA);
        const auto envB = computeNarrowbandEnvelope(loopedCap.mono, kFreqClickB);

        std::vector<BeatMeasurement> beats;
        beats.reserve(160);

        for (int b = 0; b < kTotalLoopedBeats; ++b)
        {
            const int inLoop = b % kRegionLoopBeats;
            const std::int64_t expectedSample = beatsToSamples(b);

            auto classifyZone = [&](int loopBeat, char track) -> std::string {
                if (b >= kRegionLoopBeats && loopBeat < 4)
                    return "after_loop";
                if (b < 4 && track == 'A')
                    return "clip_start";
                if (b >= kClipBStartBeat && b < kClipBStartBeat + 4 && track == 'B')
                    return "clip_start";
                if ((track == 'A' && loopBeat == kSourceBeats) ||
                    (track == 'B' && loopBeat == kClipBStartBeat + kSourceBeats))
                    return "clip_loop";
                if (loopBeat >= kClipBStartBeat && loopBeat < kClipLengthBeats)
                    return "splice";
                return "middle";
            };

            if (inLoop < kClipLengthBeats)
            {
                double pk = 0.0;
                const auto [ok, err] = detectBeatOnset(envA, expectedSample, offA, 0.035, pk);
                beats.push_back({b, classifyZone(inLoop, 'A'), 'A', ok, err, pk});
            }
            if (inLoop >= kClipBStartBeat && inLoop < kClipBStartBeat + kClipLengthBeats)
            {
                double pk = 0.0;
                const auto [ok, err] = detectBeatOnset(envB, expectedSample, offB, 0.035, pk);
                beats.push_back({b, classifyZone(inLoop, 'B'), 'B', ok, err, pk});
            }
        }

        // Now perform 3 seeks during playback (beat 6 [A], beat 15 [splice A+B], beat 22 [B])
        const std::array<int, 3> seekTargets = {6, 15, 22};
        for (int seekBeat : seekTargets)
        {
            transport.setPosition(te::TimePosition::fromSeconds(beatsToSeconds(seekBeat)));
            pump(20);
            const auto seekCap = captureBlocks(*rig.hosted, blockSize, beatsToSamples(8) + kSampleRate / 2);
            const auto sEnvA = computeNarrowbandEnvelope(seekCap.mono, kFreqClickA);
            const auto sEnvB = computeNarrowbandEnvelope(seekCap.mono, kFreqClickB);
            for (int db = 0; db < 4; ++db)
            {
                const int tb = (seekBeat + db) % kRegionLoopBeats;
                const std::int64_t expSample = beatsToSamples(db);
                if (tb < kClipLengthBeats)
                {
                    double pk = 0.0;
                    const auto [ok, err] = detectBeatOnset(sEnvA, expSample, offA, 0.035, pk);
                    beats.push_back({seekBeat + db, "after_seek", 'A', ok, err, pk});
                }
                if (tb >= kClipBStartBeat && tb < kClipBStartBeat + kClipLengthBeats)
                {
                    double pk = 0.0;
                    const auto [ok, err] = detectBeatOnset(sEnvB, expSample, offB, 0.035, pk);
                    beats.push_back({seekBeat + db, "after_seek", 'B', ok, err, pk});
                }
            }
        }

        transport.stop(false, false);

        rep.allBeats = summarizeErrors(beats);
        rep.trackABeats = summarizeErrors(beats, "", 'A');
        rep.trackBBeats = summarizeErrors(beats, "", 'B');
        rep.clipStart = summarizeErrors(beats, "clip_start");
        rep.middle = summarizeErrors(beats, "middle");
        rep.clipLoop = summarizeErrors(beats, "clip_loop");
        rep.splice = summarizeErrors(beats, "splice");
        rep.afterLoop = summarizeErrors(beats, "after_loop");
        rep.afterSeek = summarizeErrors(beats, "after_seek");
        if (rep.trackABeats.detectedBeats > 0 && rep.trackBBeats.detectedBeats > 0)
            rep.interClipLatencyDiffMs = std::abs(rep.trackABeats.medianMs - rep.trackBBeats.medianMs);
    }

    // --- Part 2: Continuous tone gap & click measurement (hosted block-by-block) ---
    {
        EditRig rig(blockSize);
        const auto wavA = rig.folder.getChildFile("toneA.wav");
        const auto wavB = rig.folder.getChildFile("toneB.wav");
        writeWav24Stereo(wavA, makeSource(engineName, kClipABpm, [](double bpm) {
                             return makeContinuousToneBuffer(bpm, kSourceBeats, kFreqToneA, false);
                         }));
        writeWav24Stereo(wavB, makeSource(engineName, kClipBBpm, [](double bpm) {
                             return makeContinuousToneBuffer(bpm, kSourceBeats, kFreqToneB, true);
                         }));

        rig.edit->ensureNumberOfAudioTracks(2);
        auto tracks = te::getAudioTracks(*rig.edit);
        tracks[0]->getOutput().setOutputToDefaultDevice(false);
        tracks[1]->getOutput().setOutputToDefaultDevice(false);

        // Apply 4-beat crossfade on the splice (B fades in beats 12..16, A fades out beats 16..20)
        auto *clipA = rig.addSpliceClip(tracks[0], "A", wavA, 0.0, kClipLengthBeats, useProxy, mode, false, true);
        auto *clipB =
            rig.addSpliceClip(tracks[1], "B", wavB, kClipBStartBeat, kClipLengthBeats, useProxy, mode, true, false);

        if (useProxy && mode != te::TimeStretcher::disabled)
        {
            rep.proxyReadyOk =
                rep.proxyReadyOk && waitForProxyReady(*rig.engine, *clipA) && waitForProxyReady(*rig.engine, *clipB);
        }

        auto warmA = warmFileInCache(*rig.engine, clipA->getPlaybackFile());
        auto warmB = warmFileInCache(*rig.engine, clipB->getPlaybackFile());

        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setLoopRange(
            {te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats))});
        transport.looping = true;
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(100);

        const std::int64_t loopedSamples = beatsToSamples(kTotalLoopedBeats);
        const auto cap = captureBlocks(*rig.hosted, blockSize, loopedSamples);

        double baseRms = 0.0;
        const auto rms = computeStereoRms(cap.left, cap.right, baseRms);
        rep.baselineToneRms = baseRms;

        // Verify pitch preservation (RF-17: sem mudar o tom) on steady middle sections
        rep.measuredFreqA = measureToneFrequencyHz(cap.left, beatsToSamples(4), kSampleRate, kFreqToneA);
        rep.measuredFreqB = measureToneFrequencyHz(cap.left, beatsToSamples(22), kSampleRate, kFreqToneB);

        const std::int64_t halfWin = static_cast<std::int64_t>(0.250 * kSampleRate);
        rep.playStart = analyzeContinuityWindow(cap.left, cap.right, rms, baseRms, 2,
                                                static_cast<std::int64_t>(0.400 * kSampleRate));

        auto mergeStats = [](ContinuityStats &dst, const ContinuityStats &src) {
            dst.maxGapMs = std::max(dst.maxGapMs, src.maxGapMs);
            dst.gapCountOver1Ms += src.gapCountOver1Ms;
            dst.clickCount += src.clickCount;
            dst.maxCurvature = std::max(dst.maxCurvature, src.maxCurvature);
        };

        // Internal clip loops: Track A at beat 16 (and 48), Track B at beat 28 (and 60)
        for (int b : {16, 28, 48, 60})
        {
            const auto center = beatsToSamples(b);
            mergeStats(rep.clipLoopCont,
                       analyzeContinuityWindow(cap.left, cap.right, rms, baseRms, center - halfWin, center + halfWin));
        }

        // Splice windows (beats 12..20 in pass 1 and pass 2)
        for (int pass : {0, 1})
        {
            const auto s = beatsToSamples(pass * kRegionLoopBeats + kClipBStartBeat) - halfWin / 2;
            const auto e = beatsToSamples(pass * kRegionLoopBeats + kClipLengthBeats) + halfWin / 2;
            mergeStats(rep.spliceCont, analyzeContinuityWindow(cap.left, cap.right, rms, baseRms, s, e));
        }

        // Transport loop wrap windows (beat 32 and beat 64)
        for (int b : {32, 64})
        {
            const auto center = beatsToSamples(b);
            mergeStats(rep.loopWrapCont,
                       analyzeContinuityWindow(cap.left, cap.right, rms, baseRms, center - halfWin, center + halfWin));
        }

        // Overall steady state (after initial 0.5 s)
        rep.overallSteady = analyzeContinuityWindow(cap.left, cap.right, rms, baseRms, kSampleRate / 2, loopedSamples);

        // Seek continuity: capture 0.25 s before seek + immediate seek + 0.50 s after seek
        const std::array<int, 3> seekTargets = {6, 15, 22};
        for (int seekBeat : seekTargets)
        {
            const auto pre = captureBlocks(*rig.hosted, blockSize, halfWin);
            transport.setPosition(te::TimePosition::fromSeconds(beatsToSeconds(seekBeat)));
            const auto post = captureBlocks(*rig.hosted, blockSize, 2 * halfWin);

            std::vector<float> joinedL = pre.left;
            joinedL.insert(joinedL.end(), post.left.begin(), post.left.end());
            std::vector<float> joinedR = pre.right;
            joinedR.insert(joinedR.end(), post.right.begin(), post.right.end());
            double dummy = 0.0;
            const auto jRms = computeStereoRms(joinedL, joinedR, dummy);
            mergeStats(rep.seekCont,
                       analyzeContinuityWindow(joinedL, joinedR, jRms, baseRms, halfWin / 2, 2 * halfWin));
        }

        transport.stop(false, false);
    }

    // --- Part 3: Proxy generation timing & audio-while-generating (proxy mode only) ---
    if (useProxy && mode != te::TimeStretcher::disabled)
        rep.proxyReport = measureProxyGeneration(mode, blockSize);

    // --- Optional Part 4: Export musical listening WAV for Ricardo ---
    if (!exportWavDir.empty())
    {
        EditRig rig(blockSize);
        const auto wavA = rig.folder.getChildFile("musicA.wav");
        const auto wavB = rig.folder.getChildFile("musicB.wav");
        writeWav24Stereo(wavA, makeSource(engineName, kClipABpm, [](double bpm) {
                             return makeListeningBuffer(bpm, kSourceBeats, 220.0, kSeed + 10);
                         }));
        writeWav24Stereo(wavB, makeSource(engineName, kClipBBpm, [](double bpm) {
                             return makeListeningBuffer(bpm, kSourceBeats, 277.18, kSeed + 20);
                         }));

        rig.edit->ensureNumberOfAudioTracks(2);
        auto tracks = te::getAudioTracks(*rig.edit);
        tracks[0]->getOutput().setOutputToDefaultDevice(false);
        tracks[1]->getOutput().setOutputToDefaultDevice(false);

        auto *clipA = rig.addSpliceClip(tracks[0], "A", wavA, 0.0, kClipLengthBeats, useProxy, mode, false, true);
        auto *clipB =
            rig.addSpliceClip(tracks[1], "B", wavB, kClipBStartBeat, kClipLengthBeats, useProxy, mode, true, false);
        if (useProxy && mode != te::TimeStretcher::disabled)
        {
            waitForProxyReady(*rig.engine, *clipA);
            waitForProxyReady(*rig.engine, *clipB);
        }
        auto warmA = warmFileInCache(*rig.engine, clipA->getPlaybackFile());
        auto warmB = warmFileInCache(*rig.engine, clipB->getPlaybackFile());

        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setLoopRange(
            {te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats))});
        transport.looping = true;
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(100);

        // 48 beats (1.5 passes -> covers start, clip loop, splice, and transport loop wrap)
        const auto cap = captureBlocks(*rig.hosted, blockSize, beatsToSamples(48));
        transport.stop(false, false);

        juce::File outDir(exportWavDir);
        outDir.createDirectory();
        const std::string tag =
            std::string(DEEJAI_TRACKTION_V36_PATCHES ? "v36_" : "base_") + engineName + "_" + modeName + ".wav";
        juce::AudioBuffer<float> outBuf(2, static_cast<int>(cap.left.size()));
        for (int i = 0; i < outBuf.getNumSamples(); ++i)
        {
            outBuf.setSample(0, i, cap.left[static_cast<std::size_t>(i)]);
            outBuf.setSample(1, i, cap.right[static_cast<std::size_t>(i)]);
        }
        writeWav24Stereo(outDir.getChildFile(tag), outBuf);
    }

    return rep;
}

void writeAlignmentJson(std::ostream &out, const AlignmentAndGlitchReport &r)
{
    const bool varOk =
        r.allBeats.missedBeats == 0 && r.allBeats.maxVariableMs <= StretchCriteria::maxVariableMisalignmentMs;
    const bool gapOk =
        r.overallSteady.maxGapMs <= StretchCriteria::maxGapMs && r.loopWrapCont.maxGapMs <= StretchCriteria::maxGapMs &&
        r.clipLoopCont.maxGapMs <= StretchCriteria::maxGapMs && r.spliceCont.maxGapMs <= StretchCriteria::maxGapMs;

    out << std::setprecision(6);
    out << "{\"engine\":\"" << r.engineName << "\",\"mode\":\"" << r.modeName << "\",\"block\":" << r.blockSize
        << ",\"v36_patches\":" << (r.v36Patches ? "true" : "false")
        << ",\"proxy_ready_ok\":" << (r.proxyReadyOk ? "true" : "false")
        << ",\"criteria\":{\"max_variable_ms\":" << StretchCriteria::maxVariableMisalignmentMs
        << ",\"max_gap_ms\":" << StretchCriteria::maxGapMs
        << ",\"max_extra_clicks\":" << StretchCriteria::maxExtraClicksOverControl << "},\"timing\":{\"all\":";
    writeTimingJson(out, r.allBeats);
    out << ",\"track_a\":";
    writeTimingJson(out, r.trackABeats);
    out << ",\"track_b\":";
    writeTimingJson(out, r.trackBBeats);
    out << ",\"inter_clip_latency_diff_ms\":" << r.interClipLatencyDiffMs << ",\"clip_start\":";
    writeTimingJson(out, r.clipStart);
    out << ",\"middle\":";
    writeTimingJson(out, r.middle);
    out << ",\"clip_loop\":";
    writeTimingJson(out, r.clipLoop);
    out << ",\"splice\":";
    writeTimingJson(out, r.splice);
    out << ",\"after_loop\":";
    writeTimingJson(out, r.afterLoop);
    out << ",\"after_seek\":";
    writeTimingJson(out, r.afterSeek);
    out << "},\"pitch\":{\"expected_a_hz\":" << kFreqToneA << ",\"measured_a_hz\":" << r.measuredFreqA
        << ",\"expected_b_hz\":" << kFreqToneB << ",\"measured_b_hz\":" << r.measuredFreqB
        << "},\"continuity\":{\"baseline_rms\":" << r.baselineToneRms << ",\"play_start\":";
    writeContinuityJson(out, r.playStart);
    out << ",\"clip_loop\":";
    writeContinuityJson(out, r.clipLoopCont);
    out << ",\"splice\":";
    writeContinuityJson(out, r.spliceCont);
    out << ",\"loop_wrap\":";
    writeContinuityJson(out, r.loopWrapCont);
    out << ",\"seek\":";
    writeContinuityJson(out, r.seekCont);
    out << ",\"overall_steady\":";
    writeContinuityJson(out, r.overallSteady);
    out << "},\"proxy\":{\"render_16_beats_ms\":" << r.proxyReport.render16BeatsMs
        << ",\"render_64_beats_ms\":" << r.proxyReport.render64BeatsMs
        << ",\"render_two_clips_ms\":" << r.proxyReport.renderTwoClipsMs
        << ",\"while_generating_peak\":" << r.proxyReport.whileGeneratingPeak
        << ",\"while_generating_blocks\":" << r.proxyReport.whileGeneratingBlocks
        << ",\"while_generating_silent_blocks\":" << r.proxyReport.whileGeneratingSilentBlocks
        << ",\"time_to_first_audio_ms\":" << r.proxyReport.timeToFirstAudioMs
        << ",\"switch_max_curvature\":" << r.proxyReport.switchMaxCurvature
        << ",\"proxy_ready_ok\":" << (r.proxyReport.proxyReadyOk ? "true" : "false")
        << "},\"timing_criteria_passed\":" << (varOk ? "true" : "false")
        << ",\"gap_criteria_passed\":" << (gapOk ? "true" : "false") << "}\n";
}

// --- Real-time audio thread load probe (paced high-priority thread, Observe.h) ---
struct RtPhaseStats
{
    std::vector<double> computeMs;
    int silentBlocks = 0;
    int lateStarts = 0;
    int jumpBlocks = 0;
    int missedPeriods = 0;
    double maxCurvature = 0.0;
    Counts counts;

    RtPhaseStats()
    {
        computeMs.reserve(40000);
    }
};

struct PacedAudioDevice
{
    te::HostedAudioDeviceInterface &audio;
    const int block;
    std::atomic<RtPhaseStats *> target{nullptr};
    std::atomic<bool> busy{false};
    std::atomic<bool> stop{false};
    std::thread thread;

    PacedAudioDevice(te::HostedAudioDeviceInterface &a, int blockSize)
        : audio(a), block(blockSize), thread([this] { run(); })
    {
    }
    ~PacedAudioDevice()
    {
        stop = true;
        thread.join();
    }
    void record(RtPhaseStats *stats)
    {
        target = stats;
        while (busy)
            std::this_thread::yield();
    }

    void run()
    {
#if JUCE_WINDOWS
        SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
        HANDLE timer =
            CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
#endif
        const auto period = std::chrono::nanoseconds(static_cast<std::int64_t>(1e9 * block / kSampleRate));
        juce::AudioBuffer<float> buffer(2, block);
        juce::MidiBuffer midi;
        auto next = Clock::now() + period;
        std::array<std::array<double, 2>, 2> previous{};
        int history = 0;
        while (!stop)
        {
            const auto wait = next - Clock::now() - std::chrono::microseconds(700);
            if (wait.count() > 0)
            {
#if JUCE_WINDOWS
                LARGE_INTEGER due;
                due.QuadPart = -std::chrono::duration_cast<std::chrono::nanoseconds>(wait).count() / 100;
                SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
                WaitForSingleObject(timer, INFINITE);
#else
                std::this_thread::sleep_for(wait);
#endif
            }
            while (Clock::now() < next)
                std::this_thread::yield();

            busy = true;
            auto *stats = target.load();
            buffer.clear();
            midi.clear();
            const auto start = Clock::now();
            activeCounts = stats ? &stats->counts : nullptr;
            audio.processBlock(buffer, midi);
            activeCounts = nullptr;
            const auto end = Clock::now();
            if (stats)
            {
                float peak = 0.0f;
                bool jumped = false;
                for (int i = 0; i < block; ++i)
                {
                    ++history;
                    for (int ch = 0; ch < 2; ++ch)
                    {
                        const double x = buffer.getSample(ch, i);
                        auto &last = previous[static_cast<std::size_t>(ch)];
                        if (history > 2)
                        {
                            const double curvature = std::abs(x - 2.0 * last[0] + last[1]);
                            stats->maxCurvature = std::max(stats->maxCurvature, curvature);
                            jumped = jumped || curvature > kClickCurvatureThreshold;
                        }
                        last = {x, last[0]};
                        peak = std::max(peak, static_cast<float>(std::abs(x)));
                    }
                }
                stats->silentBlocks += peak < 1e-6f;
                stats->jumpBlocks += jumped;
                stats->lateStarts += msBetween(next, start) > 1.0;
                if (stats->computeMs.size() < stats->computeMs.capacity())
                    stats->computeMs.push_back(msBetween(start, end));
            }
            else
            {
                history = 0;
            }
            next += period;
            while (Clock::now() > next + period)
            {
                next += period;
                if (stats)
                    ++stats->missedPeriods;
            }
            busy = false;
        }
#if JUCE_WINDOWS
        CloseHandle(timer);
#endif
    }
};

int runRealtimeLoad(const std::string &engineName, const std::string &modeName, int blockSize, int trackCount,
                    double secondsPerPhase, bool separateFiles, const ControlReport &controls)
{
    const auto mode = parseEngine(engineName);
    const bool useProxy = (modeName == "proxy");
    const int effectsPerTrack = (trackCount >= 32) ? 4 : 0;

    EditRig rig(blockSize);
    const auto wavA = rig.folder.getChildFile("rtToneA.wav");
    const auto wavB = rig.folder.getChildFile("rtToneB.wav");
    writeWav24Stereo(wavA, makeSource(engineName, kClipABpm, [](double bpm) {
                         return makeContinuousToneBuffer(bpm, kSourceBeats, kFreqToneA, false);
                     }));
    writeWav24Stereo(wavB, makeSource(engineName, kClipBBpm, [](double bpm) {
                         return makeContinuousToneBuffer(bpm, kSourceBeats, kFreqToneB, true);
                     }));

    rig.edit->ensureNumberOfAudioTracks(trackCount);
    const auto tracks = te::getAudioTracks(*rig.edit);
    std::vector<te::WaveAudioClip *> editClips;
    std::vector<te::WaveAudioClip *> allClips;
    std::vector<te::AudioFileCache::Reader::Ptr> warmedReaders;

    bool ok = controls.allRequiredPassed();
    for (int i = 0; i < trackCount; ++i)
    {
        auto *track = tracks[i];
        const bool isA = (i % 2 == 0);
        auto wav = isA ? wavA : wavB;
        if (separateFiles)
        {
            wav = rig.folder.getChildFile("rtTone" + juce::String(i) + ".wav");
            ok = (isA ? wavA : wavB).copyFileTo(wav) && ok;
        }

        // Near clip plays continuously during the 32-beat region loop; for 2-track mode use the exact splice layout.
        const double nearStart = (trackCount == 2 && !isA) ? kClipBStartBeat : 0.0;
        const double nearLen = (trackCount == 2) ? kClipLengthBeats : kRegionLoopBeats;
        auto *nearClip = rig.addSpliceClip(track, "near", wav, nearStart, nearLen, useProxy, mode, false, false);
        if (trackCount > 2)
            nearClip->setGainDB(-18.0f);
        allClips.push_back(nearClip);

        // Far stretched clip on each track (moved/split while near stretched clips play).
        auto *farClip = rig.addSpliceClip(track, "far", wav, kFarStartSeconds * 2.0, kClipLengthBeats, useProxy, mode,
                                          false, false);
        editClips.push_back(farClip);
        allClips.push_back(farClip);

        int idx = 0;
        for (auto *type : {te::EqualiserPlugin::xmlTypeName, te::CompressorPlugin::xmlTypeName,
                           te::DelayPlugin::xmlTypeName, te::ReverbPlugin::xmlTypeName})
        {
            if (idx >= effectsPerTrack)
                break;
            auto plugin = rig.edit->getPluginCache().createNewPlugin(type, {});
            if (auto *eq = dynamic_cast<te::EqualiserPlugin *>(plugin.get()))
                eq->setLowGain(2.0f);
            track->pluginList.insertPlugin(plugin, idx++, nullptr);
        }
        ok = ok && idx == effectsPerTrack;
        track->getOutput().setOutputToDefaultDevice(false);
    }

    if (useProxy && mode != te::TimeStretcher::disabled)
    {
        for (auto *c : allClips)
            ok = waitForProxyReady(*rig.engine, *c, 60000) && ok;
    }
    for (auto *c : allClips)
        warmedReaders.push_back(warmFileInCache(*rig.engine, c->getPlaybackFile()));

    rig.enableAudioOutput();
    auto &transport = rig.edit->getTransport();
    transport.setLoopRange(
        {te::TimePosition::fromSeconds(0.0), te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats))});
    transport.looping = true;

    int step = 0;
    struct Phase
    {
        const char *name;
        std::function<void()> edit;
    };
    const std::vector<Phase> phases = {
        {"baseline_looped", nullptr},
        {"move_stretched_clip",
         [&] {
             rig.edit->getUndoManager().beginNewTransaction();
             auto *clip = editClips[static_cast<std::size_t>(step % editClips.size())];
             clip->setStart(te::TimePosition::fromSeconds(kFarStartSeconds + (step % 7)), false, true);
         }},
        {"split_stretched_clip_undo",
         [&] {
             if (step % 2 == 0)
             {
                 rig.edit->getUndoManager().beginNewTransaction();
                 auto *clip = editClips[static_cast<std::size_t>((step / 2) % editClips.size())];
                 const auto splitPos = clip->getPosition().getStart() + te::TimeDuration::fromSeconds(4.0);
                 auto *tail =
                     dynamic_cast<te::WaveAudioClip *>(tracks[(step / 2) % trackCount]->splitClip(*clip, splitPos));
                 ok = (tail != nullptr) && ok;
                 if (tail)
                     tail->setUsesProxy(useProxy);
             }
             else
             {
                 ok = rig.edit->getUndoManager().undo() && ok;
             }
         }},
    };

    const double periodMs = 1000.0 * blockSize / kSampleRate;
    bool passed = true;

    std::cout << std::setprecision(6);
    std::cout << "{\"engine\":\"" << engineName << "\",\"mode\":\"" << modeName
              << "\",\"v36_patches\":" << (DEEJAI_TRACKTION_V36_PATCHES ? "true" : "false")
              << ",\"block\":" << blockSize << ",\"period_ms\":" << periodMs << ",\"tracks\":" << trackCount
              << ",\"separate_files\":" << (separateFiles ? "true" : "false")
              << ",\"effects_per_track\":" << effectsPerTrack << ",\"threads\":" << std::thread::hardware_concurrency()
              << ",\"phases\":[";

    {
        PacedAudioDevice device(*rig.hosted, blockSize);
        bool first = true;
        for (const auto &phase : phases)
        {
            // Start near beat 28 (14.0 s) so a 3 s phase crosses the transport loop wrap at 16.0 s!
            transport.setPosition(te::TimePosition::fromSeconds(13.0));
            transport.play(false);
            pump(1500); // warm up before measuring (no allocations allowed after warmup)

            RtPhaseStats stats;
            double worstEdit = 0.0, worstPump = 0.0;
            int edits = 0;
            step = 0;
            device.record(&stats);
            const auto begin = Clock::now();
            while (msBetween(begin, Clock::now()) < secondsPerPhase * 1000.0)
            {
                if (phase.edit)
                {
                    const auto editStart = Clock::now();
                    phase.edit();
                    worstEdit = std::max(worstEdit, msBetween(editStart, Clock::now()));
                    ++step;
                    ++edits;
                }
                for (int i = 0; i < 15; ++i)
                    worstPump = std::max(worstPump, pump(10) - 10.0);
            }
            device.record(nullptr);
            const bool playing = transport.isPlaying();
            transport.stop(false, false);
            pump(100);

            auto sorted = stats.computeMs;
            std::sort(sorted.begin(), sorted.end());
            const auto at = [&](double q) {
                return sorted.empty() ? -1.0 : sorted[static_cast<std::size_t>(q * (sorted.size() - 1))];
            };
            const auto over = std::count_if(sorted.begin(), sorted.end(), [&](double v) { return v > periodMs; });
            ok = ok && playing && sorted.size() > 50;
            const bool phasePassed = (over <= StretchCriteria::maxBlocksOverDeadline) &&
                                     (stats.counts.totalAllocations() <= StretchCriteria::maxAudioThreadAllocations) &&
                                     (stats.missedPeriods == 0) && (stats.silentBlocks == 0);
            passed = passed && phasePassed;

            std::cout << (first ? "" : ",") << "\n{\"name\":\"" << phase.name << "\",\"edits\":" << edits
                      << ",\"blocks\":" << sorted.size() << ",\"median_ms\":" << at(0.5) << ",\"p99_ms\":" << at(0.99)
                      << ",\"max_ms\":" << at(1.0) << ",\"over_deadline\":" << over
                      << ",\"silent_blocks\":" << stats.silentBlocks << ",\"late_starts\":" << stats.lateStarts
                      << ",\"missed_periods\":" << stats.missedPeriods << ",\"jump_blocks\":" << stats.jumpBlocks
                      << ",\"max_curvature\":" << stats.maxCurvature << ",\"worst_edit_ms\":" << worstEdit
                      << ",\"worst_ui_stall_ms\":" << worstPump << ",\"audio_thread\":";
            writeCountsJson(std::cout, stats.counts);
            std::cout << "}";
            first = false;
        }
    }
    std::cout << "],\"ok\":" << (ok ? "true" : "false") << ",\"passed\":" << (ok && passed ? "true" : "false") << "}\n";
    return !ok ? 3 : passed ? 0 : 1;
}

// A whole four-minute song stretched by us: beat accuracy from start to end, and how long it takes.
int runPrerender()
{
    constexpr int beats = 480;
    const double offset = calibrateOnsetOffsetMs(kFreqClickA);
    bool passed = true;
    std::cout << std::setprecision(6) << "{\"output_seconds\":" << beatsToSeconds(beats) << ",\"songs\":[";
    bool first = true;
    for (double bpm : {70.0, 90.0, 100.0, 128.0, 140.0, 174.0})
    {
        const auto song = makeClickBuffer(bpm, beats, kFreqClickA, kSeed);
        const auto start = Clock::now();
        const auto out = stretchOffline(song, static_cast<int>(beatsToSamples(beats)));
        const double ms = msBetween(start, Clock::now());

        const std::vector<float> mono(out.getReadPointer(0), out.getReadPointer(0) + out.getNumSamples());
        const auto env = computeNarrowbandEnvelope(mono, kFreqClickA);
        std::vector<BeatMeasurement> found;
        for (int b = 0; b < beats; ++b)
        {
            double peak = 0.0;
            const auto [ok, error] = detectBeatOnset(env, beatsToSamples(b), offset, 0.035, peak);
            found.push_back({b, "song", 'A', ok, error, peak});
        }
        const auto timing = summarizeErrors(found);
        passed = passed && timing.missedBeats == 0 && timing.worstAbsMs <= StretchCriteria::maxVariableMisalignmentMs;
        std::cout << (first ? "" : ",") << "\n{\"bpm\":" << bpm << ",\"render_ms\":" << ms << ",\"timing\":";
        writeTimingJson(std::cout, timing);
        std::cout << "}";
        first = false;
    }
    std::cout << "],\"passed\":" << (passed ? "true" : "false") << "}\n";
    return passed ? 0 : 1;
}

int runSelfTest(const ControlReport &controls)
{
    const auto pos = runPositiveControl();
    // Deterministic unstretched control check through Tracktion's hosted block-by-block interface.
    const auto ctrl = runAlignmentAndGlitch("control", "realtime", 256);

    const bool controlTimingOk = ctrl.allBeats.missedBeats == 0 &&
                                 ctrl.allBeats.maxVariableMs <= StretchCriteria::maxVariableMisalignmentMs &&
                                 std::abs(ctrl.allBeats.medianMs) <= 1.0;
    const bool controlGapOk = ctrl.overallSteady.maxGapMs <= StretchCriteria::maxGapMs &&
                              ctrl.loopWrapCont.maxGapMs <= StretchCriteria::maxGapMs &&
                              ctrl.clipLoopCont.maxGapMs <= StretchCriteria::maxGapMs;
    const bool controlPitchOk =
        std::abs(ctrl.measuredFreqA - kFreqToneA) <= 2.0 && std::abs(ctrl.measuredFreqB - kFreqToneB) <= 2.0;
    const bool passed =
        controls.allRequiredPassed() && pos.allPassed() && controlTimingOk && controlGapOk && controlPitchOk;

    std::cout << std::setprecision(6);
    std::cout << "{\"selftest\":true,\"v36_patches\":" << (DEEJAI_TRACKTION_V36_PATCHES ? "true" : "false")
              << ",\"observer_controls\":";
    controls.writeJson(std::cout);
    std::cout << ",\"positive_control\":{\"clean_timing_ok\":" << (pos.cleanTimingOk ? "true" : "false")
              << ",\"delay_detection_ok\":" << (pos.delayDetectionOk ? "true" : "false")
              << ",\"measured_delay_ms\":" << pos.measuredDelayMs
              << ",\"measured_delay_var_ms\":" << pos.measuredDelayVarMs
              << ",\"drift_detection_ok\":" << (pos.driftDetectionOk ? "true" : "false")
              << ",\"measured_drift_var_ms\":" << pos.measuredDriftVarMs
              << ",\"gap_detection_ok\":" << (pos.gapDetectionOk ? "true" : "false")
              << ",\"measured_gap_ms\":" << pos.measuredGapMs
              << ",\"click_detection_ok\":" << (pos.clickDetectionOk ? "true" : "false")
              << ",\"measured_clicks\":" << pos.measuredClicks
              << ",\"all_passed\":" << (pos.allPassed() ? "true" : "false") << "},\"tracktion_control\":{\"timing\":";
    writeTimingJson(std::cout, ctrl.allBeats);
    std::cout << ",\"overall_steady\":";
    writeContinuityJson(std::cout, ctrl.overallSteady);
    std::cout << ",\"loop_wrap\":";
    writeContinuityJson(std::cout, ctrl.loopWrapCont);
    std::cout << ",\"clip_loop\":";
    writeContinuityJson(std::cout, ctrl.clipLoopCont);
    std::cout << ",\"measured_freq_a\":" << ctrl.measuredFreqA << ",\"measured_freq_b\":" << ctrl.measuredFreqB
              << "},\"passed\":" << (passed ? "true" : "false") << "}\n";

    return passed ? 0 : 1;
}

} // namespace

int main(int argc, char **argv)
{
    initObserver();
    const auto controls = runControls();
    juce::ScopedJuceInitialiser_GUI init;

    std::string command = argc > 1 ? argv[1] : "--selftest";
    std::string engine = "signalsmith";
    std::string mode = "realtime";
    std::string exportDir;
    int blockSize = 256;
    int tracks = 2;
    double seconds = 3.0;
    bool separateFiles = false;

    for (int i = 2; i < argc; ++i)
    {
        std::string_view arg = argv[i];
        auto nextStr = [&]() -> std::string {
            if (i + 1 >= argc)
                throw std::runtime_error("missing value for " + std::string(arg));
            return argv[++i];
        };
        if (arg == "--engine")
            engine = nextStr();
        else if (arg == "--mode")
            mode = nextStr();
        else if (arg == "--block")
            blockSize = std::atoi(nextStr().c_str());
        else if (arg == "--tracks")
            tracks = std::atoi(nextStr().c_str());
        else if (arg == "--seconds")
            seconds = std::atof(nextStr().c_str());
        else if (arg == "--separate-files")
            separateFiles = true;
        else if (arg == "--export-wavs" || arg == "--dir")
            exportDir = nextStr();
        else if (command == "--export-wavs" && exportDir.empty() && !arg.starts_with("--"))
            exportDir = std::string(arg);
        else
        {
            std::cerr << "Unknown argument: " << arg << "\n";
            return 2;
        }
    }

    try
    {
        if (command == "--selftest")
            return runSelfTest(controls);

        if (command == "--measure-alignment")
        {
            const auto rep = runAlignmentAndGlitch(engine, mode, blockSize, exportDir);
            writeAlignmentJson(std::cout, rep);
            return 0;
        }

        if (command == "--measure-prerender")
            return runPrerender();

        if (command == "--measure-realtime")
            return runRealtimeLoad(engine, mode, blockSize, tracks, seconds, separateFiles, controls);

        if (command == "--export-wavs")
        {
            const std::string dir = exportDir.empty() ? (argc > 2 ? argv[2] : "out/stretch_wavs") : exportDir;
            for (const auto &[eng, md] :
                 std::array<std::pair<std::string, std::string>, 6>{{{"control", "realtime"},
                                                                     {"prerendered", "proxy"},
                                                                     {"soundtouch", "proxy"},
                                                                     {"soundtouch", "realtime"},
                                                                     {"signalsmith", "proxy"},
                                                                     {"signalsmith", "realtime"}}})
            {
                runAlignmentAndGlitch(eng, md, blockSize, dir);
            }
            std::cout << "{\"exported_dir\":\"" << dir
                      << "\",\"v36_patches\":" << (DEEJAI_TRACKTION_V36_PATCHES ? "true" : "false") << "}\n";
            return 0;
        }
    }
    catch (const std::exception &e)
    {
        std::cerr << "{\"error\":\"" << e.what() << "\"}\n";
        return 3;
    }

    std::cerr << "Usage: stretch_probe [--selftest | --measure-alignment | --measure-prerender | --measure-realtime | "
                 "--export-wavs <dir>]\n";
    return 2;
}
