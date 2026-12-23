#include "AudioHandoff.h"
#include "AutomationLine.h"
#include <array>
#include <catch2/catch_test_macros.hpp>
#include <chrono>
#include <limits>
#include <thread>

namespace
{
using namespace deejai;

TEST_CASE("A curve reads as straight lines held at both ends", "[volume]")
{
    const std::vector<AutomationPoint> points{{1, -6}, {3, 0}, {3.00001, -12}, {1e300, 0}};
    constexpr double samplesPerBeat = 24000;
    const auto at = [&](std::int64_t sample) { return automationAt(points, sample, samplesPerBeat); };

    CHECK(at(0).value == -6);
    CHECK(at(0).perSample == 0);
    CHECK(at(0).length == 24000);
    CHECK(at(23999).length == 1);
    CHECK(at(24000).value == -6);
    CHECK(at(24000).length == 48000);
    CHECK(std::abs(at(48000).value + 3) < 1e-12);
    CHECK(std::abs(at(48000).perSample - 6.0 / 48000) < 1e-15);
    CHECK(at(48000).length == 24000);
    // Two points between neighbouring samples make a jump. No sample lands on the line between them.
    CHECK(std::abs(at(71999).value + 6.0 / 48000) < 1e-12);
    CHECK(at(72000).value == 0);
    CHECK(at(72000).length == 1);
    CHECK(std::abs(at(72001).value + 12) < 1e-12);
    // The next point is further away than any sample count.
    CHECK(at(72001).length == std::numeric_limits<int>::max());

    const std::vector<AutomationPoint> single{{2, -9}};
    for (std::int64_t sample : {std::int64_t{0}, std::int64_t{48000}, std::int64_t{1} << 38})
        CHECK(automationAt(single, sample, samplesPerBeat).value == -9);
    CHECK(automationAt(single, 48000, samplesPerBeat).length == std::numeric_limits<int>::max());
}

#if defined(_MSC_VER) && _ITERATOR_DEBUG_LEVEL == 2
TEST_CASE("Reading a curve never takes the lock behind debug iterators", "[volume]")
{
    // MSVC registers every std::vector iterator under one global lock in Debug builds. Any thread may hold it, so
    // the audio thread must read curves without creating iterators.
    AudioHandoff<std::vector<AutomationPoint>> handoff{{{0, 0}, {4, -6}}};
    enum Stage
    {
        starting,
        ready,
        locked,
        finished
    };
    std::atomic<Stage> stage{starting};
    double value = 0;
    std::thread audio([&] {
        stage.store(ready);
        while (stage.load() != locked)
            std::this_thread::yield();
        {
            const AudioHandoff<std::vector<AutomationPoint>>::Reading reading(handoff);
            value = automationAt(*reading, 48000, 24000).value;
        }
        stage.store(finished);
    });
    while (stage.load() != ready)
        std::this_thread::yield();
    bool waited = true;
    {
        const std::_Lockit held(_LOCK_DEBUG);
        stage.store(locked);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (waited && std::chrono::steady_clock::now() < deadline)
        {
            std::this_thread::yield();
            waited = stage.load() != finished;
        }
    }
    audio.join();
    CHECK_FALSE(waited);
    CHECK(value == -3);
}
#endif

// Records its own destruction where a reader can still look after the memory is gone.
struct Tracked
{
    static constexpr int count = 200001;
    static inline std::array<std::atomic<bool>, count> freed{};
    static void reset()
    {
        for (auto &flag : freed)
            flag.store(false);
    }

    int slot;
    explicit Tracked(int n) : slot(n)
    {
    }
    Tracked(Tracked &&other) noexcept : slot(std::exchange(other.slot, -1))
    {
    }
    ~Tracked()
    {
        if (slot >= 0)
            freed[static_cast<std::size_t>(slot)].store(true);
    }
};

TEST_CASE("A value being read outlives later edits and is freed after them", "[volume]")
{
    Tracked::reset();
    {
        AudioHandoff<Tracked> handoff{Tracked(0)};
        {
            const AudioHandoff<Tracked>::Reading reading(handoff);
            handoff.publish(Tracked(1));
            handoff.publish(Tracked(2));
            CHECK((*reading).slot == 0);
            CHECK_FALSE(Tracked::freed[0]);
            // Never read, so it goes away even though no audio ran since it was published.
            CHECK(Tracked::freed[1]);
        }
        // The audio side only lets go. The message thread frees on its next visit.
        CHECK_FALSE(Tracked::freed[0]);
        handoff.collect();
        CHECK(Tracked::freed[0]);
        CHECK_FALSE(Tracked::freed[2]);
        const AudioHandoff<Tracked>::Reading reading(handoff);
        CHECK((*reading).slot == 2);
    }
    CHECK(Tracked::freed[2]);
}

TEST_CASE("Constant edits never free the value under the reader", "[volume]")
{
    Tracked::reset();
    AudioHandoff<Tracked> handoff{Tracked(0)};
    std::atomic<bool> started{false};
    int early = 0, backwards = 0;
    std::thread reader([&] {
        // Ends once the last value arrives.
        for (int previous = 0; previous < Tracked::count - 1;)
        {
            const AudioHandoff<Tracked>::Reading reading(handoff);
            const int slot = (*reading).slot;
            started.store(true);
            backwards += slot < previous;
            previous = slot;
            for (int i = 0; i < 20 && slot >= 0; ++i)
                early += Tracked::freed[static_cast<std::size_t>(slot)].load();
        }
    });
    while (!started.load())
        std::this_thread::yield();
    for (int slot = 1; slot < Tracked::count; ++slot)
        handoff.publish(Tracked(slot));
    reader.join();
    CHECK(early == 0);
    CHECK(backwards == 0);
}
} // namespace
