// Acceptance tests of the block meter (#167). They cause each problem on purpose and check who gets the blame.
// Times are only lower bounds and runs are counted in blocks, so a busy machine does not change the result.
#include "BlockProbe.h"
#include "PacedDevice.h"
#include <algorithm>
#include <atomic>
#include <catch2/catch_test_macros.hpp>
#include <catch2/generators/catch_generators.hpp>
#include <chrono>
#include <juce_events/juce_events.h>
#include <numeric>
#include <sstream>
#include <string>
#include <thread>

namespace
{
constexpr double pauseMs = 50.0;
// Sleeps may end a little early, and the CPU clock moves in steps.
constexpr double seenPauseMs = 40.0;
constexpr int shortRun = 20; // about 100 ms of 256-sample blocks

ProbeOptions shortOptions()
{
    ProbeOptions options;
    options.variant = Variant::mappedSource;
    options.tracks = 2;
    options.workers = 2;
    options.blocks = shortRun;
    return options;
}

const BlockRecord *findBlock(const BlockSummary &summary, std::uint64_t index)
{
    const auto found = std::find_if(summary.worst.begin(), summary.worst.end(),
                                    [&](const BlockRecord &record) { return record.index == index; });
    return found == summary.worst.end() ? nullptr : &*found;
}

std::uint64_t total(const BlockSummary::Histogram &histogram)
{
    return std::accumulate(histogram.begin(), histogram.end(), std::uint64_t{0});
}

BlockRecord slowBlock(double lateMs, double durationMs)
{
    BlockRecord record;
    record.lateMs = lateMs;
    record.durationMs = durationMs;
    record.workerCount = 2;
    return record;
}
} // namespace

TEST_CASE("A pause of the audio thread is blamed on the audio thread")
{
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    const bool inside = GENERATE(true, false);
    CAPTURE(inside);
    options.fault = {Fault::Kind::pause, inside ? Fault::Place::audioThread : Fault::Place::beforeBlock, 0, pauseMs};

    const auto result = runProbe(options);
    REQUIRE(result.completed);
    REQUIRE(result.faultBlock);
    const auto *block = findBlock(result.summary, *result.faultBlock);
    REQUIRE(block);
    CHECK((inside ? block->durationMs : block->lateMs) >= seenPauseMs);
    if (inside)
        CHECK(block->audio.pausedMs >= seenPauseMs);
    REQUIRE(block->workerCount == 2);
    for (int i = 0; i < block->workerCount; ++i)
        CHECK(block->workers[static_cast<std::size_t>(i)].pausedMs < seenPauseMs);
    CHECK(blameFor(*block, result.periodMs) == Blame{Blame::Who::audioThread, -1});
}

TEST_CASE("A pause of a worker is blamed on that worker")
{
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();
    const int worker = GENERATE(0, 1);
    CAPTURE(worker);
    options.fault = {Fault::Kind::pause, Fault::Place::worker, worker, pauseMs};

    const auto result = runProbe(options);
    REQUIRE(result.completed);
    REQUIRE(result.faultBlock);
    REQUIRE(result.faultWorker == worker);
    const auto *block = findBlock(result.summary, *result.faultBlock);
    REQUIRE(block);
    // The callback waits for every node, so the pause of a worker delays the whole block.
    CHECK(block->durationMs >= seenPauseMs);
    REQUIRE(block->workerCount == 2);
    CHECK(block->workers[static_cast<std::size_t>(worker)].pausedMs >= seenPauseMs);
    CHECK(block->workers[static_cast<std::size_t>(1 - worker)].pausedMs < seenPauseMs);
    CHECK(blameFor(*block, result.periodMs) == Blame{Blame::Who::worker, worker});
}

TEST_CASE("The blame goes to who stopped, and stays open when nobody seen did")
{
    constexpr double periodMs = 5.33;
    CHECK(blameFor(slowBlock(0.1, 2.0), periodMs) == Blame{});

    CHECK(blameFor(slowBlock(50.0, 1.0), periodMs) == Blame{Blame::Who::audioThread, -1});
    auto audio = slowBlock(0.1, 50.0);
    audio.audio.pausedMs = 49.0;
    CHECK(blameFor(audio, periodMs) == Blame{Blame::Who::audioThread, -1});

    auto worker = slowBlock(0.1, 50.0);
    worker.workers[1].pausedMs = 49.0;
    CHECK(blameFor(worker, periodMs) == Blame{Blame::Who::worker, 1});

    // The audio thread spins while it waits, so it was not stopped. The cause is in a node the meter does not see.
    CHECK(blameFor(slowBlock(0.1, 50.0), periodMs) == Blame{Blame::Who::unexplained, -1});
}

TEST_CASE("The measured section never allocates or frees")
{
    REQUIRE(runControls().allRequiredPassed());
    juce::ScopedJuceInitialiser_GUI init;
    auto options = shortOptions();

    SECTION("an allocation on the audio thread is seen")
    {
        options.fault = {Fault::Kind::allocation, Fault::Place::audioThread, 0, 0.0};
        const auto result = runProbe(options);
        REQUIRE(result.completed);
        CHECK(result.audioCounts.totalAllocations() == 1);
        CHECK(result.audioCounts.frees == 1);
        CHECK(result.workerCounts.totalAllocations() == 0);
    }
    SECTION("an allocation on a worker is seen")
    {
        options.fault = {Fault::Kind::allocation, Fault::Place::worker, 1, 0.0};
        const auto result = runProbe(options);
        REQUIRE(result.completed);
        CHECK(result.workerCounts.totalAllocations() == 1);
        CHECK(result.workerCounts.frees == 1);
        CHECK(result.audioCounts.totalAllocations() == 0);
    }
    SECTION("nothing is allocated or freed without a fault")
    {
        options.variant = GENERATE(Variant::fixedWork, Variant::memorySource, Variant::mappedSource, Variant::noWorkers,
                                   Variant::normalPriority);
        CAPTURE(static_cast<int>(options.variant));
        const auto result = runProbe(options);
        REQUIRE(result.completed);
        REQUIRE(result.summary.blocks == shortRun);
        for (const auto &counts : {result.audioCounts, result.workerCounts})
        {
            CHECK(counts.totalAllocations() == 0);
            CHECK(counts.frees == 0);
        }
    }
}

TEST_CASE("The meter counts every block and keeps the 256 worst without allocating")
{
    REQUIRE(runControls().allRequiredPassed());
    constexpr int blocks = 1000;
    BlockMeter meter;
    BlockRecord record;
    Counts counts;
    activeCounts = &counts;
    for (int i = 0; i < blocks; ++i)
    {
        // Every duration from 0 to 999 ms once, out of order.
        record.index = static_cast<std::uint64_t>(i);
        record.durationMs = i * 7 % blocks;
        record.silent = i % 10 == 0;
        record.cacheMissed = i % 100 == 0;
        meter.record(record);
    }
    activeCounts = nullptr;
    CHECK(counts.totalAllocations() == 0);
    CHECK(counts.frees == 0);
    CHECK(counts.totalLocks() == 0);

    const auto summary = meter.summary();
    CHECK(summary.blocks == blocks);
    CHECK(summary.silentBlocks == 100);
    CHECK(summary.cacheMissBlocks == 10);
    CHECK(total(summary.late) == blocks);
    CHECK(total(summary.duration) == blocks);
    CHECK(summary.duration[0] == 1);                             // 0 ms
    CHECK(summary.duration[summary.duration.size() - 2] == 487); // above 512 and up to 1024 ms
    REQUIRE(summary.worst.size() == BlockMeter::worstKept);
    for (std::size_t i = 0; i < summary.worst.size(); ++i)
    {
        const auto &kept = summary.worst[i];
        REQUIRE(kept.durationMs == blocks - 1.0 - static_cast<double>(i));
        REQUIRE(static_cast<double>(kept.index * 7 % blocks) == kept.durationMs);
    }
}

TEST_CASE("The paced device runs even when the audio priority is refused")
{
    std::atomic<int> blocks{0};
    std::atomic<bool> rightSize{true};
    PacedDeviceOptions options;
    options.priorityLibrary = L"deejai-no-such-library.dll";
    PacedDevice device(options, [&](juce::AudioBuffer<float> &audio, juce::MidiBuffer &, const BlockTiming &timing) {
        if (audio.getNumSamples() != options.blockSize || audio.getNumChannels() != 2 || timing.start < timing.due)
            rightSize = false;
        ++blocks;
    });
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (blocks < shortRun && std::chrono::steady_clock::now() < limit)
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    CHECK(blocks >= shortRun);
    CHECK(rightSize);
#if JUCE_WINDOWS
    CHECK_FALSE(device.audioPriorityActive());
#endif
}

TEST_CASE("Each variant runs from the command line and reports what it was")
{
    juce::ScopedJuceInitialiser_GUI init;
    struct Expected
    {
        const char *letter;
        bool engine;
        const char *source;
        int workers;
        bool priority;
    };
    const auto expected = GENERATE(Expected{"A", false, "none", 0, true}, Expected{"B", true, "memory", 2, true},
                                   Expected{"C", true, "mapped", 2, true}, Expected{"D", true, "mapped", 0, true},
                                   Expected{"E", true, "mapped", 2, false});
    CAPTURE(expected.letter);

    std::ostringstream out;
    CHECK(runProbeCommand(
              {"--variant", expected.letter, "--blocks", std::to_string(shortRun), "--tracks", "2", "--workers", "2"},
              out) == 0);
    INFO(out.str());
    const auto json = juce::JSON::parse(juce::String(out.str()));
    REQUIRE(json.isObject());
    CHECK(json["variant"].toString() == expected.letter);
    CHECK(json["engine"].isBool());
    CHECK(static_cast<bool>(json["engine"]) == expected.engine);
    CHECK(json["source"].toString() == expected.source);
    CHECK(json["workers"].isInt());
    CHECK(static_cast<int>(json["workers"]) == expected.workers);
    // Windows may refuse the priority, so only the request is fixed. Without a request it can never be active.
    const auto priority = json["audio_priority"];
    CHECK(priority["requested"].isBool());
    CHECK(static_cast<bool>(priority["requested"]) == expected.priority);
    CHECK(priority["active"].isBool());
    CHECK((expected.priority || !static_cast<bool>(priority["active"])));

    CHECK(static_cast<int>(json["blocks"]) == shortRun);
    // The warmup ends when the tone is heard, so an engine that never read its source fails here.
    CHECK(static_cast<int>(json["silent_blocks"]) < static_cast<int>(json["blocks"]));
    for (const auto *name : {"late_histogram", "duration_histogram"})
    {
        CAPTURE(name);
        const auto *histogram = json[name].getArray();
        REQUIRE(histogram);
        int sum = 0;
        for (const auto &count : *histogram)
            sum += static_cast<int>(count);
        CHECK(sum == shortRun);
    }
    const auto *worst = json["worst"].getArray();
    REQUIRE(worst);
    REQUIRE(worst->size() == shortRun);
    for (const auto *field : {"block", "late_ms", "duration_ms", "audio", "workers", "cache_missed", "silent", "blame"})
    {
        CAPTURE(field);
        CHECK(worst->getFirst().hasProperty(field));
    }
}

TEST_CASE("An unknown variant is refused")
{
    CHECK(parseVariant("C") == Variant::mappedSource);
    CHECK_FALSE(parseVariant("F"));
    std::ostringstream out;
    CHECK(runProbeCommand({"--variant", "F"}, out) == 2);
}
