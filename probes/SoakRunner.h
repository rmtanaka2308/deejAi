#pragma once
// Runs the soak check for issue #32 (RNF-01, RNF-02, RNF-13) and writes a JSON summary.
#include "BlockMeter.h"
#include "Observe.h"
#include <cstdint>
#include <iosfwd>
#include <string>
#include <vector>

struct SoakFault
{
    enum class Kind
    {
        none,
        silence,
        blockDelay,
        allocation, // one new and one delete on the audio thread
        nonFinite,
        peakExceeded,
        errorNotice // queues an unreadable file on the message thread
    };

    Kind kind = Kind::none;
    std::uint64_t afterBlocks = 10;
    std::uint64_t durationBlocks = 0; // used by silence
    double delayMs = 50.0;            // used by blockDelay
    bool silenceDuringTransition = false;
};

struct SoakOptions
{
    int sampleRate = 48000;
    int blockSize = 256;
    // Full exit run for phase 1 is 2 hours (7,200 s).
    double durationSeconds = 7200.0;
    // Beats of each synthetic song at 120 BPM, from 16 to 960. 448 is about 3 min 44 s, like a real song, so 2 hours
    // play about 34 of them.
    int songBeats = 448;
    double silenceThresholdDb = -60.0;
    double maxContinuousSilenceMs = 20.0;
    // Interval between periodic resource snapshots on the message thread (<= 0 disables periodic sampling).
    double resourceSampleIntervalSeconds = 60.0;
    // End of queue is the only place where continuous silence is allowed.
    bool endOfQueue = false;
    // True for real exit runs; CI tests that do not inject delay set false to avoid shared-VM scheduling flakes.
    bool failOnDeadline = true;
    bool withAudioPriority = true;
    bool (*cancelled)() = nullptr;
    std::ostream *progress = nullptr;
    SoakFault fault;
};

struct ResourceSnapshot
{
    std::uint64_t memoryBytes = 0;
    std::uint64_t privateBytes = 0;
    std::uint64_t handles = 0;
    std::uint64_t threads = 0;
};

struct ResourceSample
{
    double elapsedSeconds = 0.0;
    ResourceSnapshot snapshot;
};

struct SoakLocation
{
    std::int64_t block = -1;
    std::string song;
    std::string transitionTo;
    double elapsedSeconds = 0;
};

struct SoakResult
{
    bool completed = false;
    bool passed = false;
    bool interrupted = false;
    bool memoryGrowing = false;
    bool memoryChecked = false;
    SoakLocation firstSilence, firstNonFinite, firstPeak;
    double durationSeconds = 0.0;
    double periodMs = 0.0;
    double worstBlockMs = 0.0;
    std::uint64_t blocksOverDeadline = 0;
    std::uint64_t missedPeriods = 0;
    bool silenceDetected = false;
    double longestSilenceMs = 0.0;
    std::int64_t nonFiniteBlock = -1;
    std::int64_t peakExceededBlock = -1;
    std::uint64_t songsStarted = 0;
    std::uint64_t transitionsPlayed = 0;
    std::int64_t firstTransitionBlock = -1;
    std::vector<std::string> errorNotices;
    ResourceSnapshot initialResources;
    ResourceSnapshot finalResources;
    std::vector<ResourceSample> resourceSamples;
    BlockSummary summary;
    // Measured around the audio callback without using getXRunCount().
    Counts audioCounts;
};

// Message thread, with JUCE running.
SoakResult runSoak(const SoakOptions &options);

// Checks a recorded trace so the same verdict can be tested without a two-hour wait.
void checkSoakMemory(SoakResult &);

// Writes one JSON object describing the run and its pass/fail verdict.
void writeSoakJson(std::ostream &out, const SoakOptions &options, const SoakResult &result);

// --seconds <n> [--block-size <n>] [--sample-rate <n>] [--silence-db <db>] [--max-silence-ms <ms>]
// [--song-beats <n>] [--end-of-queue] [--ignore-deadline] [--inject-silence <ms>] [--inject-delay <ms>]
// 0: passed. 1: completed but failed criteria. 2: bad arguments. 3: run did not complete.
int runSoakCommand(const std::vector<std::string> &arguments, std::ostream &out, bool (*cancelled)() = nullptr);
