#include "BeatGrid.h"
#include "TestFixtures.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace
{
using namespace deejai::media;

constexpr int rate = 48000;

// The model reports beats on a 20 ms grid, so every expectation must survive that rounding.
std::int64_t modelSample(double seconds)
{
    return std::llround(seconds * 50) * (rate / 50);
}

struct Music
{
    BeatAnalysis beats;
    std::vector<EnergyPoint> energy;
    double seconds;

    explicit Music(double length) : seconds(length)
    {
        for (int i = 0; i < 2 * length; ++i)
            energy.push_back({i * std::int64_t{rate} / 2, -20});
    }

    // Returns the time of the beat that would follow. position 0 is the first beat of a bar.
    double play(double start, double bpm, int count, int beatsPerBar = 4, int position = 0)
    {
        for (int i = 0; i < count; ++i, ++position)
        {
            const auto sample = modelSample(start + i * 60 / bpm);
            beats.beats.push_back(sample);
            if (position % beatsPerBar == 0)
                beats.downbeats.push_back(sample);
        }
        return start + count * 60 / bpm;
    }

    void silence(double from, double to)
    {
        for (auto &point : energy)
            if (point.startSample >= from * rate && point.startSample < to * rate)
                point.rmsDbfs = -120;
    }

    BeatGrid grid() const
    {
        return buildBeatGrid(beats, energy, std::llround(seconds * rate), rate);
    }
};

BeatGrid analyzeGrid(const std::vector<float> &mono)
{
    // The grid needs only the energy. Clips of 2 s are too short for a key, whose analysis
    // would take most of the time of these tests in Debug.
    constexpr std::size_t clip = 2 * rate;
    std::vector<EnergyPoint> energy;
    for (std::size_t start = 0; start < mono.size(); start += clip)
    {
        const auto samples = std::span(mono).subspan(start, std::min(clip, mono.size() - start));
        for (const auto &point : analyzeKeyEnergy(samples, rate).energy)
            energy.push_back({static_cast<std::int64_t>(start) + point.startSample, point.rmsDbfs});
    }
    const auto beats = analyzeBeats(mono, rate, test::beatModelPath());
    return buildBeatGrid(beats, energy, static_cast<std::int64_t>(mono.size()), rate);
}

void checkNoBlocks(const BeatGrid &grid)
{
    CHECK(grid.blocks8.empty());
    CHECK(grid.blocks16.empty());
    CHECK(grid.blocks32.empty());
}

// Every block must start on the expected beat index and end where its last beat ends.
void checkBlocks(const std::vector<BeatBlock> &blocks, const Music &music, int length, std::vector<std::size_t> starts)
{
    CAPTURE(length);
    const auto &beats = music.beats.beats;
    REQUIRE(blocks.size() == starts.size());
    for (std::size_t i = 0; i < starts.size(); ++i)
    {
        CAPTURE(i);
        CHECK(blocks[i].startSample == beats[starts[i]]);
        const auto end = starts[i] + length;
        if (end < beats.size())
            CHECK(blocks[i].endSample == beats[end]);
        else // No beat follows the last block, so it lasts one average beat more. Allow one model frame.
            CHECK(std::abs(blocks[i].endSample - 2 * beats[end - 1] + beats[end - 2]) <= rate / 50);
    }
}
} // namespace

TEST_CASE("A steady beat stays above 97 percent at any tempo despite frame rounding", "[beatGrid]")
{
    for (const double bpm : {60.0, 70.0, 93.7, 120.0, 128.0, 174.0, 200.0})
    {
        CAPTURE(bpm);
        Music music(120);
        music.play(0.25, bpm, static_cast<int>(119 * bpm / 60));
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        CHECK(grid.confidence.steadyShare > 0.97);
        CHECK(grid.confidence.steadyShare <= 1);
        CHECK(grid.beatsPerBar == 4);
    }
}

TEST_CASE("Tempo steps and ramps are not one steady beat", "[beatGrid]")
{
    SECTION("Clear step")
    {
        Music music(120);
        music.play(music.play(0.25, 110, 110), 140, 138);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::TempoChanges);
        CHECK(grid.confidence.steadyShare < 0.6);
        checkNoBlocks(grid);
    }
    SECTION("Five percent step, close to the rounding of a single interval")
    {
        Music music(120);
        music.play(music.play(0.25, 120, 120), 126, 124);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::TempoChanges);
        CHECK(grid.confidence.steadyShare < 0.6);
        checkNoBlocks(grid);
    }
    SECTION("Slow ramp from 110 to 140 BPM")
    {
        Music music(120);
        double time = 0.25;
        for (int i = 0; time < 119; ++i)
            time = music.play(time, 110 + 30 * time / 120, 1, 4, i % 4);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::TempoChanges);
        CHECK(grid.confidence.steadyShare < 0.4);
        checkNoBlocks(grid);
    }
}

TEST_CASE("Missing, few or irregular beats are no clear beat", "[beatGrid]")
{
    Music music(120);
    SECTION("No beats at all")
    {
    }
    SECTION("Fifteen beats are too little evidence")
    {
        music.play(30, 120, 15);
    }
    SECTION("Irregular intervals between 300 and 900 ms")
    {
        double time = 0.25;
        unsigned seed = 7;
        for (int i = 0; time < 119; ++i)
        {
            seed = seed * 1664525u + 1013904223u;
            time = music.play(time, 60 / (0.3 + 0.6 * (seed >> 16) / 65536), 1, 4, i % 4);
        }
    }
    const auto grid = music.grid();
    CHECK(grid.confidence.pattern == BeatPattern::NoClearBeat);
    CHECK(grid.confidence.steadyShare < 0.2);
    checkNoBlocks(grid);
}

TEST_CASE("Silent audio and empty input have no beat", "[beatGrid]")
{
    Music silent(30);
    silent.silence(0, 30);
    CHECK(silent.grid() == BeatGrid{});
    CHECK(buildBeatGrid({}, {}, 0, rate) == BeatGrid{});
}

TEST_CASE("A tempo change at an end is a long gap, not a steady beat", "[beatGrid]")
{
    SECTION("Ninety BPM for twenty seconds at the end")
    {
        Music music(239);
        music.play(music.play(0.25, 120, 436), 90, 30);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::LongGap);
        checkBlocks(grid.blocks32, music, 32, {0, 32, 64, 96, 128, 160, 192, 224, 256, 288, 320, 352, 384});
    }
    SECTION("Ninety BPM for twenty seconds at the beginning")
    {
        Music music(239);
        music.play(music.play(0.25, 90, 30), 120, 436);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::LongGap);
        checkBlocks(grid.blocks32, music, 32, {34, 66, 98, 130, 162, 194, 226, 258, 290, 322, 354, 386, 418});
    }
    SECTION("A shorter stretch in another tempo at the end stays steady")
    {
        Music music(127);
        // The first 140 BPM beat keeps the 120 BPM interval; the other sixteen last 6.9 s.
        music.play(music.play(0.25, 120, 238), 140, 17);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
    }
}

TEST_CASE("A long stretch without beats is reported wherever it is and however long the music", "[beatGrid]")
{
    SECTION("A third of the music at the end")
    {
        Music music(120);
        music.play(0.25, 120, 160);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::LongGap);
        CHECK(std::abs(grid.confidence.steadyShare - 80.25 / 120) < 0.02);
        checkBlocks(grid.blocks32, music, 32, {0, 32, 64, 96, 128});
    }
    SECTION("Ten seconds at the end of four minutes")
    {
        // The share alone stays above 90 percent here.
        Music music(240);
        music.play(0.25, 120, 460);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::LongGap);
        CHECK(grid.confidence.steadyShare > 0.9);
    }
    SECTION("At the beginning")
    {
        Music music(120);
        music.play(20.25, 120, 198);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::LongGap);
        CHECK(grid.confidence.steadyShare < 0.86);
    }
    SECTION("In the middle, where no block may cross it and the count restarts")
    {
        Music music(120);
        music.play(0.25, 120, 90);
        music.play(65.25, 120, 108, 4, 2);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::LongGap);
        CHECK(std::abs(grid.confidence.steadyShare - 100.0 / 120) < 0.02);
        checkBlocks(grid.blocks32, music, 32, {0, 32, 92, 124, 156});
    }
}

TEST_CASE("A stray beat inside a long gap does not hide it", "[beatGrid]")
{
    // The model was seen to do this in the middle of a 20 s chord.
    Music music(120);
    music.play(0.25, 120, 90);
    music.beats.beats.push_back(modelSample(51));
    music.play(57.25, 120, 124, 4, 2);
    const auto grid = music.grid();
    CHECK(grid.confidence.pattern == BeatPattern::LongGap);
    checkBlocks(grid.blocks32, music, 32, {0, 32, 93, 125, 157});
}

TEST_CASE("Silence at the ends is not music without a beat, but silence in the middle is", "[beatGrid]")
{
    Music music(120);
    music.play(20.25, 120, 158);
    music.silence(0, 20);
    music.silence(99.5, 120);
    CHECK(music.grid().confidence.pattern == BeatPattern::Steady);
    CHECK(music.grid().confidence.steadyShare > 0.97);

    Music broken(120);
    broken.play(0.25, 120, 90);
    broken.play(65.25, 120, 108);
    broken.silence(45.5, 65);
    CHECK(broken.grid().confidence.pattern == BeatPattern::LongGap);
}

TEST_CASE("One undetected beat costs little confidence and restarts the block count", "[beatGrid]")
{
    Music music(120);
    music.play(0.25, 120, 238);
    // Index 42 is the third beat of a bar. The next bar starts at index 43 after the removal.
    music.beats.beats.erase(music.beats.beats.begin() + 42);
    const auto grid = music.grid();
    CHECK(grid.confidence.pattern == BeatPattern::Steady);
    CHECK(grid.confidence.steadyShare > 0.95);
    checkBlocks(grid.blocks32, music, 32, {0, 43, 75, 107, 139, 171, 203});
}

TEST_CASE("Blocks count from the first bar start in 4/4, with and without a pickup", "[beatGrid]")
{
    for (const std::size_t pickup : {0, 1, 2, 3})
    {
        CAPTURE(pickup);
        Music music(22.25 + pickup / 2.0);
        // Four beats past the last whole block of eight stay outside every block.
        music.play(0.25, 120, static_cast<int>(pickup) + 44, 4, (4 - static_cast<int>(pickup)) % 4);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        CHECK(grid.beatsPerBar == 4);
        checkBlocks(grid.blocks8, music, 8, {pickup, pickup + 8, pickup + 16, pickup + 24, pickup + 32});
        checkBlocks(grid.blocks16, music, 16, {pickup, pickup + 16});
        checkBlocks(grid.blocks32, music, 32, {pickup});
    }
}

TEST_CASE("A final block with all its beats is complete even with no beat after it", "[beatGrid]")
{
    Music music(16.25);
    music.play(0.25, 120, 32);
    const auto grid = music.grid();
    checkBlocks(grid.blocks8, music, 8, {0, 8, 16, 24});
    checkBlocks(grid.blocks16, music, 16, {0, 16});
    checkBlocks(grid.blocks32, music, 32, {0});
    CHECK(grid.blocks32.front().endSample <= std::llround(music.seconds * rate));
}

TEST_CASE("Waltz time keeps its confidence but has no blocks of eight", "[beatGrid]")
{
    Music music(120);
    music.play(0.25, 150, 297, 3);
    const auto grid = music.grid();
    CHECK(grid.confidence.pattern == BeatPattern::Steady);
    CHECK(grid.confidence.steadyShare > 0.97);
    CHECK(grid.beatsPerBar == 3);
    checkNoBlocks(grid);
}

TEST_CASE("Blocks follow confirmed bar starts and ignore isolated ones", "[beatGrid]")
{
    Music music(60);
    SECTION("One bar start on the wrong beat does not move the blocks")
    {
        music.play(0.25, 120, 118);
        auto &downbeats = music.beats.downbeats;
        downbeats.insert(downbeats.begin() + 6, music.beats.beats[22]);
        checkBlocks(music.grid().blocks32, music, 32, {0, 32, 64});
    }
    SECTION("Two bars marked one beat late do not move the blocks when the next one is right")
    {
        music.play(0.25, 120, 118);
        music.beats.downbeats[5] = music.beats.beats[21];
        music.beats.downbeats[6] = music.beats.beats[25];
        checkBlocks(music.grid().blocks32, music, 32, {0, 32, 64});
    }
    SECTION("Unmarked bars do not move the blocks")
    {
        music.play(0.25, 120, 118);
        auto &downbeats = music.beats.downbeats;
        downbeats.erase(downbeats.begin() + 5, downbeats.begin() + 9);
        checkBlocks(music.grid().blocks32, music, 32, {0, 32, 64});
    }
    SECTION("An early bar start that the next bars deny is not the first one")
    {
        music.play(0.25, 120, 118, 4, 2);
        auto &downbeats = music.beats.downbeats;
        downbeats.insert(downbeats.begin(), music.beats.beats[1]);
        checkBlocks(music.grid().blocks32, music, 32, {2, 34, 66});
    }
    SECTION("A bar of two beats ends the count and the next bar restarts it")
    {
        const auto next = music.play(0.25, 120, 42);
        music.play(next, 120, 74);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        checkBlocks(grid.blocks8, music, 8, {0, 8, 16, 24, 32, 42, 50, 58, 66, 74, 82, 90, 98, 106});
    }
    SECTION("Bar starts that turn into every second beat keep the same count")
    {
        music.play(0.25, 120, 118);
        auto &downbeats = music.beats.downbeats;
        for (std::size_t beat = 82; beat < 118; beat += 4)
            downbeats.push_back(music.beats.beats[beat]);
        std::ranges::sort(downbeats);
        const auto grid = music.grid();
        CHECK(grid.beatsPerBar == 4);
        checkBlocks(grid.blocks32, music, 32, {0, 32, 64});
    }
    SECTION("Every beat marked as a bar start says nothing about the bar")
    {
        music.play(0.25, 120, 118, 1);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        CHECK_FALSE(grid.beatsPerBar);
        checkNoBlocks(grid);
    }
    SECTION("No bar starts, no blocks")
    {
        music.play(0.25, 120, 118);
        music.beats.downbeats.clear();
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        CHECK_FALSE(grid.beatsPerBar);
        checkNoBlocks(grid);
    }
}

TEST_CASE("Blocks stop where 4/4 ends and restart where it returns", "[beatGrid]")
{
    for (const int beatsPerBar : {3, 5, 6, 7})
    {
        for (const int bars : {2, 6})
        {
            CAPTURE(beatsPerBar, bars);
            Music music(120);
            const int other = beatsPerBar * bars;
            const auto change = music.play(0.25, 120, 84);
            const auto back = music.play(change, 120, other, beatsPerBar);
            SECTION("Back to 4/4 for " + std::to_string(bars) + " bars of " + std::to_string(beatsPerBar))
            {
                music.play(back, 120, 236 - 84 - other);
                const auto grid = music.grid();
                CHECK(grid.confidence.pattern == BeatPattern::Steady);
                CHECK(grid.beatsPerBar == 4);
                std::vector<std::size_t> starts;
                for (std::size_t beat = 0; beat + 8 <= 84; beat += 8)
                    starts.push_back(beat);
                for (std::size_t beat = 84 + static_cast<std::size_t>(other); beat + 8 <= 236; beat += 8)
                    starts.push_back(beat);
                checkBlocks(grid.blocks8, music, 8, starts);
            }
        }
    }
    SECTION("Eighty beats in 4/4, sixty in 3/4 and ninety in 4/4")
    {
        Music music(116);
        music.play(music.play(music.play(0.25, 120, 80), 120, 60, 3), 120, 90);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        checkBlocks(grid.blocks16, music, 16, {0, 16, 32, 48, 64, 140, 156, 172, 188, 204});
        checkBlocks(grid.blocks32, music, 32, {0, 32, 140, 172});
    }
    SECTION("Music that ends in 3/4")
    {
        Music music(75);
        music.play(music.play(0.25, 120, 84), 120, 60, 3);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        checkBlocks(grid.blocks8, music, 8, {0, 8, 16, 24, 32, 40, 48, 56, 64, 72});
        checkBlocks(grid.blocks32, music, 32, {0, 32});
    }
    SECTION("Music that ends in two bars of six or seven beats, too few to see two whole ones")
    {
        for (const int beatsPerBar : {6, 7})
        {
            CAPTURE(beatsPerBar);
            Music music(50);
            music.play(music.play(0.25, 120, 84), 120, 2 * beatsPerBar, beatsPerBar);
            const auto grid = music.grid();
            CHECK(grid.beatsPerBar == 4);
            // A block from 88 to 96 would start inside the first longer bar.
            checkBlocks(grid.blocks8, music, 8, {0, 8, 16, 24, 32, 40, 48, 56, 64, 72});
        }
    }
    SECTION("Bars of seven marked as four and three")
    {
        Music music(120);
        auto time = music.play(0.25, 120, 84);
        for (int i = 0; i < 6; ++i)
            time = music.play(music.play(time, 120, 4), 120, 3, 3);
        music.play(time, 120, 110);
        // The first bar of four still follows the count, which ends at beat 88.
        checkBlocks(music.grid().blocks16, music, 16, {0, 16, 32, 48, 64, 126, 142, 158, 174, 190, 206});
    }
    SECTION("Three, three and two is a syncopation, not another bar")
    {
        Music music(60);
        music.play(0.25, 120, 118);
        auto &downbeats = music.beats.downbeats;
        downbeats[5] = music.beats.beats[19];
        downbeats.insert(downbeats.begin() + 6, music.beats.beats[22]);
        checkBlocks(music.grid().blocks32, music, 32, {0, 32, 64});
    }
    SECTION("A single bar of five beats leaves no block that ends inside it")
    {
        Music music(60);
        music.play(music.play(music.play(0.25, 120, 36), 120, 5, 5), 120, 77);
        // Counting past beat 36 would add a block from 32 to 40, one beat before the bar ends.
        checkBlocks(music.grid().blocks8, music, 8, {0, 8, 16, 24, 41, 49, 57, 65, 73, 81, 89, 97, 105});
    }
}

TEST_CASE("Blocks never overlap when the beat jumps", "[beatGrid]")
{
    Music music(60);
    const auto next = music.play(0.25, 120, 64);
    SECTION("The next beat comes 100 ms early, as in a splice")
    {
        music.play(next - 0.1, 120, 54);
        const auto grid = music.grid();
        checkBlocks(grid.blocks32, music, 32, {0, 32, 64});
        CHECK(grid.blocks32[1].endSample == grid.blocks32[2].startSample);
    }
    SECTION("An invented beat in the middle of the interval does not shorten the block")
    {
        music.beats.beats.push_back(modelSample(next - 0.25));
        music.play(next, 120, 54);
        const auto grid = music.grid();
        REQUIRE(grid.blocks32.size() == 3);
        CHECK(grid.blocks32[1].endSample == modelSample(next));
        CHECK(grid.blocks32[2].startSample == modelSample(next));
    }
}

TEST_CASE("One bar length must cover most of the steady beats", "[beatGrid]")
{
    Music music(120);
    music.play(0.25, 120, 238);
    auto &downbeats = music.beats.downbeats;
    SECTION("Two bar starts say nothing about the other beats")
    {
        downbeats.resize(2);
        const auto grid = music.grid();
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        CHECK_FALSE(grid.beatsPerBar);
        checkNoBlocks(grid);
    }
    SECTION("A long introduction without bar starts keeps the blocks of the rest")
    {
        // 48 s of two minutes. The first bar start left is beat 96.
        downbeats.erase(downbeats.begin(), downbeats.begin() + 24);
        const auto grid = music.grid();
        CHECK(grid.beatsPerBar == 4);
        checkBlocks(grid.blocks32, music, 32, {96, 128, 160, 192});
    }
}

TEST_CASE("Many short gaps leave no clear beat even at one tempo", "[beatGrid]")
{
    // Two thirds of the music is steady and no gap reaches 8 s.
    Music music(120);
    for (int part = 0; part < 8; ++part)
        music.play(0.25 + 15 * part, 120, 20);
    const auto grid = music.grid();
    CHECK(grid.confidence.pattern == BeatPattern::NoClearBeat);
    CHECK(std::abs(grid.confidence.steadyShare - 2.0 / 3) < 0.02);
    checkNoBlocks(grid);
}

TEST_CASE("A block without its last beat is dropped", "[beatGrid]")
{
    Music music(16);
    music.play(0.25, 120, 31);
    const auto grid = music.grid();
    checkBlocks(grid.blocks8, music, 8, {0, 8, 16});
    checkBlocks(grid.blocks16, music, 16, {0});
    CHECK(grid.blocks32.empty());
}

TEST_CASE("Beats at the end of the audio or past it complete no block", "[beatGrid]")
{
    // Beat 23 falls on the last sample position and beat 24 past it, both in time with the rest.
    Music music(12);
    music.play(0.5, 120, 25);
    checkBlocks(music.grid().blocks8, music, 8, {0, 8});
}

TEST_CASE("Incoherent input gives an empty grid instead of invalid blocks", "[beatGrid]")
{
    Music music(60);
    music.play(0.25, 120, 118);
    const auto good = music.grid();
    REQUIRE(good.blocks32.size() == 3);
    const auto duration = std::llround(music.seconds * rate);
    for (const int badRate : {0, -rate})
        CHECK(buildBeatGrid(music.beats, music.energy, duration, badRate) == BeatGrid{});
    for (const std::int64_t badDuration : {0, -1})
        CHECK(buildBeatGrid(music.beats, music.energy, badDuration, rate) == BeatGrid{});
    CHECK(buildBeatGrid(music.beats, {}, duration, rate) == BeatGrid{});

    auto &beats = music.beats.beats;
    SECTION("Unordered")
    {
        std::swap(beats[40], beats[41]);
        CHECK(music.grid() == BeatGrid{});
    }
    SECTION("Repeated")
    {
        beats[41] = beats[40];
        CHECK(music.grid() == BeatGrid{});
    }
    SECTION("Negative")
    {
        beats.front() = -1;
        CHECK(music.grid() == BeatGrid{});
    }
    SECTION("Beats at or past the end and bar starts off the beats are ignored")
    {
        beats.push_back(duration);
        beats.push_back(duration + rate);
        music.beats.downbeats.push_back(duration + 7);
        CHECK(music.grid() == good);
    }
}

TEST_CASE("Confidence separates the output of the model with room to spare", "[beatGrid]")
{
    std::vector<test::DrumBeat> beats;
    SECTION("Regular beat")
    {
        test::addBeats(beats, 0.25, 128, 42);
        const auto grid = analyzeGrid(test::drumTrack(rate, 20, beats));
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        CHECK(grid.confidence.steadyShare > 0.95);
        CHECK_FALSE(grid.blocks8.empty());
    }
    SECTION("Changing tempo")
    {
        const double change = 0.25 + 26 * 60 / 110.0;
        test::addBeats(beats, 0.25, 110, 26);
        test::addBeats(beats, change, 140, 33, 2);
        const auto grid = analyzeGrid(test::drumTrack(rate, change + 33 * 60 / 140.0, beats));
        CHECK(grid.confidence.pattern == BeatPattern::TempoChanges);
        CHECK(grid.confidence.steadyShare < 0.7);
        checkNoBlocks(grid);
    }
    SECTION("No marked beat")
    {
        std::vector<float> mono(20 * rate);
        test::addPad(mono, rate);
        const auto grid = analyzeGrid(mono);
        CHECK(grid.confidence.pattern == BeatPattern::NoClearBeat);
        CHECK(grid.confidence.steadyShare < 0.2);
        checkNoBlocks(grid);
    }
    SECTION("Music that goes on after the last beat")
    {
        test::addBeats(beats, 0.25, 120, 28);
        auto mono = test::drumTrack(rate, 29, beats);
        test::addPad(mono, rate);
        const auto grid = analyzeGrid(mono);
        CHECK(grid.confidence.pattern == BeatPattern::LongGap);
        CHECK(grid.confidence.steadyShare < 0.8);
        CHECK_FALSE(grid.blocks8.empty());
    }
    SECTION("Twenty seconds without drums in the middle")
    {
        test::addBeats(beats, 0.25, 120, 24);
        test::addBeats(beats, 32.25, 120, 23);
        auto mono = test::drumTrack(rate, 44, beats);
        test::addPad(mono, rate);
        const auto grid = analyzeGrid(mono);
        CHECK(grid.confidence.pattern == BeatPattern::LongGap);
        CHECK_FALSE(grid.blocks8.empty());
    }
}

TEST_CASE("Blocks land on the bar starts of the audio with and without a pickup", "[beatGrid]")
{
    for (const int pickup : {0, 1, 2, 3})
    {
        CAPTURE(pickup);
        std::vector<test::DrumBeat> beats;
        test::addBeats(beats, 0.25, 120, 39, (4 - pickup) % 4);
        const auto grid = analyzeGrid(test::drumTrack(rate, 20, beats));
        CHECK(grid.confidence.pattern == BeatPattern::Steady);
        CHECK(grid.confidence.steadyShare > 0.95);
        CHECK(grid.beatsPerBar == 4);
        REQUIRE(grid.blocks16.size() == 2);
        REQUIRE(grid.blocks32.size() == 1);
        const double start = 0.25 + pickup / 2.0;
        // Same tolerance as the beat tests: one 20 ms model frame plus rounding.
        const auto isNear = [](std::int64_t sample, double seconds) {
            return std::abs(static_cast<double>(sample) / rate - seconds) <= 0.030;
        };
        CHECK(isNear(grid.blocks16[0].startSample, start));
        CHECK(isNear(grid.blocks16[1].startSample, start + 8));
        CHECK(isNear(grid.blocks32[0].startSample, start));
        CHECK(isNear(grid.blocks32[0].endSample, start + 16));
    }
}
