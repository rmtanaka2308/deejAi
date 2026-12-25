#include "QueueOrder.h"

#include "Transition.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <span>
#include <utility>

namespace deejai::mix
{
namespace
{
// Costs are whole thousandths. Their sums are exact, so every machine finds the same order, and two orders that are
// equally good cost exactly the same.
using Cost = std::int64_t;
constexpr std::int32_t kNever = 1'000'000'000; // The sum of two still fits.

constexpr double kFarthestJump = 0.5; // In octaves, because half and double tempo count as equal.
constexpr double kSilenceDbfs = -60;

// How hard the search tries. More finds slightly better orders and takes longer.
constexpr std::size_t kTrySongs = 400;  // Other orders to start from: kTrySongs / songs.
constexpr int kTrySweeps = 2;           // Over each start, before going on with the best one only.
constexpr std::size_t kLongestTurn = 8; // Songs in a row that may play backwards.

std::int32_t units(double cost)
{
    return static_cast<std::int32_t>(std::lround(cost * 1000));
}

// How many times faster than the original a song must play to follow a tempo: the closest to 1 after halving or
// doubling it up to so many times.
double speedToFollow(double tempo, double bpm, int octaves)
{
    double speed = tempo / bpm;
    for (; octaves > 0 && speed * speed > 2; --octaves)
        speed /= 2;
    for (; octaves > 0 && speed * speed < 0.5; --octaves)
        speed *= 2;
    return speed;
}

// Any number of octaves from its leader. That two songs in a row are at most one apart is a matter of the pair.
double speedInGroup(double groupBpm, double bpm)
{
    return speedToFollow(groupBpm, bpm, 10);
}

KeyMatch matchKeys(const SongTraits &before, const SongTraits &song)
{
    if (!before.key || !song.key)
        return KeyMatch::Unknown;
    return media::keysCompatible(*before.key, *song.key) ? KeyMatch::Compatible : KeyMatch::Clashing;
}

// Looks for the cheapest order by moving songs until no move is worth it. A song is its index in queue.songs. Two more
// indices stand for what comes before the queue: the song that plays, or nothing.
class Search
{
  public:
    Search(const Queue &queue, const OrderWeights &weights);
    std::vector<OrderedSong> run();
    std::optional<NextSuggestion> suggest();

  private:
    using Songs = std::vector<std::size_t>;
    // An order of the whole queue. Index i of the other two is the state before place i.
    struct Order
    {
        Songs songs;
        std::vector<Cost> cost; // Of the places so far, without the repeated songs.
        Songs leader;           // The song that gives the speed of the group.
    };

    void addPair(const SongTraits *from, const SongTraits *to, bool opening);
    void addToGroup(double group, double bpm);
    double dropCost(double drop) const;
    Cost repeatCost(const Songs &songs) const;
    Cost moveCost(const Songs &songs) const;
    Cost step(std::size_t before, std::size_t song, std::size_t &leader) const;
    void measure(const Songs &order, Order &result, std::span<const std::size_t> hidden = {}) const;
    Cost splice(const Order &start, const Order &end, std::size_t from, std::size_t to, Cost bound) const;
    void set(const Songs &order);
    Cost setExactly(const Songs &songs);
    bool move(std::size_t from, std::size_t length);
    bool turn(std::size_t from);
    void improve(int sweeps);
    std::vector<Songs> otherOrders() const;
    std::vector<OrderedSong> result() const;

    const Queue &queue;
    const OrderWeights &weights;
    const std::size_t count, playing, nothing, first;
    std::vector<const SongTraits *> traits;
    std::vector<double> groupBpm; // Of the group that a song would lead. Zero without a reliable beat.
    double weakest = 0;
    // Tables of [before or leader][song]. A song after another, when they play together or not.
    std::vector<std::int32_t> together, apart;
    // A song that joins the group of a leader, or that ends it because it does not fit.
    std::vector<std::int32_t> joins, ends;
    std::vector<bool> repeated;
    std::vector<bool> seen; // By the person, and free to move.
    // The songs that can move, in the order of now, and the places that they fill.
    Songs free, places;
    Order current;
    Cost total = 0;
    // Whether it matters what the person already sees and, between equal costs, which song arrived first.
    bool fromArrival = true;
    // Only used by move, here to not allocate each time.
    Order passed;
    Songs trial;
};

Search::Search(const Queue &q, const OrderWeights &w)
    : queue(q), weights(w), count(q.songs.size()), playing(count), nothing(count + 1),
      first(q.playing ? playing : nothing)
{
    for (const auto &song : queue.songs)
        traits.push_back(song.traits ? &*song.traits : nullptr);
    traits.push_back(queue.playing && queue.playing->traits ? &*queue.playing->traits : nullptr);
    traits.push_back(nullptr);
    for (const auto *song : traits)
    {
        groupBpm.push_back(song ? song->bpm.value_or(0) : 0);
        weakest = std::min(weakest, song ? song->energyDbfs : 0);
    }
    if (groupBpm[playing] > 0)
        groupBpm[playing] = queue.playing->groupBpm.value_or(groupBpm[playing]);

    Songs waiting;
    for (std::size_t song = 0; song < count; ++song)
    {
        current.songs.push_back(song);
        repeated.push_back(std::ranges::any_of(traits, [&](const SongTraits *other) {
            return traits[song] && other && other != traits[song] && other->audioSha256 == traits[song]->audioSha256;
        }));
        seen.push_back(song < queue.seen && traits[song] && !queue.songs[song].pinned);
        if (queue.songs[song].pinned)
            continue;
        places.push_back(song);
        (traits[song] ? free : waiting).push_back(song);
    }
    for (std::size_t i = 0; i < waiting.size(); ++i)
        current.songs[places[free.size() + i]] = waiting[i];

    for (std::size_t before = 0; before < count + 2; ++before)
        for (std::size_t song = 0; song < count; ++song)
        {
            addPair(traits[before], traits[song], before == nothing);
            addToGroup(groupBpm[before], groupBpm[song]);
        }
}

void Search::addPair(const SongTraits *from, const SongTraits *to, bool opening)
{
    double pair = 0, change = opening && to ? 0 : weights.groupChange, key = 0;
    bool canMeet = false;
    if (opening && to)
        pair = dropCost(to->energyDbfs - weakest);
    else if (from && to)
    {
        const auto match = matchKeys(*from, *to);
        key = match == KeyMatch::Clashing ? weights.keyClash : match == KeyMatch::Unknown ? weights.keyUnknown : 0;
        pair = dropCost(from->energyDbfs - to->energyDbfs);
        if (from->bpm && to->bpm)
        {
            // As in planTransition, four times the tempo is not the same tempo, even if both songs fit the group.
            // Inside a group the others are at most 2.3 times apart and those at least 3.5.
            const double ratio = *to->bpm / *from->bpm;
            canMeet = ratio < 3 && ratio > 1.0 / 3;
        }
        else
            change += key;
    }
    together.push_back(canMeet ? units(pair + key) : kNever);
    apart.push_back(units(pair + change));
}

void Search::addToGroup(double group, double bpm)
{
    const bool hasBeat = group > 0 && bpm > 0;
    const double speed = hasBeat ? speedInGroup(group, bpm) : 1;
    const double stretch = (speed - 1) / (kMaxSpeed - 1);
    const double jump = std::min(1.0, std::abs(std::log2(speed)) / kFarthestJump);
    const bool fits = hasBeat && speed >= kMinSpeed && speed <= kMaxSpeed;
    joins.push_back(fits ? units(weights.stretch * stretch * stretch) : kNever);
    ends.push_back(units(weights.speedJump * jump));
}

double Search::dropCost(double drop) const
{
    const double sharp = std::max(0.0, drop - weights.sharpDropDb);
    const double felt = std::max(0.0, drop) + (weights.sharpDropFactor - 1) * sharp;
    return std::min(weights.maxDrop, weights.dropPerDb * felt);
}

Cost Search::repeatCost(const Songs &songs) const
{
    Cost cost = 0;
    for (std::size_t place = 0; place < count; ++place)
    {
        if (!repeated[songs[place]])
            continue;
        const auto &music = traits[songs[place]]->audioSha256;
        for (int between = 0; between < weights.repeatGap; ++between)
        {
            const auto distance = static_cast<std::size_t>(between) + 1;
            const auto *other = distance <= place ? traits[songs[place - distance]] : traits[playing];
            if (other && other->audioSha256 == music)
            {
                cost += units(weights.repeat * (1 - static_cast<double>(between) / weights.repeatGap));
                break;
            }
            if (distance > place)
                break;
        }
    }
    return cost;
}

// Of all the songs that left the order that the person sees: all but the longest part still in that order.
Cost Search::moveCost(const Songs &songs) const
{
    Songs kept;
    Cost left = 0;
    for (const auto song : songs)
    {
        if (!seen[song])
            continue;
        if (kept.empty() || kept.back() < song)
        {
            kept.push_back(song);
            continue;
        }
        *std::ranges::lower_bound(kept, song) = song;
        ++left;
    }
    return left * units(weights.moveCost);
}

Cost Search::step(std::size_t before, std::size_t song, std::size_t &leader) const
{
    const auto pair = before * count + song, group = leader * count + song;
    if (const auto cost = together[pair] + joins[group]; cost < kNever)
        return cost;
    leader = song;
    return apart[pair] + ends[group];
}

// The places that no song of the order fills stay as they are. The hidden songs cost nothing and lead no group.
void Search::measure(const Songs &order, Order &result, std::span<const std::size_t> hidden) const
{
    result.songs = current.songs;
    result.cost.resize(count + 1);
    result.leader.resize(count + 1);
    result.cost[0] = 0;
    result.leader[0] = first;
    for (std::size_t i = 0; i < order.size(); ++i)
        result.songs[places[i]] = order[i];
    auto before = first, leader = first;
    for (std::size_t place = 0; place < count; ++place)
    {
        const auto song = result.songs[place];
        const bool counts = std::ranges::find(hidden, song) == hidden.end();
        result.cost[place + 1] = result.cost[place] + (counts ? step(before, song, leader) : 0);
        result.leader[place + 1] = leader;
        before = counts ? song : before;
    }
}

// Cost of trial, which is equal to start before the place from, and to end after the place to. It stops as soon as the
// group is the same as in end. When the cost cannot stay under the bound it returns the bound.
Cost Search::splice(const Order &start, const Order &end, std::size_t from, std::size_t to, Cost bound) const
{
    Cost cost = start.cost[from];
    auto leader = start.leader[from];
    auto before = from > 0 ? trial[from - 1] : first;
    for (auto place = from; place < count; ++place)
    {
        const auto song = trial[place];
        cost += step(before, song, leader);
        before = song;
        // The song after the last one has another song before it, so it counts too.
        if (place <= to)
            continue;
        if (leader == end.leader[place + 1])
        {
            cost += end.cost[count] - end.cost[place + 1];
            break;
        }
        // A song that followed another now leads. One more group is almost never worth it, and following it to the end
        // of the queue takes most of the time.
        if (leader == song || cost >= bound)
            return bound;
    }
    if (cost < bound)
        cost += repeatCost(trial) + (fromArrival ? moveCost(trial) : 0);
    return std::min(cost, bound);
}

void Search::set(const Songs &order)
{
    free = order;
    measure(free, current);
    total = current.cost[count] + repeatCost(current.songs) + (fromArrival ? moveCost(free) : 0);
}

// The whole queue exactly in this order, pinned and waiting songs included. Returns its cost, without what the person
// already sees.
Cost Search::setExactly(const Songs &songs)
{
    current.songs = songs;
    measure({}, current);
    return current.cost[count] + repeatCost(current.songs);
}

// Moves the songs of free[from, from + length) together to where the queue costs the least.
bool Search::move(std::size_t from, std::size_t length)
{
    const auto moved = [&](std::size_t to) {
        auto order = free;
        const auto at = [&](std::size_t i) { return order.begin() + static_cast<std::ptrdiff_t>(i); };
        if (to > from)
            std::rotate(at(from), at(from + length), at(to + length));
        else
            std::rotate(at(to), at(from), at(from + length));
        return order;
    };
    // The cost and, between equal costs, how many more pairs of songs are out of the order of arrival.
    using Value = std::pair<Cost, std::int64_t>;
    Value best{total, 0};
    auto bestTo = from;
    for (const bool later : {true, false})
    {
        const auto farthest = later ? free.size() - length : 0;
        if (from == farthest)
            continue;
        measure(moved(farthest), passed, std::span(free).subspan(from, length));
        trial = current.songs;
        std::int64_t pairs = 0;
        for (auto to = from; to != farthest;)
        {
            // One step further: the next song on the way takes the place that they leave.
            const auto other = later ? to + length : to - 1;
            trial[places[later ? to : other + length]] = free[other];
            to = later ? to + 1 : to - 1;
            for (std::size_t i = 0; i < length; ++i)
            {
                trial[places[to + i]] = free[from + i];
                if (fromArrival)
                    pairs += later == (free[other] < free[from + i]) ? -1 : 1;
            }
            const auto &start = later ? passed : current, &end = later ? current : passed;
            const Value value{splice(start, end, places[to], places[to + length - 1], best.first + 1), pairs};
            if (value < best)
            {
                best = value;
                bestTo = to;
            }
        }
    }
    if (bestTo == from)
        return false;
    set(moved(bestTo));
    return true;
}

// Plays some songs in a row backwards, from this one on, if that costs less.
bool Search::turn(std::size_t from)
{
    trial = current.songs;
    for (auto to = from + 1; to < std::min(free.size(), from + kLongestTurn); ++to)
    {
        for (auto i = from; i <= to; ++i)
            trial[places[i]] = free[from + to - i];
        if (splice(current, current, places[from], places[to], total) == total)
            continue;
        auto order = free;
        const auto start = order.begin() + static_cast<std::ptrdiff_t>(from);
        std::reverse(start, start + static_cast<std::ptrdiff_t>(to - from + 1));
        set(order);
        return true;
    }
    return false;
}

// Tries each song, each group and each turn, until nothing changes or for this many sweeps.
void Search::improve(int sweeps)
{
    for (bool changed = true; changed && sweeps > 0; --sweeps)
    {
        changed = false;
        // From the end of the queue, so that a song that just arrived finds its place before the others move.
        for (auto i = free.size(); i-- > 0;)
            changed = move(i, 1) || changed;
        for (std::size_t start = 0, end = 0; start < free.size(); start = end)
        {
            while (++end < free.size() && current.leader[places[end] + 1] == free[start])
                ;
            if (end - start > 1)
                changed = move(start, end - start) || changed;
        }
        for (std::size_t i = 0; i < free.size(); ++i)
            changed = turn(i) || changed;
    }
}

// The songs by speed, starting at any of them and going up or down: the cheapest of these orders. They do not depend on
// the order of now, so a queue that is already in order never finds a reason to change.
std::vector<Search::Songs> Search::otherOrders() const
{
    auto songs = free;
    std::ranges::sort(songs, {}, [&](std::size_t song) { return queue.songs[song].id; });
    const auto withoutBeat = std::ranges::stable_partition(songs, [&](std::size_t song) { return groupBpm[song] > 0; });
    const auto size = songs.size() - withoutBeat.size();
    const auto by = [&](std::size_t i) { return songs.begin() + static_cast<std::ptrdiff_t>(i); };
    // From 0.5 to 1, and equal for songs that are octaves apart.
    std::ranges::stable_sort(songs.begin(), by(size), {}, [&](std::size_t song) {
        int octave = 0;
        return std::frexp(groupBpm[song], &octave);
    });

    std::vector<Songs> orders;
    std::vector<std::pair<Cost, std::size_t>> cheapest;
    Order order;
    for (std::size_t i = 0; i < 2 * size; ++i)
    {
        if (i == size)
            std::reverse(songs.begin(), by(size));
        orders.push_back(songs);
        measure(songs, order);
        cheapest.emplace_back(order.cost[count], i);
        std::rotate(songs.begin(), by(1), by(size));
    }
    std::ranges::sort(cheapest);
    cheapest.resize(std::min(cheapest.size(), std::max<std::size_t>(1, kTrySongs / std::max<std::size_t>(1, size))));
    std::vector<Songs> chosen;
    for (const auto &[cost, i] : cheapest)
        chosen.push_back(std::move(orders[i]));
    return chosen;
}

std::vector<OrderedSong> Search::run()
{
    set(Songs(free));
    // An order that nobody has seen yet is just one more, and a bad one to start from.
    improve(queue.seen > 0 ? kTrySweeps : 0);
    auto best = free;
    auto bestCost = total;
    // The others do not start from what the person sees, so they pay for all the difference at the end.
    fromArrival = false;
    for (const auto &order : otherOrders())
    {
        set(order);
        improve(kTrySweeps);
        if (const auto cost = total + moveCost(free); cost < bestCost)
        {
            best = free;
            bestCost = cost;
        }
    }
    fromArrival = true;
    set(best);
    improve(std::numeric_limits<int>::max());
    return result();
}

std::optional<NextSuggestion> Search::suggest()
{
    Songs best;
    for (std::size_t song = 0; song < count; ++song)
        best.push_back(song);
    const auto now = best;
    // One unit above, because a gain of exactly moveCost is enough.
    auto bestCost = setExactly(now) - units(weights.moveCost) + 1;
    bool found = false;
    for (std::size_t song = 1; song < count; ++song)
    {
        if (!traits[song] || queue.songs[song].pinned)
            continue;
        auto songs = now;
        const auto from = songs.begin() + static_cast<std::ptrdiff_t>(song);
        std::rotate(songs.begin(), from, from + 1);
        if (const auto cost = setExactly(songs); cost < bestCost)
        {
            best = std::move(songs);
            bestCost = cost;
            found = true;
        }
    }
    if (!found)
        return std::nullopt;
    setExactly(best);
    auto next = result().front();
    return NextSuggestion{std::move(next.id), next.reason};
}

std::vector<OrderedSong> Search::result() const
{
    std::vector<OrderedSong> order;
    auto before = first;
    for (std::size_t place = 0; place < count; ++place)
    {
        const auto song = current.songs[place];
        const auto group = current.leader[place], newGroup = current.leader[place + 1];
        const auto *from = traits[before], *to = traits[song];
        OrderedSong next{queue.songs[song].id, {}, {}};
        if (groupBpm[newGroup] > 0)
            next.groupBpm = groupBpm[newGroup];
        auto &reason = next.reason;
        reason.place = queue.songs[song].pinned ? Place::Pinned : to ? Place::Chosen : Place::WaitingForAnalysis;
        if (before == nothing)
            reason.meeting = Meeting::Opening;
        else if (from && to)
        {
            reason.key = matchKeys(*from, *to);
            reason.energyChangeDb = to->energyDbfs - from->energyDbfs;
            reason.meeting = Meeting::ShortCrossfade;
            if (from->bpm && to->bpm)
            {
                reason.meeting = newGroup == group ? Meeting::Together : Meeting::Fade;
                // It follows the song before as it is heard, which may be octaves away from the leader.
                const double heardBpm = *from->bpm * speedInGroup(groupBpm[group], *from->bpm);
                reason.speed = speedToFollow(heardBpm, *to->bpm, 1);
            }
        }
        order.push_back(std::move(next));
        before = song;
    }
    return order;
}
} // namespace

SongTraits describeSong(const media::AudioAnalysis &analysis)
{
    const auto &grid = analysis.grid;
    const auto pattern = grid.confidence.pattern;
    const bool reliable = pattern == media::BeatPattern::Steady || pattern == media::BeatPattern::LongGap;
    SongTraits traits{.audioSha256 = analysis.audioSha256, .key = analysis.keyEnergy.key};
    if (reliable && grid.beatsPerBar == 4 && analysis.beats.bpm > 0)
        traits.bpm = analysis.beats.bpm;
    double power = 0;
    int windows = 0;
    for (const auto &window : analysis.keyEnergy.energy)
        if (window.rmsDbfs > kSilenceDbfs)
        {
            power += std::pow(10, window.rmsDbfs / 10);
            ++windows;
        }
    if (windows > 0)
        traits.energyDbfs = 10 * std::log10(power / windows);
    return traits;
}

std::vector<OrderedSong> orderQueue(const Queue &queue, const OrderWeights &weights)
{
    return Search(queue, weights).run();
}

std::optional<NextSuggestion> suggestNext(const Queue &queue, const OrderWeights &weights)
{
    return Search(queue, weights).suggest();
}
} // namespace deejai::mix
