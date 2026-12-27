// Acceptance tests for deejai_soak (issue #32, PR 2: RNF-01, RNF-02, RNF-13).
#include "SoakRunner.h"
#include <catch2/catch_approx.hpp>
#include <catch2/catch_test_macros.hpp>
#include <juce_core/juce_core.h>
#include <juce_events/juce_events.h>
#include <sstream>
#include <string>

namespace
{
constexpr double shortSeconds = 2.5;
constexpr double delayMs = 50.0;
// Sleeps may end slightly early on a busy scheduler.
constexpr double seenDelayMs = 40.0;

SoakOptions shortOptions()
{
    SoakOptions options;
    options.sampleRate = 48000;
    options.blockSize = 256;
    options.durationSeconds = shortSeconds;
    options.songBeats = 16; // about 8 s, so the tests stay fast
    options.silenceThresholdDb = -60.0;
    options.maxContinuousSilenceMs = 20.0;
    return options;
}

void checkResourceSnapshot(const juce::var &snapshot)
{
    REQUIRE(snapshot.isObject());
    for (const auto *field : {"memory_bytes", "private_bytes", "handles", "threads"})
    {
        CAPTURE(field);
        REQUIRE(snapshot.hasProperty(field));
        CHECK(static_cast<juce::int64>(snapshot[field]) > 0);
    }
}
} // namespace

TEST_CASE("Short soak run writes a JSON summary with the required fields")
{
    // The real run uses songs as long as real ones, of 3 minutes or more.
    CHECK(SoakOptions{}.songBeats >= 360);
    CHECK(SoakOptions{}.maxContinuousSilenceMs == Catch::Approx(20.0));
    CHECK(SoakOptions{}.resourceSampleIntervalSeconds == Catch::Approx(60.0));

    juce::ScopedJuceInitialiser_GUI init;
    std::ostringstream out;
    // Ignore isolated deadline spikes on shared CI VMs; Test 3 exercises failOnDeadline = true explicitly.
    // Run long enough at 120 BPM for the bar-aligned transition triggered by Room::next(Transition) to begin.
    const int exitCode = runSoakCommand({"--seconds", "5.0", "--song-beats", "16", "--ignore-deadline"}, out);
    INFO(out.str());
    REQUIRE(exitCode == 0);

    const auto json = juce::JSON::parse(juce::String(out.str()));
    REQUIRE(json.isObject());
    CHECK(static_cast<bool>(json["completed"]));
    CHECK(static_cast<bool>(json["passed"]));
    CHECK(static_cast<double>(json["duration_seconds"]) >= 1.5);
    CHECK(static_cast<double>(json["period_ms"]) > 0.0);
    CHECK(json.hasProperty("worst_block_ms"));
    CHECK(static_cast<double>(json["worst_block_ms"]) >= 0.0);
    CHECK(json.hasProperty("blocks_over_deadline"));
    CHECK(static_cast<juce::int64>(json["blocks_over_deadline"]) >= 0);
    CHECK(json["silence_detected"].isBool());
    CHECK_FALSE(static_cast<bool>(json["silence_detected"]));
    CHECK(json.hasProperty("longest_silence_ms"));
    CHECK(static_cast<double>(json["silence_threshold_db"]) == Catch::Approx(-60.0));
    CHECK(static_cast<double>(json["max_continuous_silence_ms"]) == Catch::Approx(20.0));
    CHECK(static_cast<juce::int64>(json["non_finite_block"]) == -1);
    CHECK(static_cast<juce::int64>(json["peak_exceeded_block"]) == -1);
    REQUIRE(json["error_notices"].isArray());
    CHECK(json["error_notices"].getArray()->isEmpty());
    CHECK(static_cast<juce::int64>(json["songs_started"]) >= 1);
    CHECK(static_cast<juce::int64>(json["transitions_played"]) >= 1);

    // getXRunCount() returns -1 when only output is open, so the summary must not rely on it.
    CHECK_FALSE(json.hasProperty("xruns"));
    CHECK_FALSE(json.hasProperty("xrun_count"));
    CHECK(out.str().find("getXRunCount") == std::string::npos);

    const auto resources = json["resources"];
    REQUIRE(resources.isObject());
    checkResourceSnapshot(resources["initial"]);
    checkResourceSnapshot(resources["final"]);
    REQUIRE(resources["samples"].isArray());
}

TEST_CASE("A 30 ms gap during the first transition is located in the report", "[longRun]")
{
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    options.failOnDeadline = false;
    options.durationSeconds = 6.0;
    // Six 5 ms blocks at 48 kHz. Arm on the actual transition rather than guessing the chosen bar.
    options.blockSize = 240;
    options.fault = {SoakFault::Kind::silence, 10, 6};
    options.fault.silenceDuringTransition = true;
    const auto result = runSoak(options);
    REQUIRE(result.completed);
    REQUIRE(result.transitionsPlayed >= 1);
    CHECK_FALSE(result.passed);
    CHECK(result.longestSilenceMs >= 30.0);
    std::ostringstream out;
    writeSoakJson(out, options, result);
    const auto failure = juce::JSON::parse(juce::String(out.str()))["first_silence"];
    REQUIRE(failure.isObject());
    REQUIRE(result.firstTransitionBlock >= 0);
    const auto injected = result.firstTransitionBlock + 10;
    CHECK(static_cast<juce::int64>(failure["block"]) == injected);
    CHECK(static_cast<double>(failure["seconds"]) == Catch::Approx(injected * 0.005));
    CHECK(failure["song"].toString() == "soak-song-1");
    CHECK(failure["transition_to"].toString() == "soak-song-2");
}

TEST_CASE("A growing private memory fails the soak but warm-up and temporary peaks do not", "[longRun]")
{
    constexpr std::uint64_t mib = 1024 * 1024;
    SoakResult result;
    result.durationSeconds = 7200;
    result.completed = result.passed = true;
    // The first 15 s grew by about 9 MiB. Also allow a temporary reader cache, even near the end.
    for (std::uint64_t minute = 1; minute <= 120; ++minute)
    {
        const auto privateMib = minute == 1 ? 100 : minute == 119 ? 180 : 109;
        result.resourceSamples.push_back({60.0 * minute, {109 * mib, privateMib * mib}});
    }
    SECTION("stable after startup")
    {
        checkSoakMemory(result);
        CHECK(result.passed);
        CHECK(result.memoryChecked);
        CHECK_FALSE(result.memoryGrowing);
    }
    SECTION("a sustained 1 MiB per minute is not a startup cost")
    {
        for (std::size_t i = 0; i < result.resourceSamples.size(); ++i)
            result.resourceSamples[i].snapshot.privateBytes += i * mib;
        checkSoakMemory(result);
        CHECK_FALSE(result.passed);
        CHECK(result.memoryGrowing);
        std::ostringstream out;
        writeSoakJson(out, shortOptions(), result);
        const auto json = juce::JSON::parse(juce::String(out.str()));
        CHECK(static_cast<bool>(json["resources"]["growing"]));
    }
    SECTION("resident memory growing 22 MiB per minute with private memory flat passes")
    {
        for (std::size_t i = 0; i < result.resourceSamples.size(); ++i)
            result.resourceSamples[i].snapshot.memoryBytes += i * 22 * mib;
        checkSoakMemory(result);
        CHECK(result.passed);
        CHECK(result.memoryChecked);
        CHECK_FALSE(result.memoryGrowing);
    }
    SECTION("missing private memory fails the check")
    {
        for (auto &sample : result.resourceSamples)
            sample.snapshot.privateBytes = 0;
        checkSoakMemory(result);
        CHECK_FALSE(result.passed);
        CHECK_FALSE(result.memoryChecked);
        CHECK_FALSE(result.memoryGrowing);
    }
}

TEST_CASE("Continuous silence below -60 dBFS fails the soak result")
{
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    options.failOnDeadline = false;
    // 120 blocks of 256 samples at 48 kHz is 640 ms, above the 20 ms limit.
    options.fault = {SoakFault::Kind::silence, 10, 120, 0.0};

    SECTION("silence outside the end of the queue is detected and fails")
    {
        options.endOfQueue = false;
        const auto result = runSoak(options);
        REQUIRE(result.completed);
        CHECK(result.silenceDetected);
        CHECK(result.longestSilenceMs >= options.maxContinuousSilenceMs);
        CHECK_FALSE(result.passed);

        std::ostringstream out;
        writeSoakJson(out, options, result);
        INFO(out.str());
        const auto json = juce::JSON::parse(juce::String(out.str()));
        REQUIRE(json.isObject());
        CHECK(static_cast<bool>(json["silence_detected"]));
        CHECK_FALSE(static_cast<bool>(json["passed"]));
    }

    SECTION("silence at the end of the queue is allowed")
    {
        options.endOfQueue = true;
        const auto result = runSoak(options);
        REQUIRE(result.completed);
        CHECK(result.passed);
    }

    SECTION("a 21 ms silence gap exceeds the 20 ms default threshold")
    {
        // 4 blocks of 256 samples at 48 kHz is ~21.33 ms, just above the 20 ms default limit.
        options.fault = {SoakFault::Kind::silence, 10, 4, 0.0};
        options.endOfQueue = false;
        const auto result = runSoak(options);
        REQUIRE(result.completed);
        CHECK(result.silenceDetected);
        CHECK(result.longestSilenceMs >= 20.0);
        CHECK_FALSE(result.passed);
    }
}

TEST_CASE("Non-finite samples, peaks above 1.05, and error notices fail the soak result")
{
    juce::ScopedJuceInitialiser_GUI init;

    SECTION("non-finite sample is detected on the audio thread and serialized")
    {
        auto options = shortOptions();
        options.failOnDeadline = false;
        options.fault = {SoakFault::Kind::nonFinite, 10, 0, 0.0};
        const auto result = runSoak(options);
        REQUIRE(result.completed);
        CHECK(result.nonFiniteBlock >= 10);
        CHECK_FALSE(result.passed);

        std::ostringstream out;
        writeSoakJson(out, options, result);
        const auto json = juce::JSON::parse(juce::String(out.str()));
        REQUIRE(json.isObject());
        CHECK(static_cast<juce::int64>(json["non_finite_block"]) == result.nonFiniteBlock);
        CHECK(json["first_non_finite"]["song"].toString() == "soak-song-1");
        CHECK(static_cast<double>(json["first_non_finite"]["seconds"]) == Catch::Approx(10 * 256.0 / 48000));
        CHECK_FALSE(json["first_non_finite"].hasProperty("transition_to"));
        CHECK(static_cast<juce::int64>(json["first_non_finite"]["block"]) == result.nonFiniteBlock);
        CHECK_FALSE(static_cast<bool>(json["passed"]));
    }

    SECTION("peak above 1.05 is detected on the audio thread and serialized")
    {
        auto options = shortOptions();
        options.failOnDeadline = false;
        options.fault = {SoakFault::Kind::peakExceeded, 10, 0, 0.0};
        const auto result = runSoak(options);
        REQUIRE(result.completed);
        CHECK(result.peakExceededBlock >= 10);
        CHECK_FALSE(result.passed);

        std::ostringstream out;
        writeSoakJson(out, options, result);
        const auto json = juce::JSON::parse(juce::String(out.str()));
        REQUIRE(json.isObject());
        CHECK(static_cast<juce::int64>(json["peak_exceeded_block"]) == result.peakExceededBlock);
        CHECK(json["first_peak"]["song"].toString() == "soak-song-1");
        CHECK(static_cast<double>(json["first_peak"]["seconds"]) == Catch::Approx(10 * 256.0 / 48000));
        CHECK_FALSE(json["first_peak"].hasProperty("transition_to"));
        CHECK(static_cast<juce::int64>(json["first_peak"]["block"]) == result.peakExceededBlock);
        CHECK_FALSE(static_cast<bool>(json["passed"]));
    }

    SECTION("error notices are serialized in JSON")
    {
        SoakOptions options = shortOptions();
        SoakResult result;
        result.completed = true;
        result.errorNotices = {"import failed"};
        std::ostringstream out;
        writeSoakJson(out, options, result);
        const auto json = juce::JSON::parse(juce::String(out.str()));
        REQUIRE(json.isObject());
        REQUIRE(json["error_notices"].isArray());
        REQUIRE(json["error_notices"].getArray()->size() == 1);
        CHECK(json["error_notices"].getArray()->getReference(0).toString() == "import failed");
    }

    SECTION("error notice from Room fails the soak result and is serialized")
    {
        auto options = shortOptions();
        options.failOnDeadline = false;
        options.fault.kind = SoakFault::Kind::errorNotice;
        const auto result = runSoak(options);
        REQUIRE(result.completed);
        CHECK_FALSE(result.silenceDetected);
        CHECK(result.nonFiniteBlock == -1);
        CHECK(result.peakExceededBlock == -1);
        CHECK(result.audioCounts.totalAllocations() == 0);
        CHECK(result.audioCounts.frees == 0);
        REQUIRE_FALSE(result.errorNotices.empty());
        CHECK(result.errorNotices.front().find("soak-broken.mp3") != std::string::npos);
        CHECK_FALSE(result.passed);

        std::ostringstream out;
        writeSoakJson(out, options, result);
        INFO(out.str());
        const auto json = juce::JSON::parse(juce::String(out.str()));
        REQUIRE(json.isObject());
        CHECK_FALSE(static_cast<bool>(json["passed"]));
        REQUIRE(json["error_notices"].isArray());
        REQUIRE(json["error_notices"].getArray()->size() == static_cast<int>(result.errorNotices.size()));
        CHECK(json["error_notices"].getArray()->getReference(0).toString() ==
              juce::String::fromUTF8(result.errorNotices.front().c_str()));
    }
}

TEST_CASE("Periodic resource samples are collected and serialized")
{
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    options.failOnDeadline = false;
    options.resourceSampleIntervalSeconds = 0.25;
    options.durationSeconds = 2.0;

    const auto result = runSoak(options);
    REQUIRE(result.completed);
    CHECK(result.resourceSamples.size() >= 2);

    std::ostringstream out;
    writeSoakJson(out, options, result);
    INFO(out.str());
    const auto json = juce::JSON::parse(juce::String(out.str()));
    REQUIRE(json.isObject());
    const auto resources = json["resources"];
    REQUIRE(resources.isObject());
    const auto samples = resources["samples"];
    REQUIRE(samples.isArray());
    REQUIRE(samples.getArray()->size() == static_cast<int>(result.resourceSamples.size()));
    double previousElapsed = 0.0;
    for (const auto &entry : *samples.getArray())
    {
        checkResourceSnapshot(entry);
        CHECK(entry.hasProperty("elapsed_seconds"));
        const double elapsed = static_cast<double>(entry["elapsed_seconds"]);
        CHECK(elapsed > previousElapsed);
        previousElapsed = elapsed;
    }
}

TEST_CASE("An interruption during the last message pump cannot approve the run", "[soakTiming]")
{
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    options.failOnDeadline = false;
    options.durationSeconds = options.resourceSampleIntervalSeconds = 0.2;
    // The final resource sample is reported after the last loop entry, exactly when a stop can be missed.
    static std::ostringstream progress;
    progress.str("");
    options.progress = &progress;
    options.cancelled = [] { return progress.str().find(" min, ") != std::string::npos; };
    const auto result = runSoak(options);
    REQUIRE_FALSE(result.resourceSamples.empty());
    CHECK(result.interrupted);
    CHECK_FALSE(result.completed);
    CHECK_FALSE(result.passed);
}

TEST_CASE("Injected block delay over the deadline is counted in the summary", "[soakTiming]")
{
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    // Default for deejai_soak is failOnDeadline = true.
    REQUIRE(options.failOnDeadline);
    options.fault = {SoakFault::Kind::blockDelay, 10, 0, delayMs};

    const auto result = runSoak(options);
    REQUIRE(result.completed);
    CHECK(result.blocksOverDeadline >= 1);
    CHECK(result.worstBlockMs >= seenDelayMs);
    CHECK_FALSE(result.passed);

    std::ostringstream out;
    writeSoakJson(out, options, result);
    INFO(out.str());
    const auto json = juce::JSON::parse(juce::String(out.str()));
    REQUIRE(json.isObject());
    CHECK(static_cast<juce::int64>(json["blocks_over_deadline"]) >= 1);
    CHECK(static_cast<juce::int64>(json["missed_periods"]) >= 1);
    CHECK(static_cast<double>(json["worst_block_ms"]) >= seenDelayMs);
    CHECK_FALSE(static_cast<bool>(json["passed"]));
}

TEST_CASE("Soak audio thread never allocates or frees")
{
    REQUIRE(runControls().allRequiredPassed());
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    options.failOnDeadline = false;

    SECTION("a healthy run has zero allocations and frees")
    {
        const auto result = runSoak(options);
        REQUIRE(result.completed);
        CHECK(result.summary.blocks > 0);
        // Tracktion's internal locks are the documented exception in AGENTS.md rule 1 (ADR 0003),
        // matching audio/PlaybackTests.cpp and probes/BlockProbeTests.cpp; allocations and frees must be zero.
        CAPTURE(result.audioCounts.totalLocks(), result.audioCounts.waits);
        CHECK(result.audioCounts.totalAllocations() == 0);
        CHECK(result.audioCounts.frees == 0);
    }

    SECTION("an allocation on the audio thread is detected")
    {
        options.fault = {SoakFault::Kind::allocation, 10, 0, 0.0};
        const auto result = runSoak(options);
        REQUIRE(result.completed);
        CHECK(result.audioCounts.totalAllocations() >= 1);
        CHECK_FALSE(result.passed);
    }
}
