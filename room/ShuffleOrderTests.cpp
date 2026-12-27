#include "ShuffleOrder.h"

#include <algorithm>
#include <catch2/catch_test_macros.hpp>
#include <string>
#include <string_view>

namespace
{
using namespace deejai;
using namespace deejai::room;
using Queue = std::vector<QueueEntry>;

Queue songs(std::string_view names)
{
    Queue queue;
    for (char name : names)
        queue.push_back({generateId(), std::string(1, name)});
    return queue;
}

std::string namesOf(const Queue &queue)
{
    std::string names;
    for (const auto &entry : queue)
        names += entry.fileName;
    return names;
}
} // namespace

TEST_CASE("A seed fixes the order across platforms and queue sizes", "[shuffle]")
{
    CHECK(shuffleOrder({}, 0, 42).empty());
    const auto one = songs("a");
    CHECK(shuffleOrder(one, 0, 42) == one);
    // Descending Fisher-Yates with mt19937_64 and explicit remainder: indices 0, 4, 2, 0, 1.
    CHECK(namesOf(shuffleOrder(songs("abcdef"), 0, 42)) == "dbfcea");
    Queue full;
    for (int i = 0; i < 100; ++i)
        full.push_back({generateId(), std::to_string(i)});
    const auto result = shuffleOrder(full, 0, 42);
    CHECK(result != full);
    CHECK(result == shuffleOrder(full, 0, 42));
    CHECK(std::ranges::is_permutation(result, full));

    for (auto &entry : full)
        entry.fileName = "same";
    full.back().fileName = "other";
    const auto crowded = shuffleOrder(full, 0, 42);
    REQUIRE(std::ranges::is_permutation(crowded, full));
    CHECK(crowded.front().fileName == "same");
    CHECK(crowded.back().fileName == "same");
}

TEST_CASE("Played songs, current, imminent, fixed and both sides of a chosen transition stay put", "[shuffle]")
{
    auto queue = songs("abcdefghi");
    queue[4].fixed = true;
    queue[7].chosenTransition = ChosenTransition{TransitionType::Cut, 0, queue[6].id};
    auto expected = queue;
    // Only d, f and i can move.
    expected[3] = queue[5];
    expected[5] = queue[8];
    expected[8] = queue[3];
    CHECK(shuffleOrder(queue, 3, 42) == expected);

    auto apart = songs("abcdef");
    apart[2].chosenTransition = ChosenTransition{TransitionType::Cut, 0, apart[5].id};
    CHECK(namesOf(shuffleOrder(apart, 0, 42)) == "dbfcea");
}

TEST_CASE("A repeated song is separated when possible without sacrificing entries or pins", "[shuffle]")
{
    auto queue = songs("aaabb");
    queue[0].mediaId = queue[1].mediaId = queue[2].mediaId = generateId();
    queue[3].mediaId = queue[4].mediaId = generateId();
    queue[2].fixed = true;
    const auto result = shuffleOrder(queue, 1, 42);
    REQUIRE(std::ranges::is_permutation(result, queue));
    CHECK(result[0] == queue[0]);
    CHECK(result[2] == queue[2]);
    CHECK(namesOf(result) == "ababa");

    // With only one separator, one repeat is unavoidable. Keep all entries and avoid the second repeat.
    const auto unread = songs("aaab");
    const auto best = shuffleOrder(unread, 1, 42);
    REQUIRE(std::ranges::is_permutation(best, unread));
    CHECK(best.front() == unread.front());
    CHECK(namesOf(best) != "aaab");
}

TEST_CASE("A new song takes a random free place without reordering the other free songs", "[shuffle]")
{
    const auto incoming = songs("x").front();
    CHECK(insertShuffled({}, 0, incoming, 42) == Queue{incoming});
    auto queue = songs("abcdef");
    queue[2].fixed = true;
    queue[4].chosenTransition = ChosenTransition{TransitionType::Cut, 0, queue[3].id};
    auto expected = queue;
    expected.push_back(queue[5]);
    expected[5] = queue[1];
    expected[1] = incoming;
    // The three available places are before b, before f and at the end.
    CHECK(insertShuffled(queue, 1, incoming, 42) == expected);
    CHECK(namesOf(insertShuffled(queue, 1, incoming, 1)) == "abcdefx");
    auto partlyRead = songs("abc");
    partlyRead.back().mediaId = generateId();
    auto another = songs("c").front();
    CHECK(namesOf(insertShuffled(partlyRead, 1, another, 1)) == "acbc");
    another.mediaId = generateId();
    CHECK(namesOf(insertShuffled(partlyRead, 1, another, 1)) == "abcc");
    another.fileName = "d";
    another.mediaId = partlyRead.back().mediaId;
    CHECK(namesOf(insertShuffled(partlyRead, 1, another, 1)) == "adbc");
}

TEST_CASE("A song put back in the queue is not drawn next to itself, although its old entry was heard", "[shuffle]")
{
    // "a" was heard, came back in another entry and plays now. Another "a" is still to come.
    auto queue = songs("abaacdef");
    const auto media = generateId();
    for (const auto i : {0, 2, 3})
        queue[std::size_t(i)].mediaId = media;
    queue[2].replacesEntryId = queue[0].id;
    // Once more, now in the place of the one that plays.
    auto again = songs("a").front();
    again.mediaId = media;
    again.replacesEntryId = queue[2].id;
    const std::size_t keep = 3;
    for (std::uint64_t seed = 0; seed < 50; ++seed)
    {
        INFO("seed " << seed);
        const auto shuffled = shuffleOrder(queue, keep, seed);
        REQUIRE(std::ranges::is_permutation(shuffled, queue));
        REQUIRE(std::ranges::equal(shuffled.begin(), shuffled.begin() + 3, queue.begin(), queue.begin() + 3));
        REQUIRE(namesOf(shuffled).find("aa") == std::string::npos);
        const auto more = insertShuffled(shuffled, keep, again, seed);
        REQUIRE(std::ranges::find(more, again) != more.end());
        REQUIRE(namesOf(more).find("aa") == std::string::npos);
    }
}
