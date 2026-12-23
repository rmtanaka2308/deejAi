// Acceptance tests of the order of the queue (F1-19). Songs are described by speed, Camelot key and energy, and the
// expected orders follow from the rules in QueueOrder.h.
#include "QueueOrder.h"

#include "Transition.h"

#include <catch2/catch_test_macros.hpp>
#include <catch2/matchers/catch_matchers_floating_point.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace
{
using namespace deejai::mix;
using Catch::Matchers::WithinAbs;
using deejai::media::AudioAnalysis;
using deejai::media::MusicalKey;

std::optional<MusicalKey> keyOf(std::string_view camelot)
{
    for (int i = 0; i < 24; ++i)
    {
        const MusicalKey key{static_cast<deejai::media::PitchClass>(i % 12), static_cast<deejai::media::Mode>(i / 12)};
        if (deejai::media::camelot(key) == camelot)
            return key;
    }
    return {};
}

// With bpm 0 the beat is not reliable, and with key "" the analysis found none.
QueuedSong song(const std::string &id, double bpm, std::string_view key = "8A", double energy = -12,
                bool pinned = false)
{
    return {id, SongTraits{"audio of " + id, bpm > 0 ? std::optional(bpm) : std::nullopt, keyOf(key), energy}, pinned};
}

PlayingSong playing(double bpm, std::string_view key = "8A", double energy = -12)
{
    return {song("playing", bpm, key, energy).traits, {}};
}

std::string ids(const std::vector<OrderedSong> &order)
{
    std::string text;
    for (const auto &song : order)
        text += (text.empty() ? "" : " ") + song.id;
    return text;
}

std::string orderOf(const Queue &queue)
{
    return ids(orderQueue(queue));
}

// The queue as the person sees it after ordering.
Queue ordered(const Queue &queue)
{
    Queue result{queue.playing, {}, queue.songs.size()};
    for (const auto &next : orderQueue(queue))
        result.songs.push_back(*std::ranges::find(queue.songs, next.id, &QueuedSong::id));
    return result;
}

// The first song starts to play and leaves the queue.
Queue advanced(const Queue &queue)
{
    Queue result{PlayingSong{queue.songs.front().traits, orderQueue(queue).front().groupBpm}, queue.songs,
                 queue.songs.size() - 1};
    result.songs.erase(result.songs.begin());
    return result;
}

// How many times faster a song must play to join a group: the closest to 1 when half and double count as equal.
double speedFor(double groupBpm, double bpm)
{
    double best = groupBpm / bpm;
    for (const double speed : {groupBpm / bpm / 2, groupBpm / bpm * 2})
        if (std::abs(std::log(speed)) < std::abs(std::log(best)))
            best = speed;
    return best;
}

struct Step
{
    bool together = false;
    std::optional<double> groupBpm;
};

// The groups that the songs form in the order given, worked out again from the rule of ADR 0009.
std::vector<Step> groupsOf(const Queue &queue)
{
    std::vector<Step> steps;
    auto group = queue.playing && queue.playing->traits ? queue.playing->traits->bpm : std::nullopt;
    for (const auto &next : queue.songs)
    {
        const auto bpm = next.traits ? next.traits->bpm : std::nullopt;
        const double speed = group && bpm ? speedFor(*group, *bpm) : 0;
        const bool together = speed >= 0.94 && speed <= 1.06;
        group = together ? group : bpm;
        steps.push_back({together, group});
    }
    return steps;
}

// Times that two songs in a row do not play together.
int passages(const Queue &queue)
{
    const auto steps = groupsOf(queue);
    return static_cast<int>(std::ranges::count(steps, false, &Step::together)) - (queue.playing ? 0 : 1);
}

double between(std::mt19937 &random, double low, double high)
{
    return low + (high - low) * (random() / 4294967296.0);
}

// All kinds of songs: some without beat, key or analysis, some pinned and some repeated. Each value has a line of its
// own because the order in which arguments are evaluated changes with the compiler, and so would the queue.
Queue randomQueue(std::mt19937 &random, int size)
{
    const auto chance = [&](double share) { return between(random, 0, 1) < share; };
    const auto any = [&](const std::string &id) {
        auto key = std::to_string(random() % 12 + 1);
        key += chance(0.5) ? "A" : "B";
        const double bpm = chance(0.08) ? 0 : between(random, 60, 190);
        if (chance(0.05))
            key.clear();
        const double energy = between(random, -22, -8);
        return song(id, bpm, key, energy, chance(0.1));
    };
    Queue queue;
    if (chance(0.5))
        queue.playing = PlayingSong{any("playing").traits, {}};
    for (int i = 0; i < size; ++i)
    {
        auto next = any("s" + std::to_string(i));
        if (i > 0 && chance(0.03))
            next.traits = queue.songs[random() % queue.songs.size()].traits;
        if (chance(0.05))
            next.traits.reset();
        queue.songs.push_back(next);
    }
    return queue;
}
} // namespace

TEST_CASE("Similar speeds play together, and the closest speed comes next", "[queueOrder]")
{
    CHECK(orderOf({playing(125), {song("a", 128), song("b", 100), song("c", 126), song("d", 102), song("e", 124)}}) ==
          "a c e d b");
    CHECK(orderOf({playing(100), {song("far", 150), song("near", 112)}}) == "near far");
    // Half and double count as equal.
    CHECK(orderOf({playing(70), {song("other", 100), song("double", 140)}}) == "double other");
    CHECK(orderOf({playing(140), {song("other", 100), song("half", 70)}}) == "half other");
    // The three only play together when the one in the middle sets the speed.
    CHECK(orderQueue({{}, {song("low", 100), song("high", 112), song("middle", 106)}}).front().id == "middle");
    // Here they always do, and the one in the middle stretches the others the least.
    CHECK(orderQueue({{}, {song("low", 120), song("high", 124), song("middle", 122)}}).front().id == "middle");

    // The song that plays is of 104 BPM, but its group is at 100. The limit counts from the group.
    Queue queue{playing(104), {song("a", 109), song("b", 95)}};
    queue.playing->groupBpm = 100;
    const auto order = orderQueue(queue);
    CHECK(ids(order) == "b a");
    CHECK(order[0].groupBpm == 100);
    CHECK(order[1].groupBpm == 109);
}

TEST_CASE("Keys that match on the Camelot wheel come one after the other", "[queueOrder]")
{
    CHECK(orderOf({playing(120, "8A"), {song("a", 120, "11A"), song("b", 120, "9A"), song("c", 120, "10A")}}) ==
          "b c a");
    CHECK(orderOf({playing(120, "11A"),
                   {song("a", 120, "2B"), song("b", 120, "1A"), song("c", 120, "2A"), song("d", 120, "12A")}}) ==
          "d b c a");
    // Without a key: worse than a match and better than a clash.
    CHECK(orderOf({playing(120, "8A"), {song("clash", 120, "2A"), song("none", 120, ""), song("match", 120, "8B")}}) ==
          "match none clash");
}

TEST_CASE("Energy starts low, rises, and falls in small steps when it has to", "[queueOrder]")
{
    CHECK(orderOf({{},
                   {song("a", 120, "8A", -9), song("b", 120, "8A", -18), song("c", 120, "8A", -12),
                    song("d", 120, "8A", -15)}}) == "b d c a");
    CHECK(orderOf({playing(120, "8A", -12), {song("a", 120, "8A", -20), song("b", 120, "8A", -16)}}) == "b a");
    // The song in between was not analyzed, so only the start of the queue tells the two orders apart.
    CHECK(orderOf({{}, {song("a", 120, "8A", -9), {"pin", {}, true}, song("b", 120, "8A", -18)}}) == "b pin a");
}

TEST_CASE("Speed comes before key and energy, and key before energy", "[queueOrder]")
{
    // In each pair the weaker rule asks for b first, and only the second queue gives the stronger rule a say.
    CHECK(orderOf({playing(120), {song("a", 120, "2A"), song("b", 120, "8A")}}) == "b a");
    CHECK(orderOf({playing(120), {song("a", 120, "2A"), song("b", 90, "8A")}}) == "a b");

    CHECK(orderOf({playing(120), {song("a", 120, "8A", -20), song("b", 120, "8A", -16)}}) == "b a");
    CHECK(orderOf({playing(120), {song("a", 120, "8A", -20), song("b", 90, "8A", -16)}}) == "a b");

    CHECK(orderOf({playing(120), {song("a", 120, "9A", -20), song("b", 120, "9A", -16)}}) == "b a");
    CHECK(orderOf({playing(120), {song("a", 120, "9A", -20), song("b", 120, "10A", -16)}}) == "a b");
}

TEST_CASE("Pinned songs stay, and the others arrange themselves around them", "[queueOrder]")
{
    const auto withPins = [](std::string_view pins) {
        Queue queue{playing(100), {song("a", 126), song("b", 100), song("c", 126), song("d", 100), song("e", 126)}};
        for (auto &next : queue.songs)
            next.pinned = pins.find(next.id) != std::string_view::npos;
        return orderOf(queue);
    };
    CHECK(withPins("") == "b d a c e");
    CHECK(withPins("a") == "a c e b d");
    CHECK(withPins("c") == "b d c a e");
    CHECK(withPins("d") == "a c e d b");
    CHECK(withPins("e") == "b d a c e");
    CHECK(withPins("bd") == "a b c d e");
}

TEST_CASE("The place of a pinned song is how many songs play before it", "[queueOrder]")
{
    // It gets smaller when one of those plays or is removed. Nothing that the app does changes it.
    Queue queue{playing(100),
                {song("a", 128), song("b", 100), song("c", 126), song("pin", 90, "8A", -12, true), song("e", 127)}};
    const auto place = [&] {
        queue = ordered(queue);
        return std::ranges::find(queue.songs, "pin", &QueuedSong::id) - queue.songs.begin();
    };
    CHECK(place() == 3);
    queue.songs.push_back(song("new", 100)); // It goes before the pin, and another song goes after.
    CHECK(place() == 3);
    queue = advanced(queue);
    CHECK(place() == 2);
    queue.songs.erase(queue.songs.begin());
    --queue.seen;
    CHECK(place() == 1);
    queue.songs.pop_back();
    --queue.seen;
    CHECK(place() == 1);
}

TEST_CASE("Songs without analysis wait at the end, and those without a beat stay out of the groups", "[queueOrder]")
{
    const QueuedSong first{"first", {}, false}, second{"second", {}, false}, fixed{"fixed", {}, true};
    const auto order = orderQueue({playing(120), {first, fixed, song("a", 90), second, song("b", 120)}});
    CHECK(ids(order) == "b fixed a first second");
    CHECK(order[1].reason.place == Place::Pinned);
    CHECK(order[2].reason.meeting == Meeting::Unknown);
    CHECK(order[3].reason.place == Place::WaitingForAnalysis);

    CHECK(orderOf({playing(120), {song("a", 120), song("none", 0), song("b", 120), song("c", 120)}}) == "a b c none");
    // Between two groups it costs the same as at the end, and nobody hears the jump in speed.
    CHECK(orderOf({playing(120), {song("none", 0), song("a", 90), song("b", 120)}}) == "b none a");
}

TEST_CASE("Queues with little to choose", "[queueOrder]")
{
    CHECK(orderQueue({}).empty());
    CHECK(orderQueue({playing(120), {}}).empty());
    CHECK(orderOf({{}, {song("a", 120)}}) == "a");
    CHECK(orderOf({playing(90), {song("a", 120)}}) == "a");
    // All equal: the order of arrival. All far apart: the shortest jumps.
    CHECK(orderOf({{}, {song("c", 120), song("a", 120), song("d", 120), song("b", 120)}}) == "c a d b");
    CHECK(orderOf({playing(75), {song("a", 122), song("b", 88), song("c", 103)}}) == "b c a");

    // The same music twice: as far apart as the queue allows.
    auto again = song("again", 120);
    again.traits = song("a", 120).traits;
    CHECK(orderOf({{}, {song("a", 120), again, song("b", 120), song("c", 120), song("d", 120)}}) == "a b c d again");
    CHECK(orderOf({PlayingSong{again.traits, {}}, {again, song("b", 120), song("c", 120)}}) == "b c again");
    CHECK(orderOf({PlayingSong{again.traits, {}}, {again}}) == "again");
}

TEST_CASE("A queue of ten different songs", "[queueOrder]")
{
    // The reference example. If tuning a weight changes it, the project owner should hear the new order.
    Queue queue{{},
                {song("A", 124, "8A", -12), song("B", 92, "5A", -17), song("C", 126, "9A", -10),
                 song("D", 95, "4A", -15), song("E", 148, "3B", -9), song("F", 122, "8B", -13),
                 song("G", 90, "12B", -16), song("H", 128, "2A", -9), song("I", 0, "8A", -20),
                 song("J", 62, "7A", -14)}};
    queue = ordered(queue);
    CHECK(orderOf(queue) == "B D G I J F A C H E");
    // A song that arrives finds its place, and the others stay in the order that the person was seeing.
    queue.songs.push_back(song("new", 125, "8A", -11));
    CHECK(orderOf(queue) == "B D G I J new F A C H E");
}

TEST_CASE("Each song says why it comes after the one before", "[queueOrder]")
{
    const auto order =
        orderQueue({{},
                    {song("a", 120, "8A", -16), song("b", 125, "9A", -14), song("c", 124, "3B", -15, true),
                     song("d", 90, "", -10, true), song("e", 0, "1A", -9, true)}});
    REQUIRE(ids(order) == "a b c d e");
    CHECK(order[0].reason.place == Place::Chosen);
    CHECK(order[0].reason.meeting == Meeting::Opening);
    CHECK_FALSE(order[0].reason.speed);
    CHECK_FALSE(order[0].reason.energyChangeDb);

    CHECK(order[1].reason.meeting == Meeting::Together);
    CHECK_THAT(order[1].reason.speed.value(), WithinAbs(0.96, 1e-9));
    CHECK(order[1].reason.key == KeyMatch::Compatible);
    CHECK_THAT(order[1].reason.energyChangeDb.value(), WithinAbs(2, 1e-9));
    CHECK(order[1].groupBpm == 120);

    CHECK(order[2].reason.place == Place::Pinned);
    CHECK(order[2].reason.key == KeyMatch::Clashing);
    CHECK_THAT(order[2].reason.energyChangeDb.value(), WithinAbs(-1, 1e-9));

    CHECK(order[3].reason.meeting == Meeting::Fade);
    CHECK_THAT(order[3].reason.speed.value(), WithinAbs(120.0 / 90, 1e-9));
    CHECK(order[3].reason.key == KeyMatch::Unknown);
    CHECK(order[3].groupBpm == 90);

    CHECK(order[4].reason.meeting == Meeting::ShortCrossfade);
    CHECK_FALSE(order[4].reason.speed);
    CHECK_FALSE(order[4].groupBpm);
}

TEST_CASE("Any queue keeps its songs, its pins and the limit of 6%", "[queueOrder]")
{
    std::mt19937 random(19);
    int sameAfterArrival = 0, sameAfterPlaying = 0;
    for (int run = 0; run < 100; ++run)
    {
        CAPTURE(run);
        const auto queue = randomQueue(random, run % 20 + 1);
        const auto order = orderQueue(queue);
        const auto seen = ordered(queue);
        REQUIRE(order.size() == queue.songs.size());
        auto before = queue.songs, after = seen.songs;
        std::ranges::sort(before, {}, &QueuedSong::id);
        std::ranges::sort(after, {}, &QueuedSong::id);
        CHECK(std::ranges::equal(before, after, {}, &QueuedSong::id, &QueuedSong::id));

        const auto steps = groupsOf(seen);
        bool waiting = false;
        for (std::size_t i = 0; i < order.size(); ++i)
        {
            CAPTURE(i, order[i].id);
            if (queue.songs[i].pinned)
                CHECK(order[i].id == queue.songs[i].id);
            else
            {
                CHECK((!waiting || !seen.songs[i].traits));
                waiting = !seen.songs[i].traits;
            }
            CHECK((order[i].reason.meeting == Meeting::Together) == steps[i].together);
            CHECK(order[i].groupBpm == steps[i].groupBpm);
        }

        CHECK(orderOf(seen) == ids(order));
        sameAfterPlaying += order[0].id + " " + orderOf(advanced(seen)) == ids(order) || order.size() == 1;
        auto more = seen;
        more.songs.push_back(song("new", between(random, 60, 190)));
        CHECK(orderOf(ordered(more)) == orderOf(more));
        // Around a pinned song one of the others has to jump over it, so only the free ones are compared.
        auto others = orderQueue(more), same = order;
        std::erase_if(others, [](const auto &song) { return song.id == "new" || song.reason.place == Place::Pinned; });
        std::erase_if(same, [](const auto &song) { return song.reason.place == Place::Pinned; });
        sameAfterArrival += ids(others) == ids(same);
    }
    // The queue that the person sees rarely gets a reason to change.
    CAPTURE(sameAfterArrival, sameAfterPlaying);
    CHECK(sameAfterPlaying >= 95);
    CHECK(sameAfterArrival >= 75);
}

TEST_CASE("Every machine finds the same order", "[queueOrder]")
{
    // A checksum (FNV-1a) of the orders of large queues. It changes with the weights and with the search: then copy the
    // new one from the failure. What matters is that Windows and Linux agree on it.
    std::mt19937 random(34);
    std::uint64_t checksum = 14695981039346656037U;
    for (int size = 21; size <= 60; ++size)
        for (const unsigned char letter : orderOf(randomQueue(random, size)) + "\n")
            checksum = (checksum ^ letter) * 1099511628211U;
    CHECK(checksum == 11190163838403978499U);
}

TEST_CASE("Small queues have as few passages between groups as possible", "[queueOrder]")
{
    std::mt19937 random(71);
    int extra = 0;
    for (int run = 0; run < 100; ++run)
    {
        CAPTURE(run);
        Queue queue;
        for (int i = 0; i < 6; ++i)
        {
            const double bpm = random() % 10 == 0 ? 0 : between(random, 60, 190);
            const double energy = between(random, -22, -8);
            queue.songs.push_back(song(std::to_string(i), bpm, "8A", energy, random() % 10 == 0));
        }
        const int found = passages(ordered(queue));
        std::vector<std::size_t> free;
        for (std::size_t i = 0; i < queue.songs.size(); ++i)
            if (!queue.songs[i].pinned)
                free.push_back(i);
        int fewest = found;
        auto trial = queue;
        for (auto songs = free; std::ranges::next_permutation(songs).found;)
        {
            for (std::size_t i = 0; i < free.size(); ++i)
                trial.songs[free[i]] = queue.songs[songs[i]];
            fewest = std::min(fewest, passages(trial));
        }
        extra += found - fewest;
    }
    // It is a search, so it may miss one now and then.
    CHECK(extra <= 3);
}

TEST_CASE("The order expects the transition that planTransition makes", "[queueOrder]")
{
    // Beats in steps of 20 ms, like the model marks them, on the real grid.
    const auto analyzed = [](std::vector<double> seconds, std::size_t beatsPerBar) {
        constexpr int rate = 48000;
        AudioAnalysis analysis{.sampleRate = rate, .durationSamples = std::llround((seconds.back() + 0.5) * rate)};
        auto &beats = analysis.beats;
        for (std::size_t i = 0; i < seconds.size(); ++i)
        {
            beats.beats.push_back(std::llround(seconds[i] * 50) * (rate / 50));
            if (i % beatsPerBar == 0)
                beats.downbeats.push_back(beats.beats.back());
        }
        beats.bpm = 60 * static_cast<double>(seconds.size() - 1) / (seconds.back() - seconds.front());
        for (std::int64_t start = 0; start < analysis.durationSamples; start += rate / 2)
            analysis.keyEnergy.energy.push_back({start, -15});
        analysis.grid = deejai::media::buildBeatGrid(beats, analysis.keyEnergy.energy, analysis.durationSamples, rate);
        return analysis;
    };
    const auto steady = [](double bpm) {
        std::vector<double> seconds;
        for (int i = 0; i < 96; ++i)
            seconds.push_back(0.25 + i * 60 / bpm);
        return seconds;
    };
    std::vector<AudioAnalysis> songs;
    for (const double bpm : {50.0, 62.0, 90.0, 100.0, 114.0, 124.0, 126.0, 128.0, 148.0, 200.0})
        songs.push_back(analyzed(steady(bpm), 4));
    songs.push_back(analyzed(steady(120), 3));
    auto changing = steady(120), irregular = steady(110);
    for (std::size_t i = 48; i < changing.size(); ++i)
        changing[i] = changing[47] + static_cast<double>(i - 47) * 60 / 90;
    for (std::size_t i = 1; i < irregular.size(); i += 2)
        irregular[i] += 0.2;
    songs.push_back(analyzed(changing, 4));
    songs.push_back(analyzed(irregular, 4));

    // The song that plays may be stretched to the speed of its group, and be at half or double that speed. In a group
    // of 120 BPM, one of 126 meets one of 114, which is too far from it at the original speed.
    int kinds[3] = {};
    for (const double playingSpeed : {1.0, 120.0 / 126, 1.05})
        for (const double octave : {1.0, 0.5, 2.0})
            for (std::size_t i = 0; i < songs.size(); ++i)
                for (std::size_t j = 0; j < songs.size(); ++j)
                {
                    CAPTURE(playingSpeed, octave, i, j);
                    const auto plan = planTransition(songs[i], songs[j], {}, playingSpeed);
                    PlayingSong before{describeSong(songs[i]), {}};
                    if (before.traits->bpm && (playingSpeed != 1 || octave != 1))
                        before.groupBpm = *before.traits->bpm * playingSpeed * octave;
                    const auto reason = orderQueue({before, {{"next", describeSong(songs[j]), false}}}).front().reason;
                    ++kinds[plan.index()];
                    constexpr Meeting expected[] = {Meeting::Together, Meeting::Fade, Meeting::ShortCrossfade};
                    CHECK(reason.meeting == expected[plan.index()]);
                    if (const auto *aligned = std::get_if<AlignedTransition>(&plan))
                        CHECK_THAT(reason.speed.value_or(0), WithinAbs(aligned->incomingSpeed, 0.005));
                    if (const auto *fade = std::get_if<FadeTransition>(&plan))
                        CHECK_THAT(reason.speed.value_or(0), WithinAbs(fade->neededSpeed, 0.005));
                }
    CHECK(std::ranges::min(kinds) > 100);
    const auto next = [&](std::optional<double> groupBpm) {
        return orderQueue({PlayingSong{song("playing", 126).traits, groupBpm}, {song("next", 114)}}).front();
    };
    CHECK(next(120).reason.meeting == Meeting::Together);
    CHECK(next(120).groupBpm == 120);
    CHECK(next({}).reason.meeting == Meeting::Fade);
}

TEST_CASE("The description of a music comes from its analysis", "[queueOrder]")
{
    AudioAnalysis analysis;
    analysis.audioSha256 = "abc";
    analysis.keyEnergy.key = keyOf("8A");
    CHECK(describeSong(analysis).energyDbfs == -120);
    // The average is of power, not of decibels, and silence around the music does not count.
    for (const double dbfs : {-90, -10, -20, -10, -20, -120})
        analysis.keyEnergy.energy.push_back({0, dbfs});
    const auto traits = describeSong(analysis);
    CHECK_THAT(traits.energyDbfs, WithinAbs(-12.6, 0.01));
    CHECK(traits.audioSha256 == "abc");
    CHECK(traits.key == keyOf("8A"));
    CHECK_FALSE(traits.bpm);
}

TEST_CASE("Two hundred songs are ordered in less than 100 ms", "[queueOrderPerformance]")
{
    for (const unsigned seed : {1U, 2U, 3U})
    {
        std::mt19937 random(seed);
        const auto queue = randomQueue(random, 200);
        // The best of three, because other programs also use the machine.
        double best = 1e9;
        for (int run = 0; run < 3; ++run)
        {
            const auto start = std::chrono::steady_clock::now();
            REQUIRE(orderQueue(queue).size() == 200);
            const std::chrono::duration<double, std::milli> time = std::chrono::steady_clock::now() - start;
            best = std::min(best, time.count());
        }
        CAPTURE(seed);
        CHECK(best < 100);
    }
}
