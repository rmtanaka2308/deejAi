#pragma once
// What happened to each audio block, kept in memory reserved beforehand (#167).
#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

struct ThreadUse
{
    // CPU given to the thread during the block: cycles on Windows, nanoseconds on Linux.
    std::uint64_t cpuTicks = 0;
    // Time the thread was stopped with work in hand. For a worker, only inside the nodes the meter can see.
    double pausedMs = 0.0;
};

struct BlockRecord
{
    static constexpr int maxWorkers = 128;

    std::uint64_t index = 0;
    double lateMs = 0.0;
    double durationMs = 0.0;
    ThreadUse audio;
    std::array<ThreadUse, maxWorkers> workers{};
    int workerCount = 0;
    bool cacheMissed = false;
    bool silent = false;
};

struct Blame
{
    // unexplained: over the deadline, and no thread the meter can see was stopped.
    enum class Who
    {
        nobody,
        audioThread,
        worker,
        unexplained
    };
    Who who = Who::nobody;
    int worker = -1;

    bool operator==(const Blame &) const = default;
};

Blame blameFor(const BlockRecord &record, double periodMs) noexcept;

struct BlockSummary
{
    // Upper edges in ms. The last bucket takes everything above them.
    static constexpr std::array<double, 13> edgesMs{0.25, 0.5, 1, 2, 4, 8, 16, 32, 64, 128, 256, 512, 1024};
    using Histogram = std::array<std::uint64_t, edgesMs.size() + 1>;

    std::uint64_t blocks = 0;
    std::uint64_t silentBlocks = 0;
    std::uint64_t cacheMissBlocks = 0;
    Histogram late{};
    Histogram duration{};
    // Worst first, by delay plus duration.
    std::vector<BlockRecord> worst;
};

class BlockMeter
{
  public:
    static constexpr std::size_t worstKept = 256;

    BlockMeter();
    ~BlockMeter();

    // Audio thread: never allocates, locks or waits.
    void record(const BlockRecord &record) noexcept;
    // Any other thread, once recording is over.
    BlockSummary summary() const;

  private:
    struct State;
    std::unique_ptr<State> state;
};
