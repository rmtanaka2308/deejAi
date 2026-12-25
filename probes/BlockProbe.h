#pragma once
// Runs one variant of the block measurement of #167 and tells what it saw.
#include "BlockMeter.h"
#include "Observe.h"
#include <cstdint>
#include <iosfwd>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

enum class Variant
{
    fixedWork,     // A: the same sums in every block, written out as a tone, no engine
    memorySource,  // B: engine reading audio from memory
    mappedSource,  // C: engine reading a mapped WAV, as the app does
    noWorkers,     // D: C without worker threads
    normalPriority // E: C without audio priority
};

std::optional<Variant> parseVariant(std::string_view letter) noexcept;

// A problem caused on purpose, once, to prove the meter sees it.
struct Fault
{
    enum class Kind
    {
        none,
        pause,
        allocation // one new and one delete
    };
    enum class Place
    {
        beforeBlock, // the audio thread wakes up late
        audioThread, // inside the callback
        worker       // inside a node of the graph
    };
    Kind kind = Kind::none;
    Place place = Place::audioThread;
    int worker = 0;
    double pauseMs = 50.0;
};

struct ProbeOptions
{
    Variant variant = Variant::mappedSource;
    int blockSize = 256;
    int tracks = 32;
    // Ignored by A and D, which have none.
    int workers = 2;
    // Measured blocks, after the warmup. A fault may need more, until its thread gets a node.
    int blocks = 1000;
    Fault fault;
};

struct ProbeResult
{
    // False when the warmup or the fault did not happen in time. Then the numbers mean nothing.
    bool completed = false;
    double periodMs = 0.0;
    int workers = 0;
    bool audioPriorityRequested = false;
    bool audioPriorityActive = false;
    BlockSummary summary;
    std::uint64_t missedPeriods = 0;
    // From the start of the callback to the end of the record, so the meter itself is counted too.
    Counts audioCounts;
    Counts workerCounts;
    // Written by the fault itself, apart from the measurement.
    std::optional<std::uint64_t> faultBlock;
    int faultWorker = -1;
};

// Message thread, with JUCE running.
ProbeResult runProbe(const ProbeOptions &options);

// --variant A..E [--blocks n] [--tracks n] [--workers n] [--block-size n]. Writes one JSON object.
// Without --workers, as many as the app has on this machine.
// 0: measured. 2: bad arguments. 3: the run was not valid.
int runProbeCommand(const std::vector<std::string> &arguments, std::ostream &out);
