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
    options.maxContinuousSilenceMs = 500.0;
    return options;
}

void checkResourceSnapshot(const juce::var &snapshot)
{
    REQUIRE(snapshot.isObject());
    for (const auto *field : {"memory_bytes", "handles", "threads"})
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
}

TEST_CASE("Continuous silence below -60 dBFS fails the soak result")
{
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    options.failOnDeadline = false;
    // 120 blocks of 256 samples at 48 kHz is 640 ms, above the 500 ms limit.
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
}

TEST_CASE("Injected block delay over the deadline is counted in the summary")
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
