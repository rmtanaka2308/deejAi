// Risk test for Tracktion Engine time-stretch (F1-14, RF-17, RNF-03).
// Measures per-track alignment (constant latency vs variable misalignment and simultaneous beat skew),
// per-track and mix continuity (gaps respecting clip active/fade regions, clicks vs control),
// proxy generation behavior, our own offline Signalsmith prerendering, and real-time audio-thread cost.
#include "Observe.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring> // signalsmith-linear/fft.h uses std::memcpy without including it.
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <limits>
#include <memory>
#include <numbers>
#include <ostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <tracktion_engine/3rd_party/signalsmith-stretch/signalsmith-stretch.h>
#include <tracktion_engine/tracktion_engine.h>
#include <tuple>
#include <utility>
#include <vector>
#if JUCE_WINDOWS
#define NOMINMAX
#include <windows.h>

#include <psapi.h> // needs windows.h first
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
    static constexpr double maxChannelCrosstalk = 1e-3; // > 48 dB L/R isolation relative to 0.25 tone
    static constexpr double maxPitchErrorHz = 2.0;
    static constexpr double minFadeActiveGain = 0.25; // ignore only bottom -12 dB of fade-in/fade-out tails
    static constexpr double maxReferenceLevelErrorDb = 3.0;
};

constexpr int kSampleRate = 48000;
constexpr double kProjectBpm = 120.0;
constexpr double kClipABpm = 100.0;
constexpr double kClipBBpm = 128.0;
constexpr int kSourceBeats = 16;
constexpr int kClipLengthBeats = 20;  // > 16 so each auto-tempo clip also loops internally at beat 16
constexpr int kClipBStartBeat = 12;   // beats 12..20 overlap (8 beats playing together + splice)
constexpr int kRegionLoopBeats = 32;  // transport region loop: 0..32 beats (16.0 s at 120 BPM)
constexpr int kTotalLoopedBeats = 80; // 2.5 passes of 32-beat loop (>= 64 beats required)
constexpr int kExpectedTrackABeats = 64;
constexpr int kExpectedTrackBBeats = 52;
constexpr int kExpectedTotalBeats = kExpectedTrackABeats + kExpectedTrackBBeats; // 116
constexpr int kExpectedSimultaneousPairs = 24;                                   // 8 + 8 + 4 looped + 4 seek
constexpr double kFreqClickA = 2000.0; // exact 1 cycle per 24-sample (0.5 ms) window at 48 kHz
constexpr double kFreqClickB = 4000.0; // exact 2 cycles per 24-sample window
constexpr double kFreqToneA = 400.0;   // exact 240 cyc/beat @100 BPM, 200 cyc/beat @120 BPM
constexpr double kFreqToneB = 640.0;   // exact 300 cyc/beat @128 BPM, 320 cyc/beat @120 BPM
// The tones above start every beat at phase zero, so a playhead jump between beats is seamless by luck.
// Real music is not like that. "control_free_phase" is also unstretched, but only fits the 16-beat loop:
// it shows what a jump sounds like when the content does not happen to line up.
constexpr double kFreqToneFreeA = 400.625; // 3205 cycles per 16 beats @120 BPM, 200.3125 per beat
constexpr double kFreqToneFreeB = 640.625; // 5125 cycles per 16 beats @120 BPM, 320.3125 per beat
constexpr double kFreePhaseOffset = 1.0;   // radians
constexpr std::uint32_t kSeed = 0xDEEA1014u;
constexpr int kTimeoutMs = 15000;
constexpr double kClickCurvatureThreshold = 0.025; // ~10x analytic smooth ceiling (0.00244)
constexpr double kGapRmsFraction = 0.10;           // -20 dB drop relative to active baseline
constexpr int kRmsWindowSamples = 24;              // 0.5 ms at 48 kHz
// Level of the 0.25 test tone at full clip gain. Gaps are judged relative to the level measured in the capture, so
// a capture that is mostly silent would lower its own reference and hide the silence. Both are checked against these.
constexpr double kHostedToneRms = 0.1276;                        // measured on the unstretched control
constexpr double kSyntheticToneRms = 0.25 / std::numbers::sqrt2; // in-memory arrangement, no mixer gain
// play_start must reach into overall_steady: a defect between the two would otherwise belong to no region, and one
// across the border would be split into two shorter ones.
constexpr double kSteadyStartSeconds = 0.500;
constexpr double kPlayStartEndSeconds = 0.550;
constexpr double kFarStartSeconds = 180.0;
constexpr std::array<int, 3> kSeekTargets = {6, 15, 22};
constexpr int kMaxInvalidMeasurementAttempts = 3;
constexpr double kHostedCaptureCpuMuteLimit = 1000.0;

double msBetween(Clock::time_point a, Clock::time_point b)
{
    return std::chrono::duration<double, std::milli>(b - a).count();
}

double beatsToSeconds(double beats, double bpm = kProjectBpm)
{
    return beats * 60.0 / bpm;
}

std::int64_t beatsToSamples(double beats, double bpm = kProjectBpm, double sampleRate = kSampleRate)
{
    return static_cast<std::int64_t>(std::llround(beatsToSeconds(beats, bpm) * sampleRate));
}

double getProcessPeakWorkingSetMb()
{
#if JUCE_WINDOWS
    PROCESS_MEMORY_COUNTERS pmc{};
    if (K32GetProcessMemoryInfo(GetCurrentProcess(), &pmc, sizeof(pmc)))
        return static_cast<double>(pmc.PeakWorkingSetSize) / (1024.0 * 1024.0);
    return -1.0;
#elif defined(__linux__)
    std::ifstream in("/proc/self/status");
    std::string line;
    while (std::getline(in, line))
    {
        if (line.rfind("VmHWM:", 0) == 0)
        {
            const auto pos = line.find_first_of("0123456789");
            if (pos != std::string::npos)
                return std::atof(line.c_str() + pos) / 1024.0;
        }
    }
    return -1.0;
#else
    return -1.0;
#endif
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

void writeWav24Stereo(const juce::File &file, const juce::AudioBuffer<float> &buffer, double sampleRate = kSampleRate)
{
    if (file.existsAsFile())
        file.deleteFile();
    juce::WavAudioFormat format;
    std::unique_ptr<juce::OutputStream> stream(file.createOutputStream().release());
    auto writer = format.createWriterFor(stream, juce::AudioFormatWriterOptions{}
                                                     .withSampleRate(sampleRate)
                                                     .withNumChannels(buffer.getNumChannels())
                                                     .withBitsPerSample(24));
    if (!writer || !writer->writeFromAudioSampleBuffer(buffer, 0, buffer.getNumSamples()))
        throw std::runtime_error("failed to write synthetic WAV: " + file.getFullPathName().toStdString());
}

juce::AudioBuffer<float> readWavToBuffer(const juce::File &file, double &outSampleRate)
{
    juce::WavAudioFormat format;
    std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(file.createInputStream().release(), true));
    if (!reader || reader->lengthInSamples <= 0 || reader->numChannels == 0)
        throw std::runtime_error("failed to read WAV: " + file.getFullPathName().toStdString());
    outSampleRate = reader->sampleRate;
    juce::AudioBuffer<float> buf(static_cast<int>(reader->numChannels), static_cast<int>(reader->lengthInSamples));
    if (!reader->read(&buf, 0, buf.getNumSamples(), 0, true, true))
        throw std::runtime_error("failed to decode WAV samples: " + file.getFullPathName().toStdString());
    return buf;
}

// Synthetic click-train: sharp 12 ms percussive tone burst at each beat.
// activeChannel: 0 = Left only (Track A), 1 = Right only (Track B), -1 = both channels.
// Tiny seeded dither is placed only on active channel(s) so the silent channel stays exact 0.0.
juce::AudioBuffer<float> makeClickBuffer(double bpm, int numBeats, double burstFreqHz, std::uint32_t seed,
                                         int activeChannel = -1, double sampleRate = kSampleRate)
{
    const int totalSamples = static_cast<int>(beatsToSamples(numBeats, bpm, sampleRate));
    juce::AudioBuffer<float> buf(2, totalSamples);
    buf.clear();
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> dither(-1e-5f, 1e-5f);
    for (int i = 0; i < totalSamples; ++i)
    {
        const float d = dither(rng);
        if (activeChannel == -1 || activeChannel == 0)
            buf.setSample(0, i, d);
        if (activeChannel == -1 || activeChannel == 1)
            buf.setSample(1, i, d);
    }

    const int burstLen = static_cast<int>(std::llround(0.012 * sampleRate)); // 12 ms
    const int rampLen = static_cast<int>(std::llround(0.0005 * sampleRate)); // 0.5 ms sharp attack
    for (int b = 0; b < numBeats; ++b)
    {
        const int start = static_cast<int>(beatsToSamples(b, bpm, sampleRate));
        for (int j = 0; j < burstLen && start + j < totalSamples; ++j)
        {
            const double t = static_cast<double>(j) / sampleRate;
            const double env = (j < rampLen) ? (static_cast<double>(j) / rampLen) : std::exp(-(t - 0.0005) / 0.0025);
            const float s = static_cast<float>(0.45 * env * std::sin(2.0 * std::numbers::pi * burstFreqHz * t));
            if (activeChannel == -1 || activeChannel == 0)
                buf.addSample(0, start + j, s);
            if (activeChannel == -1 || activeChannel == 1)
                buf.addSample(1, start + j, s);
        }
    }
    return buf;
}

// Synthetic continuous tone (exact integer cycles per beat and loop).
// activeChannel: 0 = Left only (Track A), 1 = Right only (Track B), -1 = stereo quadrature (sin, +-cos).
juce::AudioBuffer<float> makeContinuousToneBuffer(double bpm, int numBeats, double freqHz, bool negateCos,
                                                  int activeChannel = -1, double sampleRate = kSampleRate,
                                                  double phaseOffset = 0.0)
{
    const int totalSamples = static_cast<int>(beatsToSamples(numBeats, bpm, sampleRate));
    juce::AudioBuffer<float> buf(2, totalSamples);
    buf.clear();
    const double cosSign = negateCos ? -1.0 : 1.0;
    for (int i = 0; i < totalSamples; ++i)
    {
        const double phase = phaseOffset + 2.0 * std::numbers::pi * freqHz * i / sampleRate;
        const float s = static_cast<float>(0.25 * std::sin(phase));
        if (activeChannel == 0)
            buf.setSample(0, i, s);
        else if (activeChannel == 1)
            buf.setSample(1, i, s);
        else
        {
            buf.setSample(0, i, s);
            buf.setSample(1, i, static_cast<float>(0.25 * cosSign * std::cos(phase)));
        }
    }
    return buf;
}

// Musical synthetic listening signal (kick + hi-hat transient + warm chord pad) for the project owner's ear test.
juce::AudioBuffer<float> makeListeningBuffer(double bpm, int numBeats, double rootHz, std::uint32_t seed)
{
    const int totalSamples = static_cast<int>(beatsToSamples(numBeats, bpm));
    juce::AudioBuffer<float> buf(2, totalSamples);
    buf.clear();
    std::mt19937 rng(seed);
    std::uniform_real_distribution<float> noise(-1.0f, 1.0f);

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
juce::AudioBuffer<float> stretchOffline(const juce::AudioBuffer<float> &in, int outSamples,
                                        double sampleRate = kSampleRate)
{
    if (in.getNumChannels() <= 0 || in.getNumSamples() <= 0 || outSamples <= 0 || sampleRate <= 0.0)
        throw std::invalid_argument("invalid arguments to stretchOffline");
    juce::AudioBuffer<float> out(in.getNumChannels(), outSamples);
    signalsmith::stretch::SignalsmithStretch<float> stretch(static_cast<long>(kSeed));
    stretch.presetDefault(in.getNumChannels(), static_cast<float>(sampleRate));
    if (!stretch.exact(in.getArrayOfReadPointers(), in.getNumSamples(), out.getArrayOfWritePointers(), outSamples))
        throw std::runtime_error("source too short to stretch");
    return out;
}

// Stretches a loop so that its end runs into its start. Neighbouring repeats give the stretcher
// context on both sides. Its phases still differ between repeats, so a short crossfade hides the seam.
juce::AudioBuffer<float> stretchLoop(const juce::AudioBuffer<float> &loop, int outSamples,
                                     double sampleRate = kSampleRate)
{
    const int channels = loop.getNumChannels();
    const int inSamples = loop.getNumSamples();
    if (channels <= 0 || inSamples <= 0 || outSamples <= 0 || sampleRate <= 0.0)
        throw std::invalid_argument("invalid arguments to stretchLoop");

    const int fade = std::max(1, static_cast<int>(std::llround(sampleRate / 100.0)));
    if (outSamples <= fade)
        throw std::invalid_argument("loop shorter than or equal to crossfade");
    if (inSamples > std::numeric_limits<int>::max() / 3 || outSamples > std::numeric_limits<int>::max() / 3)
        throw std::overflow_error("loop sample count overflows 3x tiling");

    juce::AudioBuffer<float> tiled(channels, 3 * inSamples);
    for (int ch = 0; ch < channels; ++ch)
        for (int i = 0; i < 3; ++i)
            tiled.copyFrom(ch, i * inSamples, loop, ch, 0, inSamples);
    const auto stretched = stretchOffline(tiled, 3 * outSamples, sampleRate);

    juce::AudioBuffer<float> out(channels, outSamples);
    for (int ch = 0; ch < channels; ++ch)
    {
        out.copyFrom(ch, 0, stretched, ch, outSamples, outSamples);
        for (int i = 0; i < fade; ++i)
        {
            const float mix = static_cast<float>(i + 1) / static_cast<float>(fade);
            const float lead = stretched.getSample(ch, outSamples - fade + i);
            const int at = outSamples - fade + i;
            out.setSample(ch, at, (1.0f - mix) * out.getSample(ch, at) + mix * lead);
        }
    }
    return out;
}

// The file handed to Tracktion. "prerendered" arrives already stretched and plays as plain audio.
template <typename MakeBuffer>
juce::AudioBuffer<float> makeSource(const std::string &engine, double bpm, MakeBuffer &&make,
                                    double targetBpm = kProjectBpm, double sampleRate = kSampleRate)
{
    if (engine == "control" || engine == "control_free_phase")
        return make(targetBpm);
    if (engine == "prerendered")
        return stretchLoop(make(bpm), static_cast<int>(beatsToSamples(kSourceBeats, targetBpm, sampleRate)),
                           sampleRate);
    return make(bpm);
}

// Quadrature demodulator envelope at targetFreqHz using a 24-sample (0.5 ms) boxcar.
std::vector<double> computeNarrowbandEnvelope(const std::vector<float> &mono, double targetFreqHz,
                                              double sampleRate = kSampleRate)
{
    const std::size_t n = mono.size();
    std::vector<double> env(n, 0.0);
    if (n < static_cast<std::size_t>(kRmsWindowSamples))
        return env;

    std::vector<double> iBuf(n, 0.0);
    std::vector<double> qBuf(n, 0.0);
    const double w = 2.0 * std::numbers::pi * targetFreqHz / sampleRate;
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
double calibrateOnsetOffsetMs(double freqHz, double sampleRate = kSampleRate)
{
    auto buf = makeClickBuffer(kProjectBpm, 2, freqHz, kSeed, 0, sampleRate);
    std::vector<float> mono(static_cast<std::size_t>(buf.getNumSamples()));
    for (int i = 0; i < buf.getNumSamples(); ++i)
        mono[static_cast<std::size_t>(i)] = buf.getSample(0, i);
    const auto env = computeNarrowbandEnvelope(mono, freqHz, sampleRate);
    const int beat1 = static_cast<int>(beatsToSamples(1, kProjectBpm, sampleRate));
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
    return (static_cast<double>(idx) + frac - static_cast<double>(beat1)) * 1000.0 / sampleRate;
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

struct SimultaneousPair
{
    int beatIndex = 0;
    std::string zone; // "splice", "after_loop", "after_seek"
    bool bothDetected = false;
    double absSkewMs = 0.0;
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

struct SkewSummary
{
    int expectedPairs = 0;
    int detectedPairs = 0;
    int missedPairs = 0;
    double medianMs = 0.0;
    double p95Ms = 0.0;
    double maxMs = 0.0;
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

SkewSummary summarizeSkew(const std::vector<SimultaneousPair> &pairs, const std::string &zoneFilter = "")
{
    SkewSummary s;
    std::vector<double> vals;
    for (const auto &p : pairs)
    {
        if (!zoneFilter.empty() && p.zone != zoneFilter)
            continue;
        ++s.expectedPairs;
        if (p.bothDetected)
        {
            ++s.detectedPairs;
            vals.push_back(p.absSkewMs);
        }
        else
        {
            ++s.missedPairs;
        }
    }
    if (vals.empty())
        return s;
    std::sort(vals.begin(), vals.end());
    const std::size_t mid = vals.size() / 2;
    s.medianMs = (vals.size() % 2 == 1) ? vals[mid] : 0.5 * (vals[mid - 1] + vals[mid]);
    const auto p95Idx = static_cast<std::size_t>(std::ceil(0.95 * static_cast<double>(vals.size()))) - 1;
    s.p95Ms = vals[std::min(p95Idx, vals.size() - 1)];
    s.maxMs = vals.back();
    return s;
}

void writeTimingJson(std::ostream &out, const TimingSummary &s)
{
    out << "{\"expected\":" << s.expectedBeats << ",\"detected\":" << s.detectedBeats << ",\"missed\":" << s.missedBeats
        << ",\"median_ms\":" << s.medianMs << ",\"worst_abs_ms\":" << s.worstAbsMs
        << ",\"worst_signed_ms\":" << s.worstSignedMs << ",\"min_ms\":" << s.minMs << ",\"max_ms\":" << s.maxMs
        << ",\"stddev_ms\":" << s.stdDevMs << ",\"max_variable_ms\":" << s.maxVariableMs << "}";
}

void writeSkewJson(std::ostream &out, const SkewSummary &s)
{
    out << "{\"expected_pairs\":" << s.expectedPairs << ",\"detected_pairs\":" << s.detectedPairs
        << ",\"missed_pairs\":" << s.missedPairs << ",\"median_ms\":" << s.medianMs << ",\"p95_ms\":" << s.p95Ms
        << ",\"max_ms\":" << s.maxMs << "}";
}

// Detect onset error (ms) near expectedSample in envelope.
// Search window [-120 ms, +220 ms] catches large constant latencies (like Signalsmith's ~120-150 ms)
// without colliding with adjacent 500 ms beats at 120 BPM.
std::pair<bool, double> detectBeatOnset(const std::vector<double> &env, std::int64_t expectedSample,
                                        double calibratedOffsetMs, double minAmp, double &outPeak,
                                        double sampleRate = kSampleRate)
{
    const std::int64_t n = static_cast<std::int64_t>(env.size());
    const std::int64_t lo = std::max<std::int64_t>(0, expectedSample - static_cast<std::int64_t>(0.120 * sampleRate));
    const std::int64_t hi =
        std::min<std::int64_t>(n - 1, expectedSample + static_cast<std::int64_t>(0.220 * sampleRate));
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
    const double errMs = (pos - static_cast<double>(expectedSample)) * 1000.0 / sampleRate - calibratedOffsetMs;
    return {true, errMs};
}

struct ContinuityStats
{
    double maxGapMs = 0.0;
    int gapCountOver1Ms = 0;
    int clickCount = 0;
    double maxCurvature = 0.0;
};

void mergeContinuity(ContinuityStats &dst, const ContinuityStats &src)
{
    dst.maxGapMs = std::max(dst.maxGapMs, src.maxGapMs);
    dst.gapCountOver1Ms += src.gapCountOver1Ms;
    dst.clickCount += src.clickCount;
    dst.maxCurvature = std::max(dst.maxCurvature, src.maxCurvature);
}

struct ChannelContinuity
{
    double baselineRms = 0.0;
    ContinuityStats playStart;
    ContinuityStats clipLoop;
    ContinuityStats splice;
    ContinuityStats loopWrap;
    ContinuityStats seek;
    ContinuityStats overallSteady;
};

void writeContinuityJson(std::ostream &out, const ContinuityStats &c)
{
    out << "{\"max_gap_ms\":" << c.maxGapMs << ",\"gaps_over_1ms\":" << c.gapCountOver1Ms
        << ",\"clicks\":" << c.clickCount << ",\"max_curvature\":" << c.maxCurvature << "}";
}

void writeChannelContinuityJson(std::ostream &out, const ChannelContinuity &cc)
{
    out << "{\"baseline_rms\":" << cc.baselineRms << ",\"play_start\":";
    writeContinuityJson(out, cc.playStart);
    out << ",\"clip_loop\":";
    writeContinuityJson(out, cc.clipLoop);
    out << ",\"splice\":";
    writeContinuityJson(out, cc.splice);
    out << ",\"loop_wrap\":";
    writeContinuityJson(out, cc.loopWrap);
    out << ",\"seek\":";
    writeContinuityJson(out, cc.seek);
    out << ",\"overall_steady\":";
    writeContinuityJson(out, cc.overallSteady);
    out << "}";
}

// Expected clip gain envelope (0..1) inside the 32-beat region loop for Track A, Track B, or mix.
double expectedTrackGain(char track, double beatInLoop, bool withFades)
{
    while (beatInLoop < 0.0)
        beatInLoop += kRegionLoopBeats;
    beatInLoop = std::fmod(beatInLoop, static_cast<double>(kRegionLoopBeats));

    if (track == 'A')
    {
        if (beatInLoop < 0.0 || beatInLoop >= kClipLengthBeats)
            return 0.0;
        if (withFades && beatInLoop >= kSourceBeats)
            return std::clamp((static_cast<double>(kClipLengthBeats) - beatInLoop) / 4.0, 0.0, 1.0);
        return 1.0;
    }
    if (track == 'B')
    {
        if (beatInLoop < kClipBStartBeat || beatInLoop >= kRegionLoopBeats)
            return 0.0;
        if (withFades && beatInLoop < kSourceBeats)
            return std::clamp((beatInLoop - static_cast<double>(kClipBStartBeat)) / 4.0, 0.0, 1.0);
        return 1.0;
    }
    // Mix ('M'): at least one track is active everywhere; during crossfade midpoint combined RMS >= 0.707.
    const double gA = expectedTrackGain('A', beatInLoop, withFades);
    const double gB = expectedTrackGain('B', beatInLoop, withFades);
    return std::hypot(gA, gB);
}

// Compute sliding 0.5 ms RMS for a single channel and median baseline RMS over full-gain active samples.
std::vector<double> computeMonoRms(const std::vector<float> &samples, double &outBaselineRms,
                                   const std::function<double(std::int64_t)> &gainAt, double sampleRate = kSampleRate)
{
    const std::size_t n = samples.size();
    std::vector<double> rms(n, 0.0);
    if (n < static_cast<std::size_t>(kRmsWindowSamples))
    {
        outBaselineRms = 0.0;
        return rms;
    }

    double sumSq = 0.0;
    for (std::size_t i = 0; i < n; ++i)
    {
        const double e = static_cast<double>(samples[i]) * samples[i];
        sumSq += e;
        if (i >= static_cast<std::size_t>(kRmsWindowSamples))
        {
            const double old = samples[i - kRmsWindowSamples];
            sumSq -= old * old;
        }
        const std::size_t dst = (i >= static_cast<std::size_t>(kRmsWindowSamples / 2))
                                    ? (i - static_cast<std::size_t>(kRmsWindowSamples / 2))
                                    : 0;
        rms[dst] = std::sqrt(std::max(0.0, sumSq) / static_cast<double>(kRmsWindowSamples));
    }
    const std::size_t lastValid = n - 1 - static_cast<std::size_t>(kRmsWindowSamples / 2);
    for (std::size_t i = lastValid + 1; i < n; ++i)
        rms[i] = rms[lastValid];

    std::vector<double> activeVals;
    const std::size_t skip = std::min<std::size_t>(n / 4, static_cast<std::size_t>(0.5 * sampleRate));
    activeVals.reserve((n - skip) / 16 + 1);
    for (std::size_t i = skip; i < n; i += 16)
    {
        if (gainAt(static_cast<std::int64_t>(i)) >= 0.99)
            activeVals.push_back(rms[i]);
    }
    if (activeVals.empty())
    {
        for (std::size_t i = skip; i < n; i += 16)
            if (gainAt(static_cast<std::int64_t>(i)) >= StretchCriteria::minFadeActiveGain)
                activeVals.push_back(rms[i]);
    }
    if (activeVals.empty())
    {
        outBaselineRms = 0.0;
        return rms;
    }
    std::nth_element(activeVals.begin(), activeVals.begin() + static_cast<std::ptrdiff_t>(activeVals.size() / 2),
                     activeVals.end());
    outBaselineRms = activeVals[activeVals.size() / 2];
    return rms;
}

// Analyze gaps and clicks on a single channel.
// Gaps are counted ONLY where expected gain >= minFadeActiveGain (0.25, i.e. above -12 dB of fade tails),
// using local threshold kGapRmsFraction * expectedGain * baselineRms.
// Clicks are checked wherever the clip is active (or within +-2 ms of its edges).
ContinuityStats analyzeSingleChannelContinuity(const std::vector<float> &samples, const std::vector<double> &rms,
                                               double baselineRms, std::int64_t startSample, std::int64_t endSample,
                                               const std::function<double(std::int64_t)> &gainAt,
                                               double sampleRate = kSampleRate)
{
    ContinuityStats st;
    const std::int64_t n = static_cast<std::int64_t>(samples.size());
    const std::int64_t s = std::max<std::int64_t>(2, startSample);
    const std::int64_t e = std::min<std::int64_t>(n, endSample);
    if (e <= s || baselineRms <= 1e-6)
        return st;

    std::int64_t run = 0;
    const std::int64_t minGapSamples = static_cast<std::int64_t>(StretchCriteria::maxGapMs * sampleRate / 1000.0);
    const std::int64_t debounceSamples = static_cast<std::int64_t>(0.005 * sampleRate);
    std::int64_t lastClick = -debounceSamples;

    auto finishRun = [&](std::int64_t r) {
        if (r <= 0)
            return;
        const std::int64_t spanSamples = r + kRmsWindowSamples - 1;
        const double ms = static_cast<double>(spanSamples) * 1000.0 / sampleRate;
        st.maxGapMs = std::max(st.maxGapMs, ms);
        if (spanSamples > minGapSamples)
            ++st.gapCountOver1Ms;
    };

    for (std::int64_t i = s; i < e; ++i)
    {
        const double g = gainAt(i);
        if (g >= StretchCriteria::minFadeActiveGain)
        {
            const double gapThreshold = kGapRmsFraction * g * baselineRms;
            if (rms[static_cast<std::size_t>(i)] < gapThreshold)
                ++run;
            else
            {
                finishRun(run);
                run = 0;
            }
        }
        else
        {
            finishRun(run);
            run = 0;
        }

        if (g > 0.0 || gainAt(std::max<std::int64_t>(0, i - 2)) > 0.0)
        {
            const auto ui = static_cast<std::size_t>(i);
            const double d2 = std::abs(static_cast<double>(samples[ui]) - 2.0 * samples[ui - 1] + samples[ui - 2]);
            st.maxCurvature = std::max(st.maxCurvature, d2);
            if (d2 > kClickCurvatureThreshold && (i - lastClick) >= debounceSamples)
            {
                ++st.clickCount;
                lastClick = i;
            }
        }
    }
    finishRun(run);
    return st;
}

// Compute sliding 0.5 ms stereo RMS (L^2 + R^2, avoiding destructive mono cancellation) and baseline RMS.
std::vector<double> computeStereoActiveRms(const std::vector<float> &left, const std::vector<float> &right,
                                           double &outBaselineRms, const std::function<double(std::int64_t)> &gainAt,
                                           double sampleRate = kSampleRate)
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
    const std::size_t lastValid = n - 1 - static_cast<std::size_t>(kRmsWindowSamples / 2);
    for (std::size_t i = lastValid + 1; i < n; ++i)
        rms[i] = rms[lastValid];

    std::vector<double> activeVals;
    const std::size_t skip = std::min<std::size_t>(n / 4, static_cast<std::size_t>(0.5 * sampleRate));
    activeVals.reserve((n - skip) / 16 + 1);
    for (std::size_t i = skip; i < n; i += 16)
    {
        const double g = gainAt(static_cast<std::int64_t>(i));
        if (g >= 0.99 && g <= 1.01)
            activeVals.push_back(rms[i]);
    }
    if (activeVals.empty())
    {
        for (std::size_t i = skip; i < n; i += 16)
            if (gainAt(static_cast<std::int64_t>(i)) >= StretchCriteria::minFadeActiveGain)
                activeVals.push_back(rms[i]);
    }
    if (activeVals.empty())
    {
        outBaselineRms = 0.0;
        return rms;
    }
    std::nth_element(activeVals.begin(), activeVals.begin() + static_cast<std::ptrdiff_t>(activeVals.size() / 2),
                     activeVals.end());
    outBaselineRms = activeVals[activeVals.size() / 2];
    return rms;
}

ContinuityStats analyzeStereoContinuity(const std::vector<float> &left, const std::vector<float> &right,
                                        const std::vector<double> &rms, double baselineRms, std::int64_t startSample,
                                        std::int64_t endSample, const std::function<double(std::int64_t)> &gainAt,
                                        double sampleRate = kSampleRate)
{
    ContinuityStats st;
    const std::int64_t n = static_cast<std::int64_t>(std::min(left.size(), right.size()));
    const std::int64_t s = std::max<std::int64_t>(2, startSample);
    const std::int64_t e = std::min<std::int64_t>(n, endSample);
    if (e <= s || baselineRms <= 1e-6)
        return st;

    std::int64_t run = 0;
    const std::int64_t minGapSamples = static_cast<std::int64_t>(StretchCriteria::maxGapMs * sampleRate / 1000.0);
    const std::int64_t debounceSamples = static_cast<std::int64_t>(0.005 * sampleRate);
    std::int64_t lastClick = -debounceSamples;

    auto finishRun = [&](std::int64_t r) {
        if (r <= 0)
            return;
        const std::int64_t spanSamples = r + kRmsWindowSamples - 1;
        const double ms = static_cast<double>(spanSamples) * 1000.0 / sampleRate;
        st.maxGapMs = std::max(st.maxGapMs, ms);
        if (spanSamples > minGapSamples)
            ++st.gapCountOver1Ms;
    };

    for (std::int64_t i = s; i < e; ++i)
    {
        const double g = gainAt(i);
        if (g >= StretchCriteria::minFadeActiveGain)
        {
            const double gapThreshold = kGapRmsFraction * g * baselineRms;
            if (rms[static_cast<std::size_t>(i)] < gapThreshold)
                ++run;
            else
            {
                finishRun(run);
                run = 0;
            }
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
                              double expectedHz, double sampleRate = kSampleRate)
{
    if (startSample < 0 || startSample + numSamples > static_cast<std::int64_t>(mono.size()) || numSamples < 4096)
        return 0.0;
    double bestFreq = expectedHz;
    double bestMag = -1.0;
    const double lo = expectedHz * 0.90;
    const double hi = expectedHz * 1.10;
    for (double f = lo; f <= hi; f += 0.5)
    {
        double re = 0.0, im = 0.0;
        const double w = 2.0 * std::numbers::pi * f / sampleRate;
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

double measureToneMagnitudeAt(const std::vector<float> &mono, std::int64_t startSample, std::int64_t numSamples,
                              double freqHz, double sampleRate = kSampleRate)
{
    if (startSample < 0 || startSample + numSamples > static_cast<std::int64_t>(mono.size()) || numSamples <= 0)
        return 0.0;
    double re = 0.0, im = 0.0;
    const double w = 2.0 * std::numbers::pi * freqHz / sampleRate;
    for (std::int64_t i = 0; i < numSamples; ++i)
    {
        const double x = mono[static_cast<std::size_t>(startSample + i)];
        re += x * std::cos(w * static_cast<double>(i));
        im += x * std::sin(w * static_cast<double>(i));
    }
    return 2.0 * std::hypot(re, im) / static_cast<double>(numSamples);
}

// Unified control click baseline (per region, per channel) used by evaluateAlignmentCriteria.
struct ControlClickBaseline
{
    struct RegionClicks
    {
        int playStart = 0;
        int clipLoop = 0;
        int splice = 0;
        int loopWrap = 0;
        int seek = 0;
        int overallSteady = 0;
    };
    RegionClicks trackA;
    RegionClicks trackB;
    RegionClicks mix;
};

ControlClickBaseline::RegionClicks extractClicks(const ChannelContinuity &cc)
{
    return {cc.playStart.clickCount, cc.clipLoop.clickCount, cc.splice.clickCount,
            cc.loopWrap.clickCount,  cc.seek.clickCount,     cc.overallSteady.clickCount};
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

// What the very same source files give when assembled in memory with plain cuts at every jump.
// Diagnostic only: it never changes the verdict.
struct HardCutReference
{
    bool measured = false;
    double maxAbsDiff = 0.0; // Tracktion capture vs. the in-memory arrangement
    ControlClickBaseline clicks;
};

struct CaptureHealth
{
    int totalBlocks = 0;
    int cpuMutedBlocks = 0;  // DeviceManager skipped fillNextNodeBlock (streamTime did not advance)
    int cacheMissBlocks = 0; // AudioFileCache::hasCacheMissed() or playback file unmapped during capture

    bool isInvalid() const noexcept
    {
        return cpuMutedBlocks > 0 || cacheMissBlocks > 0;
    }

    void merge(const CaptureHealth &other) noexcept
    {
        totalBlocks += other.totalBlocks;
        cpuMutedBlocks += other.cpuMutedBlocks;
        cacheMissBlocks += other.cacheMissBlocks;
    }
};

struct AlignmentVerdict
{
    bool measurementValid = true;
    bool proxyReadyOk = false;
    bool channelIsolationOk = false;
    bool beatCountOk = false;
    bool timingVariableOk = false;
    bool simultaneousSkewOk = false;
    bool gapOk = false;
    bool clicksOk = false;
    bool pitchOk = false;
    bool referenceOk = false;
    bool passed = false;
    std::vector<std::string> failureReasons;
};

struct AlignmentAndGlitchReport
{
    std::string engineName;
    std::string modeName;
    int blockSize = 256;
    bool v36Patches = DEEJAI_TRACKTION_V36_PATCHES != 0;
    bool proxyReadyOk = true;
    CaptureHealth captureHealth;
    int measurementAttempts = 1;
    int invalidAttempts = 0;
    double projectBpm = kProjectBpm;
    double sourceSampleRate = kSampleRate;
    double expectedToneRms = kHostedToneRms;
    double maxCrosstalkAtoB = 0.0;
    double maxCrosstalkBtoA = 0.0;

    TimingSummary allBeats;
    TimingSummary trackABeats;
    TimingSummary trackBBeats;
    TimingSummary mixBeats; // kept for transparency alongside per-channel measurements
    TimingSummary clipStart;
    TimingSummary middle;
    TimingSummary clipLoop;
    TimingSummary splice;
    TimingSummary afterLoop;
    TimingSummary afterSeek;
    double trackMedianDiffMs = 0.0; // |median(all A) - median(all B)|

    SkewSummary skewAll;
    SkewSummary skewSplice;
    SkewSummary skewAfterLoop;
    SkewSummary skewAfterSeek;

    double measuredFreqA = 0.0;
    double measuredFreqB = 0.0;

    ChannelContinuity contA;
    ChannelContinuity contB;
    ChannelContinuity contMix;

    ProxyTimingReport proxyReport;
    ControlClickBaseline controlClicks;
    HardCutReference hardCut;
    AlignmentVerdict verdict;
};

void writeRegionClicksJson(std::ostream &out, const ControlClickBaseline::RegionClicks &c)
{
    out << "{\"play_start\":" << c.playStart << ",\"clip_loop\":" << c.clipLoop << ",\"splice\":" << c.splice
        << ",\"loop_wrap\":" << c.loopWrap << ",\"seek\":" << c.seek << ",\"overall_steady\":" << c.overallSteady
        << "}";
}

void writeClickBaselineJson(std::ostream &out, const ControlClickBaseline &c)
{
    out << "{\"track_a\":";
    writeRegionClicksJson(out, c.trackA);
    out << ",\"track_b\":";
    writeRegionClicksJson(out, c.trackB);
    out << ",\"mix\":";
    writeRegionClicksJson(out, c.mix);
    out << "}";
}

// The analysers return empty (clean) statistics when the reference is silent, so this must fail on its own.
bool referenceLevelOk(double measuredRms, double expectedRms)
{
    return measuredRms > 0.0 &&
           std::abs(20.0 * std::log10(measuredRms / expectedRms)) <= StretchCriteria::maxReferenceLevelErrorDb;
}

// Single source of truth for alignment & continuity pass/fail criteria across all commands.
AlignmentVerdict evaluateAlignmentCriteria(const AlignmentAndGlitchReport &r, const ControlClickBaseline &ctrl,
                                           int expectedTotalBeats = kExpectedTotalBeats,
                                           int expectedTrackABeats = kExpectedTrackABeats,
                                           int expectedTrackBBeats = kExpectedTrackBBeats,
                                           int expectedSimPairs = kExpectedSimultaneousPairs)
{
    AlignmentVerdict v;
    v.measurementValid = !r.captureHealth.isInvalid();
    if (r.captureHealth.cacheMissBlocks > 0)
        v.failureReasons.push_back("measurement_invalid_cache_miss");
    if (r.captureHealth.cpuMutedBlocks > 0)
        v.failureReasons.push_back("measurement_invalid_cpu_muted");

    v.proxyReadyOk = r.proxyReadyOk;
    if (!v.proxyReadyOk)
        v.failureReasons.push_back("proxy_not_ready");

    v.channelIsolationOk = (r.maxCrosstalkAtoB <= StretchCriteria::maxChannelCrosstalk) &&
                           (r.maxCrosstalkBtoA <= StretchCriteria::maxChannelCrosstalk);
    if (!v.channelIsolationOk)
        v.failureReasons.push_back("channel_crosstalk_exceeded");

    v.beatCountOk = (r.allBeats.expectedBeats == expectedTotalBeats) && (r.allBeats.missedBeats == 0) &&
                    (r.trackABeats.expectedBeats == expectedTrackABeats) && (r.trackABeats.missedBeats == 0) &&
                    (r.trackBBeats.expectedBeats == expectedTrackBBeats) && (r.trackBBeats.missedBeats == 0) &&
                    (r.skewAll.expectedPairs == expectedSimPairs) && (r.skewAll.missedPairs == 0);
    if (!v.beatCountOk)
        v.failureReasons.push_back("missed_or_unexpected_beat_count");

    auto varWithin = [](const TimingSummary &t) {
        return t.missedBeats == 0 && t.maxVariableMs <= StretchCriteria::maxVariableMisalignmentMs;
    };
    v.timingVariableOk = varWithin(r.allBeats) && varWithin(r.trackABeats) && varWithin(r.trackBBeats) &&
                         varWithin(r.clipStart) && varWithin(r.middle) && varWithin(r.clipLoop) &&
                         varWithin(r.splice) && varWithin(r.afterLoop) && varWithin(r.afterSeek);
    if (!v.timingVariableOk)
        v.failureReasons.push_back("variable_misalignment_over_5ms");

    v.simultaneousSkewOk =
        (r.skewAll.missedPairs == 0) && (r.skewAll.maxMs <= StretchCriteria::maxVariableMisalignmentMs);
    if (!v.simultaneousSkewOk)
        v.failureReasons.push_back("simultaneous_skew_over_5ms");

    auto checkGaps = [&](const ChannelContinuity &cc, const char *label) {
        bool ok = true;
        auto chk = [&](const ContinuityStats &s, const char *region) {
            if (s.maxGapMs > StretchCriteria::maxGapMs || s.gapCountOver1Ms > 0)
            {
                ok = false;
                v.failureReasons.push_back(std::string("gap_") + label + "_" + region);
            }
        };
        chk(cc.playStart, "play_start");
        chk(cc.clipLoop, "clip_loop");
        chk(cc.splice, "splice");
        chk(cc.loopWrap, "loop_wrap");
        chk(cc.seek, "seek");
        chk(cc.overallSteady, "overall_steady");
        return ok;
    };
    const bool gapA = checkGaps(r.contA, "a");
    const bool gapB = checkGaps(r.contB, "b");
    const bool gapM = checkGaps(r.contMix, "mix");
    v.gapOk = gapA && gapB && gapM;

    auto checkClicks = [&](const ChannelContinuity &cc, const ControlClickBaseline::RegionClicks &base,
                           const char *label) {
        bool ok = true;
        const int allowance = StretchCriteria::maxExtraClicksOverControl;
        auto chk = [&](int actual, int ref, const char *region) {
            if (actual > ref + allowance)
            {
                ok = false;
                v.failureReasons.push_back(std::string("extra_clicks_") + label + "_" + region);
            }
        };
        chk(cc.playStart.clickCount, base.playStart, "play_start");
        chk(cc.clipLoop.clickCount, base.clipLoop, "clip_loop");
        chk(cc.splice.clickCount, base.splice, "splice");
        chk(cc.loopWrap.clickCount, base.loopWrap, "loop_wrap");
        chk(cc.seek.clickCount, base.seek, "seek");
        chk(cc.overallSteady.clickCount, base.overallSteady, "overall_steady");
        return ok;
    };
    const bool clkA = checkClicks(r.contA, ctrl.trackA, "a");
    const bool clkB = checkClicks(r.contB, ctrl.trackB, "b");
    const bool clkM = checkClicks(r.contMix, ctrl.mix, "mix");
    v.clicksOk = clkA && clkB && clkM;

    v.pitchOk = std::abs(r.measuredFreqA - kFreqToneA) <= StretchCriteria::maxPitchErrorHz &&
                std::abs(r.measuredFreqB - kFreqToneB) <= StretchCriteria::maxPitchErrorHz;
    if (!v.pitchOk)
        v.failureReasons.push_back("pitch_error_over_2hz");

    v.referenceOk = true;
    auto checkReference = [&](const ChannelContinuity &cc, const char *label) {
        if (referenceLevelOk(cc.baselineRms, r.expectedToneRms))
            return;
        v.referenceOk = false;
        v.failureReasons.push_back(std::string("reference_level_invalid_") + label);
    };
    checkReference(r.contA, "a");
    checkReference(r.contB, "b");
    checkReference(r.contMix, "mix");

    v.passed = v.measurementValid && v.proxyReadyOk && v.channelIsolationOk && v.beatCountOk && v.timingVariableOk &&
               v.simultaneousSkewOk && v.gapOk && v.clicksOk && v.pitchOk && v.referenceOk;
    return v;
}

// Retry a measurement ONLY when capture infrastructure invalidated it (lost file read or CPU-overload mute).
// Valid measurements return on the very first attempt whether they pass or fail.
template <typename MeasureFn>
AlignmentAndGlitchReport runMeasurementWithInvalidRetry(int maxAttempts, MeasureFn &&measure)
{
    AlignmentAndGlitchReport report;
    int invalidAttempts = 0;
    for (int attempt = 1; attempt <= maxAttempts; ++attempt)
    {
        report = measure();
        if (report.captureHealth.isInvalid())
            ++invalidAttempts;
        report.measurementAttempts = attempt;
        report.invalidAttempts = invalidAttempts;
        if (!report.captureHealth.isInvalid())
            return report;
    }
    return report;
}

// Analyze a complete stereo click capture (A on Left, B on Right) + 3 seek captures.
void analyzeClickArrangement(const std::vector<float> &loopedL, const std::vector<float> &loopedR,
                             const std::vector<float> &loopedMono, const std::array<std::vector<float>, 3> &seekL,
                             const std::array<std::vector<float>, 3> &seekR,
                             const std::array<std::vector<float>, 3> &seekMono, AlignmentAndGlitchReport &rep,
                             double projectBpm = kProjectBpm, double sampleRate = kSampleRate)
{
    const double offA = calibrateOnsetOffsetMs(kFreqClickA, sampleRate);
    const double offB = calibrateOnsetOffsetMs(kFreqClickB, sampleRate);

    const auto envA = computeNarrowbandEnvelope(loopedL, kFreqClickA, sampleRate);
    const auto envB = computeNarrowbandEnvelope(loopedR, kFreqClickB, sampleRate);
    const auto envMixA = computeNarrowbandEnvelope(loopedMono, kFreqClickA, sampleRate);
    const auto envMixB = computeNarrowbandEnvelope(loopedMono, kFreqClickB, sampleRate);

    std::vector<BeatMeasurement> beats;
    std::vector<BeatMeasurement> mixBeats;
    std::vector<SimultaneousPair> pairs;
    beats.reserve(160);
    mixBeats.reserve(160);
    pairs.reserve(32);

    for (int b = 0; b < kTotalLoopedBeats; ++b)
    {
        const int inLoop = b % kRegionLoopBeats;
        const std::int64_t expectedSample = beatsToSamples(b, projectBpm, sampleRate);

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

        const bool hasA = (inLoop < kClipLengthBeats);
        const bool hasB = (inLoop >= kClipBStartBeat && inLoop < kClipBStartBeat + kClipLengthBeats);
        bool okA = false, okB = false;
        double errA = 0.0, errB = 0.0;

        if (hasA)
        {
            double pk = 0.0;
            std::tie(okA, errA) = detectBeatOnset(envA, expectedSample, offA, 0.035, pk, sampleRate);
            beats.push_back({b, classifyZone(inLoop, 'A'), 'A', okA, errA, pk});

            double mpk = 0.0;
            const auto [mok, merr] = detectBeatOnset(envMixA, expectedSample, offA, 0.0175, mpk, sampleRate);
            mixBeats.push_back({b, classifyZone(inLoop, 'A'), 'A', mok, merr, mpk});
        }
        if (hasB)
        {
            double pk = 0.0;
            std::tie(okB, errB) = detectBeatOnset(envB, expectedSample, offB, 0.035, pk, sampleRate);
            beats.push_back({b, classifyZone(inLoop, 'B'), 'B', okB, errB, pk});

            double mpk = 0.0;
            const auto [mok, merr] = detectBeatOnset(envMixB, expectedSample, offB, 0.0175, mpk, sampleRate);
            mixBeats.push_back({b, classifyZone(inLoop, 'B'), 'B', mok, merr, mpk});
        }
        if (hasA && hasB)
        {
            const std::string pZone = (b < kRegionLoopBeats) ? "splice" : "after_loop";
            pairs.push_back({b, pZone, okA && okB, (okA && okB) ? std::abs(errA - errB) : 0.0});
        }
    }

    for (std::size_t si = 0; si < kSeekTargets.size(); ++si)
    {
        const int seekBeat = kSeekTargets[si];
        const auto sEnvA = computeNarrowbandEnvelope(seekL[si], kFreqClickA, sampleRate);
        const auto sEnvB = computeNarrowbandEnvelope(seekR[si], kFreqClickB, sampleRate);
        const auto sMixA = computeNarrowbandEnvelope(seekMono[si], kFreqClickA, sampleRate);
        const auto sMixB = computeNarrowbandEnvelope(seekMono[si], kFreqClickB, sampleRate);

        for (int db = 0; db < 4; ++db)
        {
            const int tb = (seekBeat + db) % kRegionLoopBeats;
            const std::int64_t expSample = beatsToSamples(db, projectBpm, sampleRate);
            const bool hasA = (tb < kClipLengthBeats);
            const bool hasB = (tb >= kClipBStartBeat && tb < kClipBStartBeat + kClipLengthBeats);
            bool okA = false, okB = false;
            double errA = 0.0, errB = 0.0;

            if (hasA)
            {
                double pk = 0.0;
                std::tie(okA, errA) = detectBeatOnset(sEnvA, expSample, offA, 0.035, pk, sampleRate);
                beats.push_back({seekBeat + db, "after_seek", 'A', okA, errA, pk});

                double mpk = 0.0;
                const auto [mok, merr] = detectBeatOnset(sMixA, expSample, offA, 0.0175, mpk, sampleRate);
                mixBeats.push_back({seekBeat + db, "after_seek", 'A', mok, merr, mpk});
            }
            if (hasB)
            {
                double pk = 0.0;
                std::tie(okB, errB) = detectBeatOnset(sEnvB, expSample, offB, 0.035, pk, sampleRate);
                beats.push_back({seekBeat + db, "after_seek", 'B', okB, errB, pk});

                double mpk = 0.0;
                const auto [mok, merr] = detectBeatOnset(sMixB, expSample, offB, 0.0175, mpk, sampleRate);
                mixBeats.push_back({seekBeat + db, "after_seek", 'B', mok, merr, mpk});
            }
            if (hasA && hasB)
                pairs.push_back({seekBeat + db, "after_seek", okA && okB, (okA && okB) ? std::abs(errA - errB) : 0.0});
        }
    }

    rep.allBeats = summarizeErrors(beats);
    rep.trackABeats = summarizeErrors(beats, "", 'A');
    rep.trackBBeats = summarizeErrors(beats, "", 'B');
    rep.mixBeats = summarizeErrors(mixBeats);
    rep.clipStart = summarizeErrors(beats, "clip_start");
    rep.middle = summarizeErrors(beats, "middle");
    rep.clipLoop = summarizeErrors(beats, "clip_loop");
    rep.splice = summarizeErrors(beats, "splice");
    rep.afterLoop = summarizeErrors(beats, "after_loop");
    rep.afterSeek = summarizeErrors(beats, "after_seek");
    if (rep.trackABeats.detectedBeats > 0 && rep.trackBBeats.detectedBeats > 0)
        rep.trackMedianDiffMs = std::abs(rep.trackABeats.medianMs - rep.trackBBeats.medianMs);

    rep.skewAll = summarizeSkew(pairs);
    rep.skewSplice = summarizeSkew(pairs, "splice");
    rep.skewAfterLoop = summarizeSkew(pairs, "after_loop");
    rep.skewAfterSeek = summarizeSkew(pairs, "after_seek");
}

struct SeekContinuousSample
{
    int seekBeat = 0;
    double preStartBeat = 0.0;
    std::int64_t splitSample = 0;
    std::vector<float> left;
    std::vector<float> right;
    std::vector<float> mono;
};

// Analyze a complete stereo continuous-tone capture (A on Left, B on Right, mix on Mono) + 3 seek captures.
void analyzeContinuousArrangement(const std::vector<float> &loopedL, const std::vector<float> &loopedR,
                                  const std::vector<float> &loopedMono,
                                  const std::array<SeekContinuousSample, 3> &seeks, AlignmentAndGlitchReport &rep,
                                  double projectBpm = kProjectBpm, double sampleRate = kSampleRate)
{
    const double samplesPerBeat = beatsToSeconds(1.0, projectBpm) * sampleRate;
    const auto loopedSamples = static_cast<std::int64_t>(loopedL.size());

    // Measure L<->R channel isolation in regions where only one track plays.
    auto peakAbs = [](const std::vector<float> &v, std::int64_t s, std::int64_t e) {
        double p = 0.0;
        const std::int64_t lo = std::max<std::int64_t>(0, s);
        const std::int64_t hi = std::min<std::int64_t>(static_cast<std::int64_t>(v.size()), e);
        for (std::int64_t i = lo; i < hi; ++i)
            p = std::max(p, std::abs(static_cast<double>(v[static_cast<std::size_t>(i)])));
        return p;
    };
    rep.maxCrosstalkAtoB =
        peakAbs(loopedR, beatsToSamples(1, projectBpm, sampleRate), beatsToSamples(11, projectBpm, sampleRate));
    rep.maxCrosstalkBtoA =
        peakAbs(loopedL, beatsToSamples(21, projectBpm, sampleRate), beatsToSamples(31, projectBpm, sampleRate));

    rep.measuredFreqA = measureToneFrequencyHz(loopedL, beatsToSamples(4, projectBpm, sampleRate),
                                               static_cast<std::int64_t>(sampleRate), kFreqToneA, sampleRate);
    rep.measuredFreqB = measureToneFrequencyHz(loopedR, beatsToSamples(22, projectBpm, sampleRate),
                                               static_cast<std::int64_t>(sampleRate), kFreqToneB, sampleRate);

    const std::int64_t halfWin = static_cast<std::int64_t>(std::llround(0.250 * sampleRate));

    auto analyzeOneChannel = [&](const std::vector<float> &sig, char trackChar,
                                 const std::function<const std::vector<float> &(const SeekContinuousSample &)>
                                     &pickSeek,
                                 ChannelContinuity &out) {
        auto gainAtLooped = [&](std::int64_t idx) {
            return expectedTrackGain(trackChar, static_cast<double>(idx) / samplesPerBeat, true);
        };
        const auto rms = computeMonoRms(sig, out.baselineRms, gainAtLooped, sampleRate);

        out.playStart = analyzeSingleChannelContinuity(sig, rms, out.baselineRms, 2,
                                                       static_cast<std::int64_t>(kPlayStartEndSeconds * sampleRate),
                                                       gainAtLooped, sampleRate);

        for (int b : {16, 28, 48, 60})
        {
            const auto center = beatsToSamples(b, projectBpm, sampleRate);
            mergeContinuity(out.clipLoop, analyzeSingleChannelContinuity(sig, rms, out.baselineRms, center - halfWin,
                                                                         center + halfWin, gainAtLooped, sampleRate));
        }

        for (int pass : {0, 1})
        {
            const auto s =
                beatsToSamples(pass * kRegionLoopBeats + kClipBStartBeat, projectBpm, sampleRate) - halfWin / 2;
            const auto e =
                beatsToSamples(pass * kRegionLoopBeats + kClipLengthBeats, projectBpm, sampleRate) + halfWin / 2;
            mergeContinuity(out.splice,
                            analyzeSingleChannelContinuity(sig, rms, out.baselineRms, s, e, gainAtLooped, sampleRate));
        }

        for (int b : {32, 64})
        {
            const auto center = beatsToSamples(b, projectBpm, sampleRate);
            mergeContinuity(out.loopWrap, analyzeSingleChannelContinuity(sig, rms, out.baselineRms, center - halfWin,
                                                                         center + halfWin, gainAtLooped, sampleRate));
        }

        out.overallSteady = analyzeSingleChannelContinuity(sig, rms, out.baselineRms,
                                                           static_cast<std::int64_t>(kSteadyStartSeconds * sampleRate),
                                                           loopedSamples, gainAtLooped, sampleRate);

        for (const auto &sk : seeks)
        {
            const auto &sVec = pickSeek(sk);
            auto gainAtSeek = [&](std::int64_t idx) {
                if (idx < sk.splitSample)
                    return expectedTrackGain(trackChar, sk.preStartBeat + static_cast<double>(idx) / samplesPerBeat,
                                             true);
                return expectedTrackGain(trackChar,
                                         static_cast<double>(sk.seekBeat) +
                                             static_cast<double>(idx - sk.splitSample) / samplesPerBeat,
                                         true);
            };
            double dummyBase = 0.0;
            const auto jRms = computeMonoRms(sVec, dummyBase, gainAtSeek, sampleRate);
            // Gaps and clicks are checked across the jump too, against the level of the looped capture.
            mergeContinuity(
                out.seek, analyzeSingleChannelContinuity(sVec, jRms, out.baselineRms, sk.splitSample / 2,
                                                         std::min<std::int64_t>(static_cast<std::int64_t>(sVec.size()),
                                                                                sk.splitSample + 2 * halfWin),
                                                         gainAtSeek, sampleRate));
        }
    };

    analyzeOneChannel(
        loopedL, 'A', [](const SeekContinuousSample &s) -> const std::vector<float> & { return s.left; }, rep.contA);
    analyzeOneChannel(
        loopedR, 'B', [](const SeekContinuousSample &s) -> const std::vector<float> & { return s.right; }, rep.contB);

    // Stereo mix continuity uses stereo energy (L^2 + R^2) so orthogonal channels cannot cancel out.
    {
        auto gainAtLooped = [&](std::int64_t idx) {
            return expectedTrackGain('M', static_cast<double>(idx) / samplesPerBeat, true);
        };
        auto &out = rep.contMix;
        const auto rms = computeStereoActiveRms(loopedL, loopedR, out.baselineRms, gainAtLooped, sampleRate);
        out.playStart = analyzeStereoContinuity(loopedL, loopedR, rms, out.baselineRms, 2,
                                                static_cast<std::int64_t>(kPlayStartEndSeconds * sampleRate),
                                                gainAtLooped, sampleRate);
        for (int b : {16, 28, 48, 60})
        {
            const auto center = beatsToSamples(b, projectBpm, sampleRate);
            mergeContinuity(out.clipLoop,
                            analyzeStereoContinuity(loopedL, loopedR, rms, out.baselineRms, center - halfWin,
                                                    center + halfWin, gainAtLooped, sampleRate));
        }
        for (int pass : {0, 1})
        {
            const auto s =
                beatsToSamples(pass * kRegionLoopBeats + kClipBStartBeat, projectBpm, sampleRate) - halfWin / 2;
            const auto e =
                beatsToSamples(pass * kRegionLoopBeats + kClipLengthBeats, projectBpm, sampleRate) + halfWin / 2;
            mergeContinuity(out.splice, analyzeStereoContinuity(loopedL, loopedR, rms, out.baselineRms, s, e,
                                                                gainAtLooped, sampleRate));
        }
        for (int b : {32, 64})
        {
            const auto center = beatsToSamples(b, projectBpm, sampleRate);
            mergeContinuity(out.loopWrap,
                            analyzeStereoContinuity(loopedL, loopedR, rms, out.baselineRms, center - halfWin,
                                                    center + halfWin, gainAtLooped, sampleRate));
        }
        out.overallSteady = analyzeStereoContinuity(loopedL, loopedR, rms, out.baselineRms,
                                                    static_cast<std::int64_t>(kSteadyStartSeconds * sampleRate),
                                                    loopedSamples, gainAtLooped, sampleRate);
        for (const auto &sk : seeks)
        {
            auto gainAtSeek = [&](std::int64_t idx) {
                if (idx < sk.splitSample)
                    return expectedTrackGain('M', sk.preStartBeat + static_cast<double>(idx) / samplesPerBeat, true);
                return expectedTrackGain(
                    'M', static_cast<double>(sk.seekBeat) + static_cast<double>(idx - sk.splitSample) / samplesPerBeat,
                    true);
            };
            double dummyBase = 0.0;
            const auto jRms = computeStereoActiveRms(sk.left, sk.right, dummyBase, gainAtSeek, sampleRate);
            mergeContinuity(out.seek,
                            analyzeStereoContinuity(sk.left, sk.right, jRms, out.baselineRms, sk.splitSample / 2,
                                                    std::min<std::int64_t>(static_cast<std::int64_t>(sk.left.size()),
                                                                           sk.splitSample + 2 * halfWin),
                                                    gainAtSeek, sampleRate));
        }
    }
    (void)loopedMono;
}

// Synthesize an ideal clean stereo arrangement in memory (without Tracktion) for positive & negative ruler tests.
struct IdealArrangementBuffers
{
    std::vector<float> clickL, clickR, clickMono;
    std::array<std::vector<float>, 3> seekClickL, seekClickR, seekClickMono;
    std::vector<float> toneL, toneR, toneMono;
    std::array<SeekContinuousSample, 3> seekTone;
};

// The tones are 16-beat sources at the project tempo: Track A on channel 0, Track B on channel 1.
IdealArrangementBuffers makeIdealArrangement(const juce::AudioBuffer<float> &srcToneA,
                                             const juce::AudioBuffer<float> &srcToneB)
{
    IdealArrangementBuffers out;
    const auto srcClickA = makeClickBuffer(kProjectBpm, kSourceBeats, kFreqClickA, kSeed, 0);
    const auto srcClickB = makeClickBuffer(kProjectBpm, kSourceBeats, kFreqClickB, kSeed + 1, 1);

    const std::int64_t srcSamples = beatsToSamples(kSourceBeats);
    const std::int64_t regionSamples = beatsToSamples(kRegionLoopBeats);
    const std::int64_t clipLenSamples = beatsToSamples(kClipLengthBeats);
    const std::int64_t clipBStart = beatsToSamples(kClipBStartBeat);
    const double samplesPerBeat = beatsToSeconds(1.0) * kSampleRate;

    auto sampleAtLoop = [&](const juce::AudioBuffer<float> &src, int ch, std::int64_t posInClip) -> float {
        return src.getSample(ch, static_cast<int>(posInClip % srcSamples));
    };

    auto renderClickRange = [&](double startBeat, std::int64_t count, std::vector<float> &L, std::vector<float> &R,
                                std::vector<float> &M) {
        L.assign(static_cast<std::size_t>(count), 0.0f);
        R.assign(static_cast<std::size_t>(count), 0.0f);
        M.assign(static_cast<std::size_t>(count), 0.0f);
        const std::int64_t baseSample = beatsToSamples(startBeat);
        for (std::int64_t i = 0; i < count; ++i)
        {
            const std::int64_t inLoop = (baseSample + i) % regionSamples;
            float l = 0.0f, r = 0.0f;
            if (inLoop < clipLenSamples)
                l = sampleAtLoop(srcClickA, 0, inLoop);
            if (inLoop >= clipBStart && inLoop < clipBStart + clipLenSamples)
                r = sampleAtLoop(srcClickB, 1, inLoop - clipBStart);
            const auto ui = static_cast<std::size_t>(i);
            L[ui] = l;
            R[ui] = r;
            M[ui] = 0.5f * (l + r);
        }
    };

    auto renderToneRange = [&](double startBeat, std::int64_t count, std::vector<float> &L, std::vector<float> &R,
                               std::vector<float> &M) {
        L.assign(static_cast<std::size_t>(count), 0.0f);
        R.assign(static_cast<std::size_t>(count), 0.0f);
        M.assign(static_cast<std::size_t>(count), 0.0f);
        const std::int64_t baseSample = beatsToSamples(startBeat);
        for (std::int64_t i = 0; i < count; ++i)
        {
            const std::int64_t inLoop = (baseSample + i) % regionSamples;
            const double bInLoop = static_cast<double>(inLoop) / samplesPerBeat;
            float l = 0.0f, r = 0.0f;
            if (inLoop < clipLenSamples)
                l = static_cast<float>(expectedTrackGain('A', bInLoop, true)) * sampleAtLoop(srcToneA, 0, inLoop);
            if (inLoop >= clipBStart && inLoop < clipBStart + clipLenSamples)
                r = static_cast<float>(expectedTrackGain('B', bInLoop, true)) *
                    sampleAtLoop(srcToneB, 1, inLoop - clipBStart);
            const auto ui = static_cast<std::size_t>(i);
            L[ui] = l;
            R[ui] = r;
            M[ui] = 0.5f * (l + r);
        }
    };

    renderClickRange(0.0, beatsToSamples(kTotalLoopedBeats) + kSampleRate / 2, out.clickL, out.clickR, out.clickMono);
    for (std::size_t si = 0; si < kSeekTargets.size(); ++si)
        renderClickRange(kSeekTargets[si], beatsToSamples(8) + kSampleRate / 2, out.seekClickL[si], out.seekClickR[si],
                         out.seekClickMono[si]);

    renderToneRange(0.0, beatsToSamples(kTotalLoopedBeats), out.toneL, out.toneR, out.toneMono);
    const std::int64_t halfWin = static_cast<std::int64_t>(0.250 * kSampleRate);
    double cursorBeat = static_cast<double>(kTotalLoopedBeats % kRegionLoopBeats);
    for (std::size_t si = 0; si < kSeekTargets.size(); ++si)
    {
        SeekContinuousSample sk;
        sk.seekBeat = kSeekTargets[si];
        sk.preStartBeat = cursorBeat;
        sk.splitSample = halfWin;
        std::vector<float> preL, preR, preM, postL, postR, postM;
        renderToneRange(cursorBeat, halfWin, preL, preR, preM);
        renderToneRange(kSeekTargets[si], 2 * halfWin, postL, postR, postM);
        sk.left = preL;
        sk.left.insert(sk.left.end(), postL.begin(), postL.end());
        sk.right = preR;
        sk.right.insert(sk.right.end(), postR.begin(), postR.end());
        sk.mono = preM;
        sk.mono.insert(sk.mono.end(), postM.begin(), postM.end());
        out.seekTone[si] = std::move(sk);
        cursorBeat = std::fmod(static_cast<double>(kSeekTargets[si]) + 2.0 * halfWin / samplesPerBeat,
                               static_cast<double>(kRegionLoopBeats));
    }
    return out;
}

IdealArrangementBuffers makeIdealControlArrangement()
{
    return makeIdealArrangement(makeContinuousToneBuffer(kProjectBpm, kSourceBeats, kFreqToneA, false, 0),
                                makeContinuousToneBuffer(kProjectBpm, kSourceBeats, kFreqToneB, false, 1));
}

// Positive and negative controls validating both detector accuracy and strict rejection of injected defects.
struct RulerValidationResult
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

    // Required negative tests (all must be REJECTED by the ruler):
    bool negMissingBOverlapRejected = false;
    int negMissingBMissedBeats = 0;
    int negMissingBMissedPairs = 0;

    bool neg50msGapBOverlapRejected = false;
    double neg50msGapBMeasuredMs = 0.0;

    bool negClickInRegionRejected = false;
    int negClickMeasuredCount = 0;

    bool negPlayStartGapRejected = false;
    double negPlayStartGapMeasuredMs = 0.0;

    bool negSeekGapRejected = false;
    double negSeekGapMeasuredMs = 0.0;

    bool negRegionBorderGapsRejected = false;
    double negRegionBorderGapMeasuredMs = 0.0;

    bool negMostlySilentRejected = false;
    double negMostlySilentReferenceRms = 0.0;

    bool negClickOverNoisyControlRejected = false;

    bool negPlantedCacheMissInvalid = false;
    int negPlantedCacheMissBlocks = 0;
    int negPlantedCacheMissAttempts = 0;

    bool negPlantedCpuMuteInvalid = false;
    int negPlantedCpuMuteBlocks = 0;
    int negPlantedCpuMuteAttempts = 0;

    bool negSilenceNoMissRejectedWithoutRetry = false;
    int negSilenceNoMissCalls = 0;

    bool stretchLoopGuardsOk = false;

    bool allPassed() const noexcept
    {
        return cleanTimingOk && delayDetectionOk && driftDetectionOk && gapDetectionOk && clickDetectionOk &&
               negMissingBOverlapRejected && neg50msGapBOverlapRejected && negClickInRegionRejected &&
               negPlayStartGapRejected && negSeekGapRejected && negRegionBorderGapsRejected &&
               negMostlySilentRejected && negClickOverNoisyControlRejected && negPlantedCacheMissInvalid &&
               negPlantedCpuMuteInvalid && negSilenceNoMissRejectedWithoutRetry && stretchLoopGuardsOk;
    }
};

RulerValidationResult runRulerValidation()
{
    RulerValidationResult r;
    const double offsetA = calibrateOnsetOffsetMs(kFreqClickA);
    const double offsetB = calibrateOnsetOffsetMs(kFreqClickB);

    // 1. Clean 16-beat click signal at 120 BPM (A on Left, B on Right)
    auto bufA = makeClickBuffer(kProjectBpm, 16, kFreqClickA, kSeed, 0);
    auto bufB = makeClickBuffer(kProjectBpm, 16, kFreqClickB, kSeed + 1, 1);
    const int n = bufA.getNumSamples();
    std::vector<float> sigA(bufA.getReadPointer(0), bufA.getReadPointer(0) + n);
    std::vector<float> sigB(bufB.getReadPointer(1), bufB.getReadPointer(1) + n);

    const auto envA = computeNarrowbandEnvelope(sigA, kFreqClickA);
    const auto envB = computeNarrowbandEnvelope(sigB, kFreqClickB);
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
        delayedB[static_cast<std::size_t>(i + delaySamples)] = sigB[static_cast<std::size_t>(i)];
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

    // 3. Inject linear drift from 0 ms to +15.0 ms across 16 beats (variable deviation 7.5 ms > 5.0 ms)
    std::vector<float> drifted(static_cast<std::size_t>(n + 4096), 0.0f);
    const int burstLen = static_cast<int>(0.012 * kSampleRate);
    const int rampLen = static_cast<int>(0.0005 * kSampleRate);
    for (int b = 0; b < 16; ++b)
    {
        const double shiftMs = static_cast<double>(b) * 1.0;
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

    // 4 & 5. Single-channel continuous tone with known 2.5 ms gap and known step click
    auto tone = makeContinuousToneBuffer(kProjectBpm, 8, kFreqToneA, false, 0);
    const int tn = tone.getNumSamples();
    std::vector<float> tL(tone.getReadPointer(0), tone.getReadPointer(0) + tn);
    auto alwaysOne = [](std::int64_t) { return 1.0; };
    double baseRms = 0.0;
    auto cleanRms = computeMonoRms(tL, baseRms, alwaysOne);
    const auto cleanCont = analyzeSingleChannelContinuity(tL, cleanRms, baseRms, 2400, tn - 2400, alwaysOne);

    constexpr double injectedGapMs = 2.5;
    const int gapSamples = static_cast<int>(std::llround(injectedGapMs * kSampleRate / 1000.0));
    for (int i = 0; i < gapSamples; ++i)
        tL[static_cast<std::size_t>(kSampleRate + i)] = 0.0f;
    tL[static_cast<std::size_t>(2 * kSampleRate)] += 0.20f;

    auto defectRms = computeMonoRms(tL, baseRms, alwaysOne);
    const auto gapWin =
        analyzeSingleChannelContinuity(tL, defectRms, baseRms, kSampleRate - 2400, kSampleRate + 2400, alwaysOne);
    const auto clickWin = analyzeSingleChannelContinuity(tL, defectRms, baseRms, 2 * kSampleRate - 2400,
                                                         2 * kSampleRate + 2400, alwaysOne);

    r.measuredGapMs = gapWin.maxGapMs;
    r.measuredClicks = clickWin.clickCount;
    r.gapDetectionOk = cleanCont.maxGapMs == 0.0 && cleanCont.clickCount == 0 &&
                       std::abs(gapWin.maxGapMs - injectedGapMs) < 0.35 && gapWin.maxGapMs > StretchCriteria::maxGapMs;
    r.clickDetectionOk = clickWin.clickCount == 1;

    // --- Full-arrangement negative tests through the real analyzer + evaluateAlignmentCriteria ---
    const auto ideal = makeIdealControlArrangement();
    auto evaluateIdeal = [&](const IdealArrangementBuffers &bufs, const ControlClickBaseline *ctrlBase) {
        AlignmentAndGlitchReport rep;
        rep.engineName = "synthetic";
        rep.modeName = "realtime";
        rep.expectedToneRms = kSyntheticToneRms;
        analyzeClickArrangement(bufs.clickL, bufs.clickR, bufs.clickMono, bufs.seekClickL, bufs.seekClickR,
                                bufs.seekClickMono, rep);
        analyzeContinuousArrangement(bufs.toneL, bufs.toneR, bufs.toneMono, bufs.seekTone, rep);
        ControlClickBaseline base;
        if (ctrlBase)
            base = *ctrlBase;
        else
            base = {extractClicks(rep.contA), extractClicks(rep.contB), extractClicks(rep.contMix)};
        rep.verdict = evaluateAlignmentCriteria(rep, base);
        return rep;
    };

    const auto cleanRep = evaluateIdeal(ideal, nullptr);
    const ControlClickBaseline idealClicks{extractClicks(cleanRep.contA), extractClicks(cleanRep.contB),
                                           extractClicks(cleanRep.contMix)};
    r.cleanTimingOk = r.cleanTimingOk && cleanRep.verdict.passed;

    // Negative test (a): remove Track B's beat 17 attack during overlap (50 ms zeroed on B while A plays beat 17).
    {
        auto b = ideal;
        const std::int64_t center = beatsToSamples(17);
        const std::int64_t half50 = static_cast<std::int64_t>(0.025 * kSampleRate);
        for (std::int64_t i = center - half50; i < center + half50; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            b.clickR[ui] = 0.0f;
            b.clickMono[ui] = 0.5f * b.clickL[ui];
        }
        const auto rep = evaluateIdeal(b, &idealClicks);
        r.negMissingBMissedBeats = rep.trackBBeats.missedBeats;
        r.negMissingBMissedPairs = rep.skewAll.missedPairs;
        r.negMissingBOverlapRejected = !rep.verdict.passed && !rep.verdict.beatCountOk &&
                                       rep.trackBBeats.missedBeats >= 1 && rep.skewAll.missedPairs >= 1;
    }

    // Negative test (b): silence 50 ms of Track B ONLY during overlap (centered at beat 17, where A plays at gain
    // 0.75).
    {
        auto b = ideal;
        const std::int64_t center = beatsToSamples(17);
        const std::int64_t half50 = static_cast<std::int64_t>(0.025 * kSampleRate);
        for (std::int64_t i = center - half50; i < center + half50; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            b.toneR[ui] = 0.0f;
            b.toneMono[ui] = 0.5f * b.toneL[ui];
        }
        const auto rep = evaluateIdeal(b, &idealClicks);
        r.neg50msGapBMeasuredMs = rep.contB.splice.maxGapMs;
        r.neg50msGapBOverlapRejected = !rep.verdict.passed && !rep.verdict.gapOk && rep.contB.splice.maxGapMs >= 45.0;
    }

    // Negative test (c): inject a single click in splice on Track A.
    {
        auto b = ideal;
        const auto at = static_cast<std::size_t>(beatsToSamples(14));
        b.toneL[at] += 0.20f;
        b.toneMono[at] = 0.5f * (b.toneL[at] + b.toneR[at]);
        const auto rep = evaluateIdeal(b, &idealClicks);
        r.negClickMeasuredCount = rep.contA.splice.clickCount;
        r.negClickInRegionRejected = !rep.verdict.passed && !rep.verdict.clicksOk && rep.contA.splice.clickCount >= 1;
    }

    // Negative test (d1): 5 ms silence gap ONLY in play_start (t = 100 ms on Track A).
    {
        auto b = ideal;
        const std::int64_t start = static_cast<std::int64_t>(0.100 * kSampleRate);
        const std::int64_t len5ms = static_cast<std::int64_t>(0.005 * kSampleRate);
        for (std::int64_t i = start; i < start + len5ms; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            b.toneL[ui] = 0.0f;
            b.toneMono[ui] = 0.5f * b.toneR[ui];
        }
        const auto rep = evaluateIdeal(b, &idealClicks);
        r.negPlayStartGapMeasuredMs = rep.contA.playStart.maxGapMs;
        r.negPlayStartGapRejected = !rep.verdict.passed && !rep.verdict.gapOk && rep.contA.playStart.maxGapMs >= 4.0;
    }

    // Negative test (d2): 5 ms silence gap ONLY after a seek (100 ms after seek to beat 6 on Track A).
    {
        auto b = ideal;
        const std::int64_t start = b.seekTone[0].splitSample + static_cast<std::int64_t>(0.100 * kSampleRate);
        const std::int64_t len5ms = static_cast<std::int64_t>(0.005 * kSampleRate);
        for (std::int64_t i = start; i < start + len5ms; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            b.seekTone[0].left[ui] = 0.0f;
            b.seekTone[0].mono[ui] = 0.5f * b.seekTone[0].right[ui];
        }
        const auto rep = evaluateIdeal(b, &idealClicks);
        r.negSeekGapMeasuredMs = rep.contA.seek.maxGapMs;
        r.negSeekGapRejected = !rep.verdict.passed && !rep.verdict.gapOk && rep.contA.seek.maxGapMs >= 4.0;
    }

    // Negative test (e): 5 ms silence where play_start hands over to overall_steady, before and across the border.
    {
        r.negRegionBorderGapsRejected = true;
        r.negRegionBorderGapMeasuredMs = std::numeric_limits<double>::infinity();
        for (const double startSeconds : {0.420, 0.450, 0.4975, 0.5475})
        {
            auto b = ideal;
            const std::int64_t start = static_cast<std::int64_t>(startSeconds * kSampleRate);
            const std::int64_t len5ms = static_cast<std::int64_t>(0.005 * kSampleRate);
            for (std::int64_t i = start; i < start + len5ms; ++i)
            {
                const auto ui = static_cast<std::size_t>(i);
                b.toneL[ui] = 0.0f;
                b.toneMono[ui] = 0.5f * b.toneR[ui];
            }
            const auto rep = evaluateIdeal(b, &idealClicks);
            const double trackGap = std::max(rep.contA.playStart.maxGapMs, rep.contA.overallSteady.maxGapMs);
            const double mixGap = std::max(rep.contMix.playStart.maxGapMs, rep.contMix.overallSteady.maxGapMs);
            r.negRegionBorderGapMeasuredMs = std::min({r.negRegionBorderGapMeasuredMs, trackGap, mixGap});
            r.negRegionBorderGapsRejected = r.negRegionBorderGapsRejected && !rep.verdict.passed && !rep.verdict.gapOk;
        }
        r.negRegionBorderGapsRejected = r.negRegionBorderGapsRejected && r.negRegionBorderGapMeasuredMs >= 4.0;
    }

    // Negative test (f): the last 24 of 40 s are silent, so the median level the gaps are compared with is zero.
    {
        auto b = ideal;
        for (auto i = static_cast<std::size_t>(16 * kSampleRate); i < b.toneL.size(); ++i)
            b.toneL[i] = b.toneR[i] = b.toneMono[i] = 0.0f;
        const auto rep = evaluateIdeal(b, &idealClicks);
        r.negMostlySilentReferenceRms = rep.contMix.baselineRms;
        r.negMostlySilentRejected = !rep.verdict.passed && !rep.verdict.referenceOk;
    }

    // Negative test (g): the control clicks everywhere except on Track A's splice. Its clicks must not excuse one
    // there, so that must be the only reason for the rejection.
    {
        auto b = ideal;
        const auto at = static_cast<std::size_t>(beatsToSamples(14));
        b.toneL[at] += 0.20f;
        b.toneMono[at] = 0.5f * (b.toneL[at] + b.toneR[at]);
        ControlClickBaseline noisy{{5, 5, 5, 5, 5, 5}, {5, 5, 5, 5, 5, 5}, {5, 5, 5, 5, 5, 5}};
        const bool excusedWhenControlClicksThere = evaluateIdeal(b, &noisy).verdict.passed;
        noisy.trackA.splice = 0;
        const auto rep = evaluateIdeal(b, &noisy);
        r.negClickOverNoisyControlRejected =
            excusedWhenControlClicksThere && !rep.verdict.passed &&
            rep.verdict.failureReasons == std::vector<std::string>{"extra_clicks_a_splice"};
    }

    // Negative test (j): plant a 5 ms silence gap with a healthy capture (0 cache misses, 0 CPU mutes).
    // Real defects without capture invalidation must fail on the first attempt with zero retries.
    {
        int calls = 0;
        auto b = ideal;
        const std::int64_t start = beatsToSamples(4);
        const std::int64_t len5ms = static_cast<std::int64_t>(0.005 * kSampleRate);
        for (std::int64_t i = start; i < start + len5ms; ++i)
        {
            const auto ui = static_cast<std::size_t>(i);
            b.toneL[ui] = 0.0f;
            b.toneMono[ui] = 0.5f * b.toneR[ui];
        }
        const auto rep = runMeasurementWithInvalidRetry(kMaxInvalidMeasurementAttempts, [&]() {
            ++calls;
            return evaluateIdeal(b, &idealClicks);
        });
        r.negSilenceNoMissCalls = calls;
        r.negSilenceNoMissRejectedWithoutRetry = !rep.verdict.passed && rep.verdict.measurementValid &&
                                                 !rep.verdict.gapOk && calls == 1 && rep.measurementAttempts == 1 &&
                                                 rep.invalidAttempts == 0;
    }

    // Verify stretchLoop refuses loop shorter than crossfade and guards against 3x int overflow.
    {
        bool shortRefused = false;
        try
        {
            juce::AudioBuffer<float> tiny(2, 200);
            tiny.clear();
            (void)stretchLoop(tiny, 200); // fade is 480 samples
        }
        catch (const std::invalid_argument &)
        {
            shortRefused = true;
        }

        bool overflowRefused = false;
        try
        {
            juce::AudioBuffer<float> sampleBuf(2, 1024);
            sampleBuf.clear();
            (void)stretchLoop(sampleBuf, (std::numeric_limits<int>::max() / 3) + 10);
        }
        catch (const std::overflow_error &)
        {
            overflowRefused = true;
        }
        r.stretchLoopGuardsOk = shortRefused && overflowRefused;
    }

    return r;
}

te::TimeStretcher::Mode parseEngine(std::string_view name)
{
    if (name == "control" || name == "control_free_phase" || name == "prerendered")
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

// Warm a file in Tracktion's AudioFileCache and fail loudly if mapping or reading does not succeed.
te::AudioFileCache::Reader::Ptr warmFileInCache(te::Engine &engine, const te::AudioFile &file)
{
    auto &cache = engine.getAudioFileManager().cache;
    auto reader = cache.createReader(file);
    if (!reader)
        throw std::runtime_error("failed to create AudioFileCache reader for: " +
                                 file.getFile().getFullPathName().toStdString());
    juce::AudioBuffer<float> buf(std::max(1, file.getNumChannels()), 64);
    const auto ch = te::ChannelConfiguration::canonical(buf.getNumChannels());
    const te::SampleCount lastSample = std::max<te::SampleCount>(0, file.getLengthInSamples() - 1);
    bool readOk = false;
    for (int attempt = 0; attempt < 5 && !readOk; ++attempt)
    {
        readOk = reader->readSamples(64, buf, ch, 0, ch, 5000);
        if (!readOk)
            pump(20);
    }
    if (!readOk || !cache.hasMappedReader(file, 0) || !cache.hasMappedReader(file, lastSample))
        throw std::runtime_error("failed to warm AudioFileCache reader for: " +
                                 file.getFile().getFullPathName().toStdString());
    return reader;
}

struct EditRig
{
    juce::File folder;
    std::unique_ptr<te::Engine> engine;
    std::unique_ptr<te::Edit> edit;
    te::HostedAudioDeviceInterface *hosted = nullptr;
    int blockSize = 256;
    double projectBpm = kProjectBpm;

    explicit EditRig(int block, double bpm = kProjectBpm, bool disableCpuMuting = true)
        : blockSize(block), projectBpm(bpm)
    {
        folder = juce::File::getSpecialLocation(juce::File::tempDirectory)
                     .getChildFile("deejai_stretch_" + juce::Uuid().toDashedString());
        folder.createDirectory();

        te::SmartThumbnail::setEnabled(false);
        engine = std::make_unique<te::Engine>(std::make_unique<ProbeStorage>(folder), nullptr,
                                              std::make_unique<ProbeBehaviour>());
        // Deterministic hosted captures pump blocks as fast as possible, so wall-clock CPU load is
        // meaningless and must not mute blocks or freeze PlayHead (same as Tracktion's EnginePlayer).
        // Real-time load probes pass disableCpuMuting = false to keep Tracktion's default 0.98 limit.
        if (disableCpuMuting)
            engine->getDeviceManager().setCpuLimitBeforeMuting(kHostedCaptureCpuMuteLimit);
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
        edit->tempoSequence.getTempos()[0]->setBpm(projectBpm);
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
                                     bool applyFadeIn, bool applyFadeOut, double offsetBeats = 0.0,
                                     bool enableLoop = true)
    {
        const auto startTime = te::TimePosition::fromSeconds(beatsToSeconds(startBeat, projectBpm));
        const auto lenDur = te::TimeDuration::fromSeconds(beatsToSeconds(lengthBeats, projectBpm));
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
            if (enableLoop)
                clip->setLoopRangeBeats(
                    {te::BeatPosition::fromBeats(0.0), te::BeatPosition::fromBeats(static_cast<double>(kSourceBeats))});
        }
        else
        {
            clip->setTimeStretchMode(te::TimeStretcher::disabled);
            if (enableLoop)
                clip->setLoopRange({te::TimePosition::fromSeconds(0.0),
                                    te::TimeDuration::fromSeconds(beatsToSeconds(kSourceBeats, projectBpm))});
        }
        clip->setPosition(
            {{startTime, startTime + lenDur}, te::TimeDuration::fromSeconds(beatsToSeconds(offsetBeats, projectBpm))});
        if (applyFadeIn)
            clip->setFadeIn(te::TimeDuration::fromSeconds(beatsToSeconds(4.0, projectBpm)));
        if (applyFadeOut)
            clip->setFadeOut(te::TimeDuration::fromSeconds(beatsToSeconds(4.0, projectBpm)));
        return clip.get();
    }
};

struct CapturedStereo
{
    std::vector<float> left;
    std::vector<float> right;
    std::vector<float> mono;
};

CapturedStereo captureBlocks(te::Engine &engine, te::HostedAudioDeviceInterface &hosted, int blockSize,
                             std::int64_t numSamples, const std::vector<te::AudioFile> &playbackFiles,
                             CaptureHealth *health = nullptr)
{
    CapturedStereo out;
    out.left.resize(static_cast<std::size_t>(numSamples), 0.0f);
    out.right.resize(static_cast<std::size_t>(numSamples), 0.0f);
    out.mono.resize(static_cast<std::size_t>(numSamples), 0.0f);

    auto &dm = engine.getDeviceManager();
    auto &cache = engine.getAudioFileManager().cache;
    (void)cache.hasCacheMissed(true);

    std::vector<std::pair<te::AudioFile, te::SampleCount>> mappedCheckFiles;
    mappedCheckFiles.reserve(playbackFiles.size());
    for (const auto &f : playbackFiles)
        mappedCheckFiles.emplace_back(f, std::max<te::SampleCount>(0, f.getLengthInSamples() - 1));

    auto anyFileUnmapped = [&] {
        for (const auto &[af, lastSample] : mappedCheckFiles)
        {
            if (!cache.hasMappedReader(af, 0) || !cache.hasMappedReader(af, lastSample))
                return true;
        }
        return false;
    };

    juce::AudioBuffer<float> buf(2, blockSize);
    juce::MidiBuffer midi;
    for (std::int64_t pos = 0; pos < numSamples; pos += blockSize)
    {
        const int count = static_cast<int>(std::min<std::int64_t>(blockSize, numSamples - pos));
        buf.clear();
        midi.clear();
        juce::AudioBuffer<float> view(buf.getArrayOfWritePointers(), 2, count);

        // Tracktion's AudioFileCache::Reader::readSamples returns early on looped clips (loopLength > 1)
        // before setting cacheMissed. Checking mapped readers around each block covers looped clips too.
        const bool unmappedBefore = anyFileUnmapped();
        const double streamBefore = dm.getCurrentStreamTime();
        hosted.processBlock(view, midi);
        const double streamAfter = dm.getCurrentStreamTime();
        const bool cacheMissedFlag = cache.hasCacheMissed(true);
        const bool unmappedAfter = (!unmappedBefore && !cacheMissedFlag) ? anyFileUnmapped() : false;

        if (health)
        {
            ++health->totalBlocks;
            if (streamAfter == streamBefore)
                ++health->cpuMutedBlocks;
            if (cacheMissedFlag || unmappedBefore || unmappedAfter)
                ++health->cacheMissBlocks;
        }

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

// Tracktion-backed negative controls proving that capture invalidation (lost file read or DeviceManager
// CPU-overload muting) marks the measurement invalid rather than letting it pass.
void runCaptureInvalidityControls(RulerValidationResult &r)
{
    const auto ideal = makeIdealControlArrangement();
    AlignmentAndGlitchReport cleanRep;
    cleanRep.engineName = "synthetic";
    cleanRep.modeName = "realtime";
    cleanRep.expectedToneRms = kSyntheticToneRms;
    analyzeClickArrangement(ideal.clickL, ideal.clickR, ideal.clickMono, ideal.seekClickL, ideal.seekClickR,
                            ideal.seekClickMono, cleanRep);
    analyzeContinuousArrangement(ideal.toneL, ideal.toneR, ideal.toneMono, ideal.seekTone, cleanRep);
    const ControlClickBaseline base{extractClicks(cleanRep.contA), extractClicks(cleanRep.contB),
                                    extractClicks(cleanRep.contMix)};
    auto evaluateCleanWithHealth = [&](const CaptureHealth &health) {
        auto rep = cleanRep;
        rep.captureHealth = health;
        rep.verdict = evaluateAlignmentCriteria(rep, base);
        return rep;
    };

    // Negative test (h): plant a deterministic lost read on a looped Tracktion clip (release + delete file
    // after warming so MapperThread cannot remap it). Exercises the loopLength > 1 path and proves an invalid
    // capture fails with measurement_invalid_cache_miss even if audio metrics would otherwise pass.
    {
        EditRig rig(256);
        const auto wav = rig.folder.getChildFile("planted_miss.wav");
        writeWav24Stereo(wav, makeContinuousToneBuffer(kProjectBpm, kSourceBeats, kFreqToneA, false, 0));
        rig.edit->ensureNumberOfAudioTracks(1);
        auto *track = te::getAudioTracks(*rig.edit)[0];
        track->getOutput().setOutputToDefaultDevice(false);
        auto *clip = rig.addSpliceClip(track, "miss", wav, 0.0, kClipLengthBeats, false, te::TimeStretcher::disabled,
                                       false, false);
        const te::AudioFile playbackFile = clip->getPlaybackFile();
        auto warm = warmFileInCache(*rig.engine, playbackFile);
        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(20);

        rig.engine->getAudioFileManager().releaseFile(playbackFile);
        wav.deleteFile();
        const auto rep = runMeasurementWithInvalidRetry(kMaxInvalidMeasurementAttempts, [&]() {
            CaptureHealth health;
            (void)captureBlocks(*rig.engine, *rig.hosted, 256, 256 * 2, {playbackFile}, &health);
            return evaluateCleanWithHealth(health);
        });
        transport.stop(false, false);

        const bool hasReason = std::find(rep.verdict.failureReasons.begin(), rep.verdict.failureReasons.end(),
                                         "measurement_invalid_cache_miss") != rep.verdict.failureReasons.end();
        r.negPlantedCacheMissBlocks = rep.captureHealth.cacheMissBlocks;
        r.negPlantedCacheMissAttempts = rep.measurementAttempts;
        r.negPlantedCacheMissInvalid = !rep.verdict.passed && !rep.verdict.measurementValid && hasReason &&
                                       rep.captureHealth.cacheMissBlocks > 0 &&
                                       rep.measurementAttempts == kMaxInvalidMeasurementAttempts &&
                                       rep.invalidAttempts == kMaxInvalidMeasurementAttempts;
    }

    // Negative test (i): plant a deterministic DeviceManager CPU-overload mute by setting a tiny CPU limit.
    // Proves captureBlocks detects streamTime stalling and fails with measurement_invalid_cpu_muted.
    {
        EditRig rig(256, kProjectBpm, false);
        rig.engine->getDeviceManager().setCpuLimitBeforeMuting(1e-9);
        const auto wav = rig.folder.getChildFile("planted_cpumute.wav");
        writeWav24Stereo(wav, makeContinuousToneBuffer(kProjectBpm, kSourceBeats, kFreqToneA, false, 0));
        rig.edit->ensureNumberOfAudioTracks(1);
        auto *track = te::getAudioTracks(*rig.edit)[0];
        track->getOutput().setOutputToDefaultDevice(false);
        auto *clip = rig.addSpliceClip(track, "mute", wav, 0.0, kClipLengthBeats, false, te::TimeStretcher::disabled,
                                       false, false);
        const te::AudioFile playbackFile = clip->getPlaybackFile();
        auto warm = warmFileInCache(*rig.engine, playbackFile);
        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(20);

        const auto rep = runMeasurementWithInvalidRetry(kMaxInvalidMeasurementAttempts, [&]() {
            CaptureHealth health;
            (void)captureBlocks(*rig.engine, *rig.hosted, 256, 256 * 4, {playbackFile}, &health);
            return evaluateCleanWithHealth(health);
        });
        transport.stop(false, false);

        const bool hasReason = std::find(rep.verdict.failureReasons.begin(), rep.verdict.failureReasons.end(),
                                         "measurement_invalid_cpu_muted") != rep.verdict.failureReasons.end();
        r.negPlantedCpuMuteBlocks = rep.captureHealth.cpuMutedBlocks;
        r.negPlantedCpuMuteAttempts = rep.measurementAttempts;
        r.negPlantedCpuMuteInvalid = !rep.verdict.passed && !rep.verdict.measurementValid && hasReason &&
                                     rep.captureHealth.cpuMutedBlocks > 0 &&
                                     rep.measurementAttempts == kMaxInvalidMeasurementAttempts &&
                                     rep.invalidAttempts == kMaxInvalidMeasurementAttempts;
    }
}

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
    writeWav24Stereo(wav16A, makeContinuousToneBuffer(kClipABpm, kSourceBeats, kFreqToneA, false, 0));
    writeWav24Stereo(wav16B, makeContinuousToneBuffer(kClipBBpm, kSourceBeats, kFreqToneB, false, 1));
    writeWav24Stereo(wav64A, makeContinuousToneBuffer(kClipABpm, 64, kFreqToneA, false, 0));

    rig.edit->ensureNumberOfAudioTracks(3);
    auto tracks = te::getAudioTracks(*rig.edit);
    for (auto *t : tracks)
        t->getOutput().setOutputToDefaultDevice(false);

    {
        const auto t0 = Clock::now();
        auto *clip = rig.addSpliceClip(tracks[0], "p16", wav16A, 0.0, kSourceBeats, true, mode, false, false);
        const bool ok = waitForProxyReady(*rig.engine, *clip, 30000);
        rep.render16BeatsMs = msBetween(t0, Clock::now());
        rep.proxyReadyOk = ok;
        clip->removeFromParent();
    }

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

    {
        const auto wavLiveA = rig.folder.getChildFile("proxyLiveA.wav");
        const auto wavLiveB = rig.folder.getChildFile("proxyLiveB.wav");
        writeWav24Stereo(wavLiveA, makeContinuousToneBuffer(kClipABpm, kSourceBeats, kFreqToneA, false, 0));
        writeWav24Stereo(wavLiveB, makeContinuousToneBuffer(kClipBBpm, kSourceBeats, kFreqToneB, false, 1));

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

// Run only the continuous-tone pass for the unstretched control to obtain the exact per-region click baseline.
ControlClickBaseline measureControlClickBaseline(int blockSize, double projectBpm = kProjectBpm,
                                                 CaptureHealth *healthOut = nullptr)
{
    EditRig rig(blockSize, projectBpm);
    const auto wavA = rig.folder.getChildFile("ctrlToneA.wav");
    const auto wavB = rig.folder.getChildFile("ctrlToneB.wav");
    writeWav24Stereo(wavA, makeContinuousToneBuffer(projectBpm, kSourceBeats, kFreqToneA, false, 0));
    writeWav24Stereo(wavB, makeContinuousToneBuffer(projectBpm, kSourceBeats, kFreqToneB, false, 1));

    rig.edit->ensureNumberOfAudioTracks(2);
    auto tracks = te::getAudioTracks(*rig.edit);
    tracks[0]->getOutput().setOutputToDefaultDevice(false);
    tracks[1]->getOutput().setOutputToDefaultDevice(false);

    auto *clipA =
        rig.addSpliceClip(tracks[0], "A", wavA, 0.0, kClipLengthBeats, false, te::TimeStretcher::disabled, false, true);
    auto *clipB = rig.addSpliceClip(tracks[1], "B", wavB, kClipBStartBeat, kClipLengthBeats, false,
                                    te::TimeStretcher::disabled, true, false);
    const std::vector<te::AudioFile> playbackFiles{clipA->getPlaybackFile(), clipB->getPlaybackFile()};
    auto warmA = warmFileInCache(*rig.engine, playbackFiles[0]);
    auto warmB = warmFileInCache(*rig.engine, playbackFiles[1]);

    rig.enableAudioOutput();
    auto &transport = rig.edit->getTransport();
    transport.setLoopRange({te::TimePosition::fromSeconds(0.0),
                            te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats, projectBpm))});
    transport.looping = true;
    transport.setPosition(te::TimePosition::fromSeconds(0.0));
    transport.play(false);
    pump(100);

    const auto cap = captureBlocks(*rig.engine, *rig.hosted, blockSize, beatsToSamples(kTotalLoopedBeats, projectBpm),
                                   playbackFiles, healthOut);
    const std::int64_t halfWin = static_cast<std::int64_t>(0.250 * kSampleRate);
    const double samplesPerBeat = beatsToSeconds(1.0, projectBpm) * kSampleRate;

    std::array<SeekContinuousSample, 3> seeks;
    double cursorBeat = static_cast<double>(kTotalLoopedBeats % kRegionLoopBeats);
    for (std::size_t si = 0; si < kSeekTargets.size(); ++si)
    {
        auto &sk = seeks[si];
        sk.seekBeat = kSeekTargets[si];
        sk.preStartBeat = cursorBeat;
        sk.splitSample = halfWin;
        const auto pre = captureBlocks(*rig.engine, *rig.hosted, blockSize, halfWin, playbackFiles, healthOut);
        transport.setPosition(te::TimePosition::fromSeconds(beatsToSeconds(sk.seekBeat, projectBpm)));
        const auto post = captureBlocks(*rig.engine, *rig.hosted, blockSize, 2 * halfWin, playbackFiles, healthOut);
        sk.left = pre.left;
        sk.left.insert(sk.left.end(), post.left.begin(), post.left.end());
        sk.right = pre.right;
        sk.right.insert(sk.right.end(), post.right.begin(), post.right.end());
        sk.mono = pre.mono;
        sk.mono.insert(sk.mono.end(), post.mono.begin(), post.mono.end());
        cursorBeat = std::fmod(static_cast<double>(sk.seekBeat) + 2.0 * halfWin / samplesPerBeat,
                               static_cast<double>(kRegionLoopBeats));
    }
    transport.stop(false, false);

    AlignmentAndGlitchReport tmp;
    analyzeContinuousArrangement(cap.left, cap.right, cap.mono, seeks, tmp, projectBpm);
    return {extractClicks(tmp.contA), extractClicks(tmp.contB), extractClicks(tmp.contMix)};
}

AlignmentAndGlitchReport runAlignmentAndGlitch(const std::string &engineName, const std::string &modeName,
                                               int blockSize, const std::string &exportWavDir = "",
                                               const ControlClickBaseline *controlBaselineOverride = nullptr,
                                               double projectBpm = kProjectBpm, double sourceSampleRate = kSampleRate)
{
    AlignmentAndGlitchReport rep;
    rep.engineName = engineName;
    rep.modeName = modeName;
    rep.blockSize = blockSize;
    rep.projectBpm = projectBpm;
    rep.sourceSampleRate = sourceSampleRate;

    const auto mode = parseEngine(engineName);
    const bool useProxy = (modeName == "proxy");

    // --- Part 1: Click-train timing measurement (A on Left, B on Right, hosted block-by-block) ---
    {
        EditRig rig(blockSize, projectBpm);
        const auto wavA = rig.folder.getChildFile("clickA.wav");
        const auto wavB = rig.folder.getChildFile("clickB.wav");
        writeWav24Stereo(
            wavA,
            makeSource(
                engineName, kClipABpm,
                [&](double bpm) { return makeClickBuffer(bpm, kSourceBeats, kFreqClickA, kSeed, 0, sourceSampleRate); },
                projectBpm, sourceSampleRate),
            sourceSampleRate);
        writeWav24Stereo(wavB,
                         makeSource(
                             engineName, kClipBBpm,
                             [&](double bpm) {
                                 return makeClickBuffer(bpm, kSourceBeats, kFreqClickB, kSeed + 1, 1, sourceSampleRate);
                             },
                             projectBpm, sourceSampleRate),
                         sourceSampleRate);

        rig.edit->ensureNumberOfAudioTracks(2);
        auto tracks = te::getAudioTracks(*rig.edit);
        tracks[0]->getOutput().setOutputToDefaultDevice(false);
        tracks[1]->getOutput().setOutputToDefaultDevice(false);

        auto *clipA = rig.addSpliceClip(tracks[0], "A", wavA, 0.0, kClipLengthBeats, useProxy, mode, false, false);
        auto *clipB =
            rig.addSpliceClip(tracks[1], "B", wavB, kClipBStartBeat, kClipLengthBeats, useProxy, mode, false, false);

        if (useProxy && mode != te::TimeStretcher::disabled)
            rep.proxyReadyOk = waitForProxyReady(*rig.engine, *clipA) && waitForProxyReady(*rig.engine, *clipB);

        const std::vector<te::AudioFile> playbackFiles{clipA->getPlaybackFile(), clipB->getPlaybackFile()};
        auto warmA = warmFileInCache(*rig.engine, playbackFiles[0]);
        auto warmB = warmFileInCache(*rig.engine, playbackFiles[1]);

        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setLoopRange({te::TimePosition::fromSeconds(0.0),
                                te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats, projectBpm))});
        transport.looping = true;
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(100);

        const std::int64_t loopedSamples = beatsToSamples(kTotalLoopedBeats, projectBpm) + kSampleRate / 2;
        const auto loopedCap =
            captureBlocks(*rig.engine, *rig.hosted, blockSize, loopedSamples, playbackFiles, &rep.captureHealth);

        std::array<std::vector<float>, 3> seekL, seekR, seekMono;
        for (std::size_t si = 0; si < kSeekTargets.size(); ++si)
        {
            transport.setPosition(te::TimePosition::fromSeconds(beatsToSeconds(kSeekTargets[si], projectBpm)));
            pump(20);
            const auto seekCap =
                captureBlocks(*rig.engine, *rig.hosted, blockSize, beatsToSamples(8, projectBpm) + kSampleRate / 2,
                              playbackFiles, &rep.captureHealth);
            seekL[si] = seekCap.left;
            seekR[si] = seekCap.right;
            seekMono[si] = seekCap.mono;
        }
        transport.stop(false, false);

        analyzeClickArrangement(loopedCap.left, loopedCap.right, loopedCap.mono, seekL, seekR, seekMono, rep,
                                projectBpm);
    }

    // --- Part 2: Continuous tone gap & click measurement (A on Left, B on Right, hosted block-by-block) ---
    {
        EditRig rig(blockSize, projectBpm);
        const auto wavA = rig.folder.getChildFile("toneA.wav");
        const auto wavB = rig.folder.getChildFile("toneB.wav");
        const bool freePhase = engineName == "control_free_phase";
        const double phaseOffset = freePhase ? kFreePhaseOffset : 0.0;
        const auto toneA = makeSource(
            engineName, kClipABpm,
            [&](double bpm) {
                return makeContinuousToneBuffer(bpm, kSourceBeats, freePhase ? kFreqToneFreeA : kFreqToneA, false, 0,
                                                sourceSampleRate, phaseOffset);
            },
            projectBpm, sourceSampleRate);
        const auto toneB = makeSource(
            engineName, kClipBBpm,
            [&](double bpm) {
                return makeContinuousToneBuffer(bpm, kSourceBeats, freePhase ? kFreqToneFreeB : kFreqToneB, false, 1,
                                                sourceSampleRate, phaseOffset);
            },
            projectBpm, sourceSampleRate);
        writeWav24Stereo(wavA, toneA, sourceSampleRate);
        writeWav24Stereo(wavB, toneB, sourceSampleRate);

        rig.edit->ensureNumberOfAudioTracks(2);
        auto tracks = te::getAudioTracks(*rig.edit);
        tracks[0]->getOutput().setOutputToDefaultDevice(false);
        tracks[1]->getOutput().setOutputToDefaultDevice(false);

        auto *clipA = rig.addSpliceClip(tracks[0], "A", wavA, 0.0, kClipLengthBeats, useProxy, mode, false, true);
        auto *clipB =
            rig.addSpliceClip(tracks[1], "B", wavB, kClipBStartBeat, kClipLengthBeats, useProxy, mode, true, false);

        if (useProxy && mode != te::TimeStretcher::disabled)
            rep.proxyReadyOk =
                rep.proxyReadyOk && waitForProxyReady(*rig.engine, *clipA) && waitForProxyReady(*rig.engine, *clipB);

        const std::vector<te::AudioFile> playbackFiles{clipA->getPlaybackFile(), clipB->getPlaybackFile()};
        auto warmA = warmFileInCache(*rig.engine, playbackFiles[0]);
        auto warmB = warmFileInCache(*rig.engine, playbackFiles[1]);

        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setLoopRange({te::TimePosition::fromSeconds(0.0),
                                te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats, projectBpm))});
        transport.looping = true;
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(100);

        const std::int64_t loopedSamples = beatsToSamples(kTotalLoopedBeats, projectBpm);
        const auto cap =
            captureBlocks(*rig.engine, *rig.hosted, blockSize, loopedSamples, playbackFiles, &rep.captureHealth);

        const std::int64_t halfWin = static_cast<std::int64_t>(0.250 * kSampleRate);
        const double samplesPerBeat = beatsToSeconds(1.0, projectBpm) * kSampleRate;
        std::array<SeekContinuousSample, 3> seeks;
        double cursorBeat = static_cast<double>(kTotalLoopedBeats % kRegionLoopBeats);
        for (std::size_t si = 0; si < kSeekTargets.size(); ++si)
        {
            auto &sk = seeks[si];
            sk.seekBeat = kSeekTargets[si];
            sk.preStartBeat = cursorBeat;
            sk.splitSample = halfWin;
            const auto pre =
                captureBlocks(*rig.engine, *rig.hosted, blockSize, halfWin, playbackFiles, &rep.captureHealth);
            transport.setPosition(te::TimePosition::fromSeconds(beatsToSeconds(sk.seekBeat, projectBpm)));
            const auto post =
                captureBlocks(*rig.engine, *rig.hosted, blockSize, 2 * halfWin, playbackFiles, &rep.captureHealth);
            sk.left = pre.left;
            sk.left.insert(sk.left.end(), post.left.begin(), post.left.end());
            sk.right = pre.right;
            sk.right.insert(sk.right.end(), post.right.begin(), post.right.end());
            sk.mono = pre.mono;
            sk.mono.insert(sk.mono.end(), post.mono.begin(), post.mono.end());
            cursorBeat = std::fmod(static_cast<double>(sk.seekBeat) + 2.0 * halfWin / samplesPerBeat,
                                   static_cast<double>(kRegionLoopBeats));
        }
        transport.stop(false, false);

        analyzeContinuousArrangement(cap.left, cap.right, cap.mono, seeks, rep, projectBpm);

        // Only meaningful when Tracktion plays the file as it is: no stretch, no resampling, whole-sample beats.
        if (mode == te::TimeStretcher::disabled && projectBpm == kProjectBpm && sourceSampleRate == kSampleRate)
        {
            const auto ideal = makeIdealArrangement(toneA, toneB);
            AlignmentAndGlitchReport cut;
            analyzeContinuousArrangement(ideal.toneL, ideal.toneR, ideal.toneMono, ideal.seekTone, cut);
            rep.hardCut.measured = true;
            rep.hardCut.clicks = {extractClicks(cut.contA), extractClicks(cut.contB), extractClicks(cut.contMix)};
            for (std::size_t i = 0; i < std::min(cap.left.size(), ideal.toneL.size()); ++i)
            {
                rep.hardCut.maxAbsDiff =
                    std::max({rep.hardCut.maxAbsDiff, std::abs(static_cast<double>(cap.left[i]) - ideal.toneL[i]),
                              std::abs(static_cast<double>(cap.right[i]) - ideal.toneR[i])});
            }
        }
    }

    // --- Part 3: Proxy generation timing & audio-while-generating (proxy mode only) ---
    if (useProxy && mode != te::TimeStretcher::disabled)
        rep.proxyReport = measureProxyGeneration(mode, blockSize);

    // --- Part 4: Unified criteria evaluation against live unstretched control click baseline ---
    if (controlBaselineOverride != nullptr)
        rep.controlClicks = *controlBaselineOverride;
    else if (engineName == "control")
        rep.controlClicks = {extractClicks(rep.contA), extractClicks(rep.contB), extractClicks(rep.contMix)};
    else
        rep.controlClicks = measureControlClickBaseline(blockSize, projectBpm, &rep.captureHealth);

    rep.verdict = evaluateAlignmentCriteria(rep, rep.controlClicks);

    // --- Optional Part 5: Export musical listening WAV for the project owner (full stereo centered mix) ---
    if (!exportWavDir.empty())
    {
        EditRig rig(blockSize, projectBpm);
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
        const std::vector<te::AudioFile> playbackFiles{clipA->getPlaybackFile(), clipB->getPlaybackFile()};
        auto warmA = warmFileInCache(*rig.engine, playbackFiles[0]);
        auto warmB = warmFileInCache(*rig.engine, playbackFiles[1]);

        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.setLoopRange({te::TimePosition::fromSeconds(0.0),
                                te::TimeDuration::fromSeconds(beatsToSeconds(kRegionLoopBeats, projectBpm))});
        transport.looping = true;
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(100);

        const auto cap =
            captureBlocks(*rig.engine, *rig.hosted, blockSize, beatsToSamples(48, projectBpm), playbackFiles, nullptr);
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

void writeCaptureHealthJson(std::ostream &out, const CaptureHealth &h, int attempts, int invalidAttempts)
{
    out << "{\"total_blocks\":" << h.totalBlocks << ",\"cpu_muted_blocks\":" << h.cpuMutedBlocks
        << ",\"cache_miss_blocks\":" << h.cacheMissBlocks << ",\"attempts\":" << attempts
        << ",\"invalid_attempts\":" << invalidAttempts << "}";
}

void writeVerdictJson(std::ostream &out, const AlignmentVerdict &v)
{
    auto b = [](bool x) { return x ? "true" : "false"; };
    out << "{\"measurement_valid\":" << b(v.measurementValid) << ",\"proxy_ready_ok\":" << b(v.proxyReadyOk)
        << ",\"channel_isolation_ok\":" << b(v.channelIsolationOk) << ",\"beat_count_ok\":" << b(v.beatCountOk)
        << ",\"timing_variable_ok\":" << b(v.timingVariableOk)
        << ",\"simultaneous_skew_ok\":" << b(v.simultaneousSkewOk) << ",\"gap_ok\":" << b(v.gapOk)
        << ",\"clicks_ok\":" << b(v.clicksOk) << ",\"pitch_ok\":" << b(v.pitchOk)
        << ",\"reference_ok\":" << b(v.referenceOk) << ",\"passed\":" << b(v.passed) << ",\"failure_reasons\":[";
    for (std::size_t i = 0; i < v.failureReasons.size(); ++i)
        out << (i ? "," : "") << "\"" << v.failureReasons[i] << "\"";
    out << "]}";
}

void writeAlignmentJson(std::ostream &out, const AlignmentAndGlitchReport &r)
{
    out << std::setprecision(6);
    out << "{\"engine\":\"" << r.engineName << "\",\"mode\":\"" << r.modeName << "\",\"block\":" << r.blockSize
        << ",\"project_bpm\":" << r.projectBpm << ",\"source_sample_rate\":" << r.sourceSampleRate
        << ",\"v36_patches\":" << (r.v36Patches ? "true" : "false")
        << ",\"proxy_ready_ok\":" << (r.proxyReadyOk ? "true" : "false")
        << ",\"channel_isolation\":{\"max_crosstalk_a_to_b\":" << r.maxCrosstalkAtoB
        << ",\"max_crosstalk_b_to_a\":" << r.maxCrosstalkBtoA
        << ",\"ok\":" << (r.verdict.channelIsolationOk ? "true" : "false") << "}"
        << ",\"criteria\":{\"max_variable_ms\":" << StretchCriteria::maxVariableMisalignmentMs
        << ",\"max_gap_ms\":" << StretchCriteria::maxGapMs
        << ",\"max_extra_clicks\":" << StretchCriteria::maxExtraClicksOverControl
        << ",\"min_fade_active_gain\":" << StretchCriteria::minFadeActiveGain
        << ",\"expected_tone_rms\":" << r.expectedToneRms
        << ",\"max_reference_level_error_db\":" << StretchCriteria::maxReferenceLevelErrorDb
        << "},\"timing\":{\"all\":";
    writeTimingJson(out, r.allBeats);
    out << ",\"track_a\":";
    writeTimingJson(out, r.trackABeats);
    out << ",\"track_b\":";
    writeTimingJson(out, r.trackBBeats);
    out << ",\"mix\":";
    writeTimingJson(out, r.mixBeats);
    out << ",\"track_median_diff_ms\":" << r.trackMedianDiffMs << ",\"simultaneous_skew\":{\"all\":";
    writeSkewJson(out, r.skewAll);
    out << ",\"splice\":";
    writeSkewJson(out, r.skewSplice);
    out << ",\"after_loop\":";
    writeSkewJson(out, r.skewAfterLoop);
    out << ",\"after_seek\":";
    writeSkewJson(out, r.skewAfterSeek);
    out << "},\"clip_start\":";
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
        << "},\"continuity\":{\"track_a\":";
    writeChannelContinuityJson(out, r.contA);
    out << ",\"track_b\":";
    writeChannelContinuityJson(out, r.contB);
    out << ",\"mix\":";
    writeChannelContinuityJson(out, r.contMix);
    out << "},\"proxy\":{\"render_16_beats_ms\":" << r.proxyReport.render16BeatsMs
        << ",\"render_64_beats_ms\":" << r.proxyReport.render64BeatsMs
        << ",\"render_two_clips_ms\":" << r.proxyReport.renderTwoClipsMs
        << ",\"while_generating_peak\":" << r.proxyReport.whileGeneratingPeak
        << ",\"while_generating_blocks\":" << r.proxyReport.whileGeneratingBlocks
        << ",\"while_generating_silent_blocks\":" << r.proxyReport.whileGeneratingSilentBlocks
        << ",\"time_to_first_audio_ms\":" << r.proxyReport.timeToFirstAudioMs
        << ",\"switch_max_curvature\":" << r.proxyReport.switchMaxCurvature
        << ",\"proxy_ready_ok\":" << (r.proxyReport.proxyReadyOk ? "true" : "false") << "}";
    if (r.hardCut.measured)
    {
        out << ",\"hard_cut_reference\":{\"max_abs_diff\":" << r.hardCut.maxAbsDiff << ",\"clicks\":";
        writeClickBaselineJson(out, r.hardCut.clicks);
        out << "}";
    }
    out << ",\"control_clicks\":";
    writeClickBaselineJson(out, r.controlClicks);
    out << ",\"capture_health\":";
    writeCaptureHealthJson(out, r.captureHealth, r.measurementAttempts, r.invalidAttempts);
    out << ",\"verdict\":";
    writeVerdictJson(out, r.verdict);
    out << ",\"passed\":" << (r.verdict.passed ? "true" : "false") << "}\n";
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

    EditRig rig(blockSize, kProjectBpm, false);
    const auto wavA = rig.folder.getChildFile("rtToneA.wav");
    const auto wavB = rig.folder.getChildFile("rtToneB.wav");
    writeWav24Stereo(wavA, makeSource(engineName, kClipABpm, [](double bpm) {
                         return makeContinuousToneBuffer(bpm, kSourceBeats, kFreqToneA, false, -1);
                     }));
    writeWav24Stereo(wavB, makeSource(engineName, kClipBBpm, [](double bpm) {
                         return makeContinuousToneBuffer(bpm, kSourceBeats, kFreqToneB, true, -1);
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

        const double nearStart = (trackCount == 2 && !isA) ? kClipBStartBeat : 0.0;
        const double nearLen = (trackCount == 2) ? kClipLengthBeats : kRegionLoopBeats;
        auto *nearClip = rig.addSpliceClip(track, "near", wav, nearStart, nearLen, useProxy, mode, false, false);
        if (trackCount > 2)
            nearClip->setGainDB(-18.0f);
        allClips.push_back(nearClip);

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
            transport.setPosition(te::TimePosition::fromSeconds(13.0));
            transport.play(false);
            pump(1500);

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

// Full prerendered evaluation:
// 1. 4-minute songs across 6 BPMs with WAV read + stretch + WAV write timing and memory footprint.
// 2. Non-zero source offset (clip starting at beat 8 of a 32-beat stretched file).
// 3. 44.1 kHz source played in a 48 kHz Tracktion project.
// 4. Fractional project BPM (127.3 BPM) with non-integer sample loop duration.
// 5. Independent Left/Right stereo channels (no stereo collapse or L<->R bleed).
int runPrerender(bool allowFail)
{
    constexpr int songBeats = 480;
    const double offsetA = calibrateOnsetOffsetMs(kFreqClickA);
    const double offsetB = calibrateOnsetOffsetMs(kFreqClickB);
    bool passed = true;

    const auto tmpDir = juce::File::getSpecialLocation(juce::File::tempDirectory)
                            .getChildFile("deejai_prerender_" + juce::Uuid().toDashedString());
    tmpDir.createDirectory();

    std::cout << std::setprecision(6) << "{\"output_seconds\":" << beatsToSeconds(songBeats) << ",\"songs\":[";
    bool first = true;
    double maxSongOfflineBuffersMb = 0.0;
    double maxSongLoop3xBuffersMb = 0.0;
    for (double bpm : {70.0, 90.0, 100.0, 128.0, 140.0, 174.0})
    {
        const auto srcFile = tmpDir.getChildFile("song_in_" + juce::String(static_cast<int>(bpm)) + ".wav");
        const auto dstFile = tmpDir.getChildFile("song_out_" + juce::String(static_cast<int>(bpm)) + ".wav");
        writeWav24Stereo(srcFile, makeClickBuffer(bpm, songBeats, kFreqClickA, kSeed, -1));

        const auto tRead0 = Clock::now();
        double readSr = 0.0;
        const auto song = readWavToBuffer(srcFile, readSr);
        const double readMs = msBetween(tRead0, Clock::now());

        const int outSamples = static_cast<int>(beatsToSamples(songBeats));
        const auto tStretch0 = Clock::now();
        const auto out = stretchOffline(song, outSamples, readSr);
        const double stretchMs = msBetween(tStretch0, Clock::now());

        const auto tWrite0 = Clock::now();
        writeWav24Stereo(dstFile, out, readSr);
        const double writeMs = msBetween(tWrite0, Clock::now());

        const double inBytes = static_cast<double>(song.getNumChannels()) * song.getNumSamples() * sizeof(float);
        const double outBytes = static_cast<double>(out.getNumChannels()) * out.getNumSamples() * sizeof(float);
        const double offlineBufMb = (inBytes + outBytes) / (1024.0 * 1024.0);
        const double loop3xBufMb = (3.0 * inBytes + 3.0 * outBytes + outBytes) / (1024.0 * 1024.0);
        maxSongOfflineBuffersMb = std::max(maxSongOfflineBuffersMb, offlineBufMb);
        maxSongLoop3xBuffersMb = std::max(maxSongLoop3xBuffersMb, loop3xBufMb);

        const std::vector<float> mono(out.getReadPointer(0), out.getReadPointer(0) + out.getNumSamples());
        const auto env = computeNarrowbandEnvelope(mono, kFreqClickA);
        std::vector<BeatMeasurement> found;
        found.reserve(songBeats);
        for (int b = 0; b < songBeats; ++b)
        {
            double peak = 0.0;
            const auto [ok, error] = detectBeatOnset(env, beatsToSamples(b), offsetA, 0.035, peak);
            found.push_back({b, "song", 'A', ok, error, peak});
        }
        const auto timing = summarizeErrors(found);
        const bool songOk = timing.missedBeats == 0 &&
                            timing.maxVariableMs <= StretchCriteria::maxVariableMisalignmentMs &&
                            timing.worstAbsMs <= StretchCriteria::maxVariableMisalignmentMs;
        passed = passed && songOk;

        std::cout << (first ? "" : ",") << "\n{\"bpm\":" << bpm << ",\"read_wav_ms\":" << readMs
                  << ",\"stretch_ms\":" << stretchMs << ",\"write_wav_ms\":" << writeMs
                  << ",\"total_prep_ms\":" << (readMs + stretchMs + writeMs)
                  << ",\"in_buffer_mb\":" << (inBytes / (1024.0 * 1024.0))
                  << ",\"out_buffer_mb\":" << (outBytes / (1024.0 * 1024.0))
                  << ",\"offline_buffers_mb\":" << offlineBufMb << ",\"timing\":";
        writeTimingJson(std::cout, timing);
        std::cout << ",\"passed\":" << (songOk ? "true" : "false") << "}";
        first = false;
        srcFile.deleteFile();
        dstFile.deleteFile();
    }
    const double peakWorkingSetMb = getProcessPeakWorkingSetMb();

    // Extra scenario 1: Clip starting in the middle of a 32-beat file (offset = 8 beats, length = 16 beats).
    TimingSummary offsetTiming;
    ContinuityStats offsetCont;
    double offsetReferenceRms = 0.0;
    bool offsetOk = false;
    {
        constexpr int totalBeats = 32;
        constexpr int clipOffsetBeats = 8;
        constexpr int playBeats = 16;

        EditRig rig(256);
        const auto clickFile = rig.folder.getChildFile("off_click.wav");
        const auto toneFile = rig.folder.getChildFile("off_tone.wav");
        const auto stretchedClick = stretchOffline(makeClickBuffer(kClipABpm, totalBeats, kFreqClickA, kSeed, 0),
                                                   static_cast<int>(beatsToSamples(totalBeats)));
        const auto stretchedTone = stretchOffline(makeContinuousToneBuffer(kClipABpm, totalBeats, kFreqToneA, false, 0),
                                                  static_cast<int>(beatsToSamples(totalBeats)));
        writeWav24Stereo(clickFile, stretchedClick);
        writeWav24Stereo(toneFile, stretchedTone);

        rig.edit->ensureNumberOfAudioTracks(1);
        auto *track = te::getAudioTracks(*rig.edit)[0];
        track->getOutput().setOutputToDefaultDevice(false);

        CaptureHealth offsetHealth;
        auto *clipC = rig.addSpliceClip(track, "offC", clickFile, 0.0, playBeats, true, te::TimeStretcher::disabled,
                                        false, false, clipOffsetBeats, false);
        const te::AudioFile fileC = clipC->getPlaybackFile();
        auto warmC = warmFileInCache(*rig.engine, fileC);
        rig.enableAudioOutput();
        auto &transport = rig.edit->getTransport();
        transport.looping = false;
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(100);
        const auto capC = captureBlocks(*rig.engine, *rig.hosted, 256, beatsToSamples(playBeats) + kSampleRate / 2,
                                        {fileC}, &offsetHealth);
        transport.stop(false, false);

        const auto env = computeNarrowbandEnvelope(capC.left, kFreqClickA);
        std::vector<BeatMeasurement> bm;
        for (int b = 0; b < playBeats; ++b)
        {
            double pk = 0.0;
            const auto [ok, err] = detectBeatOnset(env, beatsToSamples(b), offsetA, 0.035, pk);
            bm.push_back({b, "offset", 'A', ok, err, pk});
        }
        offsetTiming = summarizeErrors(bm);

        clipC->removeFromParent();
        auto *clipT = rig.addSpliceClip(track, "offT", toneFile, 0.0, playBeats, true, te::TimeStretcher::disabled,
                                        false, false, clipOffsetBeats, false);
        const te::AudioFile fileT = clipT->getPlaybackFile();
        auto warmT = warmFileInCache(*rig.engine, fileT);
        rig.enableAudioOutput();
        transport.setPosition(te::TimePosition::fromSeconds(0.0));
        transport.play(false);
        pump(100);
        const auto capT =
            captureBlocks(*rig.engine, *rig.hosted, 256, beatsToSamples(playBeats), {fileT}, &offsetHealth);
        transport.stop(false, false);

        double baseRms = 0.0;
        auto alwaysOne = [](std::int64_t) { return 1.0; };
        const auto rms = computeMonoRms(capT.left, baseRms, alwaysOne);
        offsetCont =
            analyzeSingleChannelContinuity(capT.left, rms, baseRms, 2, beatsToSamples(playBeats) - 240, alwaysOne);
        offsetReferenceRms = baseRms;
        offsetOk = !offsetHealth.isInvalid() && offsetTiming.missedBeats == 0 &&
                   referenceLevelOk(baseRms, kHostedToneRms) &&
                   offsetTiming.maxVariableMs <= StretchCriteria::maxVariableMisalignmentMs &&
                   offsetTiming.worstAbsMs <= StretchCriteria::maxVariableMisalignmentMs &&
                   offsetCont.maxGapMs <= StretchCriteria::maxGapMs && offsetCont.clickCount == 0;
        passed = passed && offsetOk;
    }

    // Extra scenario 2: 44.1 kHz source stretched at 44.1 kHz and played in our 48 kHz Tracktion project.
    const auto rep44k = runAlignmentAndGlitch("prerendered", "proxy", 256, "", nullptr, kProjectBpm, 44100.0);
    passed = passed && rep44k.verdict.passed;

    // Extra scenario 3: Fractional project BPM (127.3 BPM) with non-integer 16-beat sample length (361979.58 samples).
    constexpr double kFracBpm = 127.3;
    const double exact16BeatSamples = beatsToSeconds(kSourceBeats, kFracBpm) * kSampleRate;
    const auto repFrac = runAlignmentAndGlitch("prerendered", "proxy", 256, "", nullptr, kFracBpm, kSampleRate);
    passed = passed && repFrac.verdict.passed;

    // Extra scenario 4: Independent stereo channels (L = 400 Hz + 2 kHz even beats, R = 640 Hz + 4 kHz odd beats).
    double stereoIsoLtoRDb = 0.0;
    double stereoIsoRtoLDb = 0.0;
    double stereoFreqL = 0.0;
    double stereoFreqR = 0.0;
    TimingSummary stereoTimingL;
    TimingSummary stereoTimingR;
    int stereoLeakClicksInL = 0;
    int stereoLeakClicksInR = 0;
    bool stereoOk = false;
    {
        const int srcLen = static_cast<int>(beatsToSamples(kSourceBeats, kClipABpm));
        juce::AudioBuffer<float> stereoTone(2, srcLen);
        for (int i = 0; i < srcLen; ++i)
        {
            stereoTone.setSample(
                0, i, static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * kFreqToneA * i / kSampleRate)));
            stereoTone.setSample(
                1, i, static_cast<float>(0.25 * std::sin(2.0 * std::numbers::pi * kFreqToneB * i / kSampleRate)));
        }
        const auto outTone = stretchLoop(stereoTone, static_cast<int>(beatsToSamples(kSourceBeats)));
        const std::vector<float> oL(outTone.getReadPointer(0), outTone.getReadPointer(0) + outTone.getNumSamples());
        const std::vector<float> oR(outTone.getReadPointer(1), outTone.getReadPointer(1) + outTone.getNumSamples());

        stereoFreqL = measureToneFrequencyHz(oL, kSampleRate, kSampleRate, kFreqToneA);
        stereoFreqR = measureToneFrequencyHz(oR, kSampleRate, kSampleRate, kFreqToneB);
        const double magLA = measureToneMagnitudeAt(oL, kSampleRate, kSampleRate, kFreqToneA);
        const double magLB = measureToneMagnitudeAt(oL, kSampleRate, kSampleRate, kFreqToneB);
        const double magRB = measureToneMagnitudeAt(oR, kSampleRate, kSampleRate, kFreqToneB);
        const double magRA = measureToneMagnitudeAt(oR, kSampleRate, kSampleRate, kFreqToneA);
        stereoIsoRtoLDb = 20.0 * std::log10(std::max(1e-9, magLA) / std::max(1e-9, magLB));
        stereoIsoLtoRDb = 20.0 * std::log10(std::max(1e-9, magRB) / std::max(1e-9, magRA));

        // Independent beat patterns: even beats on L (2 kHz), odd beats on R (4 kHz).
        juce::AudioBuffer<float> stereoClick(2, srcLen);
        stereoClick.clear();
        const int burstLen = static_cast<int>(0.012 * kSampleRate);
        const int rampLen = static_cast<int>(0.0005 * kSampleRate);
        for (int b = 0; b < kSourceBeats; ++b)
        {
            const int ch = (b % 2 == 0) ? 0 : 1;
            const double freq = (ch == 0) ? kFreqClickA : kFreqClickB;
            const int start = static_cast<int>(beatsToSamples(b, kClipABpm));
            for (int j = 0; j < burstLen && start + j < srcLen; ++j)
            {
                const double t = static_cast<double>(j) / kSampleRate;
                const double env =
                    (j < rampLen) ? (static_cast<double>(j) / rampLen) : std::exp(-(t - 0.0005) / 0.0025);
                stereoClick.addSample(ch, start + j,
                                      static_cast<float>(0.45 * env * std::sin(2.0 * std::numbers::pi * freq * t)));
            }
        }
        const auto outClick = stretchLoop(stereoClick, static_cast<int>(beatsToSamples(kSourceBeats)));
        const std::vector<float> cL(outClick.getReadPointer(0), outClick.getReadPointer(0) + outClick.getNumSamples());
        const std::vector<float> cR(outClick.getReadPointer(1), outClick.getReadPointer(1) + outClick.getNumSamples());
        const auto eL = computeNarrowbandEnvelope(cL, kFreqClickA);
        const auto eR = computeNarrowbandEnvelope(cR, kFreqClickB);
        const auto eLWrong = computeNarrowbandEnvelope(cL, kFreqClickB);
        const auto eRWrong = computeNarrowbandEnvelope(cR, kFreqClickA);

        std::vector<BeatMeasurement> bmL, bmR;
        for (int b = 0; b < kSourceBeats; ++b)
        {
            double pk = 0.0;
            if (b % 2 == 0)
            {
                const auto [ok, err] = detectBeatOnset(eL, beatsToSamples(b), offsetA, 0.035, pk);
                bmL.push_back({b, "even", 'A', ok, err, pk});
                const auto [leak, _] = detectBeatOnset(eRWrong, beatsToSamples(b), offsetA, 0.035, pk);
                if (leak)
                    ++stereoLeakClicksInR;
            }
            else
            {
                const auto [ok, err] = detectBeatOnset(eR, beatsToSamples(b), offsetB, 0.035, pk);
                bmR.push_back({b, "odd", 'B', ok, err, pk});
                const auto [leak, _] = detectBeatOnset(eLWrong, beatsToSamples(b), offsetB, 0.035, pk);
                if (leak)
                    ++stereoLeakClicksInL;
            }
        }
        stereoTimingL = summarizeErrors(bmL);
        stereoTimingR = summarizeErrors(bmR);
        stereoOk = std::abs(stereoFreqL - kFreqToneA) <= StretchCriteria::maxPitchErrorHz &&
                   std::abs(stereoFreqR - kFreqToneB) <= StretchCriteria::maxPitchErrorHz && stereoIsoRtoLDb >= 40.0 &&
                   stereoIsoLtoRDb >= 40.0 && stereoTimingL.missedBeats == 0 && stereoTimingR.missedBeats == 0 &&
                   stereoTimingL.worstAbsMs <= StretchCriteria::maxVariableMisalignmentMs &&
                   stereoTimingR.worstAbsMs <= StretchCriteria::maxVariableMisalignmentMs && stereoLeakClicksInL == 0 &&
                   stereoLeakClicksInR == 0;
        passed = passed && stereoOk;
    }

    tmpDir.deleteRecursively();

    std::cout << "],\"memory\":{\"max_song_offline_buffers_mb\":" << maxSongOfflineBuffersMb
              << ",\"max_song_loop_3x_buffers_mb\":" << maxSongLoop3xBuffersMb
              << ",\"process_peak_working_set_mb\":" << peakWorkingSetMb
              << "},\"extra_scenarios\":{\"nonzero_offset\":{\"offset_beats\":8,\"play_beats\":16,\"timing\":";
    writeTimingJson(std::cout, offsetTiming);
    std::cout << ",\"continuity\":";
    writeContinuityJson(std::cout, offsetCont);
    std::cout << ",\"reference_rms\":" << offsetReferenceRms << ",\"passed\":" << (offsetOk ? "true" : "false")
              << "},\"source_44100hz\":";
    writeAlignmentJson(std::cout, rep44k);
    // Strip trailing newline conceptually by emitting cleanly as JSON object property
    std::cout << ",\"fractional_bpm\":{\"project_bpm\":" << kFracBpm << ",\"exact_16beat_samples\":" << std::fixed
              << std::setprecision(2) << exact16BeatSamples << std::defaultfloat << std::setprecision(6)
              << ",\"rounded_16beat_samples\":" << static_cast<std::int64_t>(std::llround(exact16BeatSamples))
              << ",\"report\":";
    writeAlignmentJson(std::cout, repFrac);
    std::cout << "},\"stereo_independence\":{\"freq_l_hz\":" << stereoFreqL << ",\"freq_r_hz\":" << stereoFreqR
              << ",\"iso_r_to_l_db\":" << stereoIsoRtoLDb << ",\"iso_l_to_r_db\":" << stereoIsoLtoRDb
              << ",\"leak_clicks_in_l\":" << stereoLeakClicksInL << ",\"leak_clicks_in_r\":" << stereoLeakClicksInR
              << ",\"timing_l\":";
    writeTimingJson(std::cout, stereoTimingL);
    std::cout << ",\"timing_r\":";
    writeTimingJson(std::cout, stereoTimingR);
    std::cout << ",\"passed\":" << (stereoOk ? "true" : "false") << "}},\"passed\":" << (passed ? "true" : "false")
              << "}\n";

    return (passed || allowFail) ? 0 : 1;
}

int runSelfTest(const ControlReport &controls)
{
    auto val = runRulerValidation();
    runCaptureInvalidityControls(val);
    // Deterministic unstretched control check through Tracktion's hosted block-by-block interface.
    // Retries only when capture infrastructure invalidates the measurement (lost read or CPU mute).
    const auto ctrl = runMeasurementWithInvalidRetry(kMaxInvalidMeasurementAttempts,
                                                     [&] { return runAlignmentAndGlitch("control", "realtime", 256); });

    // Explicit click ceiling for the hosted unstretched control itself (0 on play_start/clip_loop/splice;
    // up to 2 on loop_wrap and 3 on seek where playback jumps discontinuously).
    const ControlClickBaseline hostedControlCeiling{
        {0, 0, 0, 2, 3, 2},
        {0, 0, 0, 2, 3, 2},
        {0, 0, 0, 2, 3, 2},
    };
    const auto ctrlVerdict = evaluateAlignmentCriteria(ctrl, hostedControlCeiling);
    const bool controlCenterOk = std::abs(ctrl.allBeats.medianMs) <= 1.0;
    const bool passed = controls.allRequiredPassed() && val.allPassed() && ctrlVerdict.passed && controlCenterOk;

    auto b = [](bool x) { return x ? "true" : "false"; };
    std::cout << std::setprecision(6);
    std::cout << "{\"selftest\":true,\"v36_patches\":" << b(DEEJAI_TRACKTION_V36_PATCHES != 0)
              << ",\"observer_controls\":";
    controls.writeJson(std::cout);
    std::cout << ",\"positive_control\":{\"clean_timing_ok\":" << b(val.cleanTimingOk)
              << ",\"delay_detection_ok\":" << b(val.delayDetectionOk)
              << ",\"measured_delay_ms\":" << val.measuredDelayMs
              << ",\"measured_delay_var_ms\":" << val.measuredDelayVarMs
              << ",\"drift_detection_ok\":" << b(val.driftDetectionOk)
              << ",\"measured_drift_var_ms\":" << val.measuredDriftVarMs
              << ",\"gap_detection_ok\":" << b(val.gapDetectionOk) << ",\"measured_gap_ms\":" << val.measuredGapMs
              << ",\"click_detection_ok\":" << b(val.clickDetectionOk) << ",\"measured_clicks\":" << val.measuredClicks
              << "},\"negative_controls\":{\"a_missing_b_overlap_rejected\":" << b(val.negMissingBOverlapRejected)
              << ",\"a_missed_b_beats\":" << val.negMissingBMissedBeats
              << ",\"a_missed_sim_pairs\":" << val.negMissingBMissedPairs
              << ",\"b_50ms_gap_b_overlap_rejected\":" << b(val.neg50msGapBOverlapRejected)
              << ",\"b_measured_gap_ms\":" << val.neg50msGapBMeasuredMs
              << ",\"c_click_in_region_rejected\":" << b(val.negClickInRegionRejected)
              << ",\"c_measured_clicks\":" << val.negClickMeasuredCount
              << ",\"d_play_start_gap_rejected\":" << b(val.negPlayStartGapRejected)
              << ",\"d_play_start_gap_ms\":" << val.negPlayStartGapMeasuredMs
              << ",\"d_seek_gap_rejected\":" << b(val.negSeekGapRejected)
              << ",\"d_seek_gap_ms\":" << val.negSeekGapMeasuredMs
              << ",\"e_region_border_gaps_rejected\":" << b(val.negRegionBorderGapsRejected)
              << ",\"e_region_border_gap_ms\":" << val.negRegionBorderGapMeasuredMs
              << ",\"f_mostly_silent_rejected\":" << b(val.negMostlySilentRejected)
              << ",\"f_reference_rms\":" << val.negMostlySilentReferenceRms
              << ",\"g_click_over_noisy_control_rejected\":" << b(val.negClickOverNoisyControlRejected)
              << ",\"h_planted_cache_miss_invalid\":" << b(val.negPlantedCacheMissInvalid)
              << ",\"h_cache_miss_blocks\":" << val.negPlantedCacheMissBlocks
              << ",\"h_attempts\":" << val.negPlantedCacheMissAttempts
              << ",\"i_planted_cpu_mute_invalid\":" << b(val.negPlantedCpuMuteInvalid)
              << ",\"i_cpu_muted_blocks\":" << val.negPlantedCpuMuteBlocks
              << ",\"i_attempts\":" << val.negPlantedCpuMuteAttempts
              << ",\"j_silence_no_miss_rejected_without_retry\":" << b(val.negSilenceNoMissRejectedWithoutRetry)
              << ",\"j_calls\":" << val.negSilenceNoMissCalls
              << ",\"stretch_loop_guards_ok\":" << b(val.stretchLoopGuardsOk)
              << ",\"all_passed\":" << b(val.allPassed()) << "},\"tracktion_control\":{\"timing\":";
    writeTimingJson(std::cout, ctrl.allBeats);
    std::cout << ",\"simultaneous_skew\":";
    writeSkewJson(std::cout, ctrl.skewAll);
    std::cout << ",\"channel_isolation\":{\"max_crosstalk_a_to_b\":" << ctrl.maxCrosstalkAtoB
              << ",\"max_crosstalk_b_to_a\":" << ctrl.maxCrosstalkBtoA << "},\"continuity\":{\"track_a\":";
    writeChannelContinuityJson(std::cout, ctrl.contA);
    std::cout << ",\"track_b\":";
    writeChannelContinuityJson(std::cout, ctrl.contB);
    std::cout << ",\"mix\":";
    writeChannelContinuityJson(std::cout, ctrl.contMix);
    std::cout << "},\"measured_freq_a\":" << ctrl.measuredFreqA << ",\"measured_freq_b\":" << ctrl.measuredFreqB
              << ",\"capture_health\":";
    writeCaptureHealthJson(std::cout, ctrl.captureHealth, ctrl.measurementAttempts, ctrl.invalidAttempts);
    std::cout << ",\"verdict\":";
    writeVerdictJson(std::cout, ctrlVerdict);
    std::cout << "},\"passed\":" << b(passed) << "}\n";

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
    double projectBpm = kProjectBpm;
    bool separateFiles = false;
    bool allowFail = false;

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
        else if (arg == "--project-bpm")
            projectBpm = std::atof(nextStr().c_str());
        else if (arg == "--separate-files")
            separateFiles = true;
        else if (arg == "--allow-fail")
            allowFail = true;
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
            const auto rep = runMeasurementWithInvalidRetry(kMaxInvalidMeasurementAttempts, [&] {
                return runAlignmentAndGlitch(engine, mode, blockSize, exportDir, nullptr, projectBpm);
            });
            writeAlignmentJson(std::cout, rep);
            return (rep.verdict.passed || allowFail) ? 0 : 1;
        }

        if (command == "--measure-prerender")
            return runPrerender(allowFail);

        if (command == "--measure-realtime")
            return runRealtimeLoad(engine, mode, blockSize, tracks, seconds, separateFiles, controls);

        if (command == "--export-wavs")
        {
            const std::string dir = exportDir.empty() ? (argc > 2 ? argv[2] : "out/stretch_wavs") : exportDir;
            const auto ctrlBase = measureControlClickBaseline(blockSize);
            for (const auto &[eng, md] :
                 std::array<std::pair<std::string, std::string>, 6>{{{"control", "realtime"},
                                                                     {"prerendered", "proxy"},
                                                                     {"soundtouch", "proxy"},
                                                                     {"soundtouch", "realtime"},
                                                                     {"signalsmith", "proxy"},
                                                                     {"signalsmith", "realtime"}}})
            {
                runAlignmentAndGlitch(eng, md, blockSize, dir, &ctrlBase);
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

    std::cerr << "Usage: stretch_probe [--selftest | --measure-alignment [--allow-fail] | --measure-prerender "
                 "[--allow-fail] | --measure-realtime | --export-wavs <dir>]\n";
    return 2;
}
