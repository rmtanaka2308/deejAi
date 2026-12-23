#include "QueueOrder.h"

#include "Transition.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>

namespace deejai::mix
{
namespace
{
constexpr float kNever = std::numeric_limits<float>::infinity();
constexpr double kSame = 1e-6;        // Costs closer than this are equal.
constexpr double kFarthestJump = 0.5; // In octaves, because half and double tempo count as equal.
constexpr double kSilenceDbfs = -60;

// How hard the search tries. More finds slightly better orders and takes longer.
constexpr std::size_t kSwapReach = 16;                 // Places between two songs that change places.
constexpr std::size_t kMostTries = 3, kTrySongs = 200; // Other orders to start from: kTrySongs / songs, up to this.

// How many times faster than the original a song plays in a group. Four times the tempo is not equal, as in
// planTransition.
double speedInGroup(double groupBpm, double bpm)
{
    return groupBpm / bpm * std::exp2(std::clamp(std::round(std::log2(bpm / groupBpm)), -1.0, 1.0));
}

bool playsTogether(double speed)
{
    return speed >= kMinSpeed && speed <= kMaxSpeed;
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

  private:
    using Songs = std::vector<std::size_t>;
    // Of a song right after another, when they play together or not.
    struct PairCost
    {
        float together = kNever, apart = 0;
    };
    // Of a song that joins a group, or that ends it because it does not fit.
    struct GroupCost
    {
        float join = kNever, end = 0;
    };
    // An order of the whole queue. Index i of the last three is the state before place i.
    struct Order
    {
        Songs songs;
        std::vector<double> cost;    // Of the places so far, without the repeated songs.
        Songs leader;                // The song that gives the speed of the group, or nothing.
        std::vector<double> atLeast; // Of the places from this one on, whatever group comes before them.
    };

    PairCost pairCost(std::size_t before, std::size_t song) const;
    GroupCost groupCost(std::size_t leader, std::size_t song) const;
    double dropCost(double drop) const;
    double repeatCost(const Songs &songs) const;
    double toll(std::size_t song) const;
    double step(std::size_t before, std::size_t song, std::size_t &leader) const;
    void measure(const Songs &order, Order &result) const;
    double splice(const Songs &songs, const Order &start, const Order &end, std::size_t first, std::size_t last,
                  double bound) const;
    void set(const Songs &order);
    bool move(std::size_t from, std::size_t length, bool tidy = false);
    bool swap(std::size_t from);
    bool moveGroups();
    void improve();
    std::vector<Songs> otherOrders() const;
    double moveCost() const;
    std::vector<OrderedSong> result() const;

    const Queue &queue;
    const OrderWeights &weights;
    const std::size_t count, playing, nothing;
    std::vector<const SongTraits *> traits;
    std::vector<double> groupBpm; // Of the group that a song would lead. Zero without a reliable beat.
    double weakest = 0;
    std::vector<PairCost> pairs;
    std::vector<GroupCost> groups;
    std::vector<bool> repeated;
    // The songs that can move, in the order of now, and the places that they fill.
    Songs free, places;
    Order current;
    // Kept between moves, only to not allocate again.
    Order passed;
    Songs songs;
    double total = 0;
    bool holdsSeen = true;
};

Search::Search(const Queue &q, const OrderWeights &w)
    : queue(q), weights(w), count(q.songs.size()), playing(count), nothing(count + 1)
{
    for (const auto &song : queue.songs)
        traits.push_back(song.traits ? &*song.traits : nullptr);
    traits.push_back(queue.playing && queue.playing->traits ? &*queue.playing->traits : nullptr);
    traits.push_back(nullptr);
    for (const auto *song : traits)
        groupBpm.push_back(song ? song->bpm.value_or(0) : 0);
    if (queue.playing && groupBpm[playing] > 0)
        groupBpm[playing] = queue.playing->groupBpm.value_or(groupBpm[playing]);

    Songs waiting;
    current.songs.resize(count);
    for (std::size_t song = 0; song < count; ++song)
    {
        current.songs[song] = song;
        if (queue.songs[song].pinned)
            continue;
        places.push_back(song);
        (traits[song] ? free : waiting).push_back(song);
    }
    for (std::size_t i = 0; i < waiting.size(); ++i)
        current.songs[places[free.size() + i]] = waiting[i];

    for (std::size_t song = 0; song < count; ++song)
    {
        if (traits[song])
            weakest = std::min(weakest, traits[song]->energyDbfs);
        const auto isSame = [&](const SongTraits *other) {
            return traits[song] && other && other != traits[song] && other->audioSha256 == traits[song]->audioSha256;
        };
        repeated.push_back(std::ranges::any_of(traits, isSame));
    }
    pairs.reserve((count + 2) * count);
    groups.reserve(pairs.capacity());
    for (std::size_t before = 0; before < count + 2; ++before)
        for (std::size_t song = 0; song < count; ++song)
        {
            pairs.push_back(pairCost(before, song));
            groups.push_back(groupCost(before, song));
        }
}

Search::PairCost Search::pairCost(std::size_t before, std::size_t song) const
{
    const auto *from = traits[before], *to = traits[song];
    if (before == nothing && to)
        return {kNever, static_cast<float>(dropCost(to->energyDbfs - weakest))};
    if (!from || !to)
        return {kNever, static_cast<float>(weights.groupChange)};
    const auto match = matchKeys(*from, *to);
    const double key = match == KeyMatch::Clashing  ? weights.keyClash
                       : match == KeyMatch::Unknown ? weights.keyUnknown
                                                    : 0;
    const double drop = dropCost(from->energyDbfs - to->energyDbfs);
    const double apart = weights.groupChange + drop;
    if (!from->bpm || !to->bpm)
        return {kNever, static_cast<float>(apart + key)};
    // Two songs of one group are at most this far apart. One at half and the other at double its speed fit the group but
    // are four times apart, and those do not meet.
    const double most = kMaxSpeed / kMinSpeed + kSame;
    const double speed = speedInGroup(before == playing ? groupBpm[playing] : *from->bpm, *to->bpm);
    const bool canMeet = speed < most && speed > 1 / most && std::abs(std::log2(*to->bpm / *from->bpm)) < 1.5;
    return {canMeet ? static_cast<float>(drop + key) : kNever, static_cast<float>(apart)};
}

Search::GroupCost Search::groupCost(std::size_t leader, std::size_t song) const
{
    if (groupBpm[leader] <= 0 || groupBpm[song] <= 0)
        return {};
    const double speed = speedInGroup(groupBpm[leader], groupBpm[song]);
    const double stretch = (speed - 1) / (kMaxSpeed - 1);
    const double jump = std::min(1.0, std::abs(std::log2(speed)) / kFarthestJump);
    return {playsTogether(speed) ? static_cast<float>(weights.stretch * stretch * stretch) : kNever,
            static_cast<float>(weights.speedJump * jump)};
}

double Search::dropCost(double drop) const
{
    const double sharp = std::max(0.0, drop - weights.sharpDropDb);
    const double felt = std::max(0.0, drop) + (weights.sharpDropFactor - 1) * sharp;
    return std::min(weights.maxDrop, weights.dropPerDb * felt);
}

double Search::repeatCost(const Songs &songs) const
{
    double cost = 0;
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
                cost += weights.repeat * (1 - static_cast<double>(between) / weights.repeatGap);
                break;
            }
            if (distance > place)
                break;
        }
    }
    return cost;
}

// What a song must gain to leave the order in which the person sees it.
double Search::toll(std::size_t song) const
{
    return holdsSeen && song < queue.seen ? weights.moveCost : 0;
}

double Search::step(std::size_t before, std::size_t song, std::size_t &leader) const
{
    const auto &pair = pairs[before * count + song];
    const auto &group = groups[leader * count + song];
    if (const float together = pair.together + group.join; together < kNever)
        return together;
    leader = groupBpm[song] > 0 ? song : nothing;
    return pair.apart + group.end;
}

// The places that no song of the order fills stay as they are.
void Search::measure(const Songs &order, Order &result) const
{
    result.songs = current.songs;
    result.cost.assign(count + 1, 0);
    result.atLeast.assign(count + 1, 0);
    result.leader.assign(count + 1, groupBpm[playing] > 0 ? playing : nothing);
    for (std::size_t i = 0; i < order.size(); ++i)
        result.songs[places[i]] = order[i];
    auto before = queue.playing ? playing : nothing;
    auto leader = result.leader[0];
    for (std::size_t place = 0; place < count; ++place)
    {
        const auto song = result.songs[place];
        const auto &pair = pairs[before * count + song];
        result.atLeast[place] = std::min(pair.together, pair.apart);
        result.cost[place + 1] = result.cost[place] + step(before, song, leader);
        result.leader[place + 1] = leader;
        before = song;
    }
    for (std::size_t place = count; place-- > 0;)
        result.atLeast[place] += result.atLeast[place + 1];
}

// Cost of an order that is equal to start before the first place, and to end after the last one. It stops as soon as
// the group is the same as in end, or the cost cannot stay under the bound.
double Search::splice(const Songs &songs, const Order &start, const Order &end, std::size_t first, std::size_t last,
                      double bound) const
{
    double cost = start.cost[first];
    auto leader = start.leader[first];
    auto before = first > 0 ? songs[first - 1] : queue.playing ? playing : nothing;
    for (auto place = first; place < count; ++place)
    {
        cost += step(before, songs[place], leader);
        before = songs[place];
        // The song after the last one has another song before it, so it counts too.
        if (place <= last)
            continue;
        if (leader == end.leader[place + 1])
        {
            cost += end.cost[count] - end.cost[place + 1];
            break;
        }
        if (cost + end.atLeast[place + 1] >= bound)
            return kNever;
    }
    return cost < bound ? cost + repeatCost(songs) : cost;
}

void Search::set(const Songs &order)
{
    free = order;
    measure(order, current);
    total = current.cost[count] + repeatCost(current.songs);
}

// Moves the songs of free[from, from + length) together to where the queue costs the least. To tidy up, it moves one
// song toward its order of arrival instead, as long as the cost stays the same.
bool Search::move(std::size_t from, std::size_t length, bool tidy)
{
    const auto shift = [length](Songs &order, std::size_t at, std::size_t to) {
        const auto start = order.begin();
        const auto place = [&](std::size_t i) { return start + static_cast<std::ptrdiff_t>(i); };
        if (to > at)
            std::rotate(place(at), place(at + length), place(to + length));
        else
            std::rotate(place(to), place(at), place(at + length));
    };
    double bound = tidy ? total + kSame : total - kSame;
    for (auto i = from; i < from + length && !tidy; ++i)
        bound -= toll(free[i]);
    int misplaced = 0;
    auto best = from;
    for (const bool later : {true, false})
    {
        const auto farthest = later ? free.size() - length : 0;
        if (from == farthest)
            continue;
        auto order = free;
        shift(order, from, farthest);
        measure(order, passed);
        songs = current.songs;
        int change = 0;
        for (auto at = from; at != farthest;)
        {
            // One step further: the next song on the way takes the place that they leave.
            const auto to = later ? at + 1 : at - 1;
            const auto other = free[later ? to + length - 1 : to];
            songs[places[later ? at : to + length]] = other;
            for (std::size_t i = 0; i < length; ++i)
                songs[places[to + i]] = free[from + i];
            change += later == (other < free[from]) ? -1 : 1;
            at = to;
            if (tidy && change >= misplaced)
                continue;
            const double cost = splice(songs, later ? passed : current, later ? current : passed, places[to],
                                       places[to + length - 1], bound);
            if (cost >= bound)
                continue;
            best = to;
            misplaced = change;
            bound = tidy ? bound : cost;
        }
    }
    if (best == from)
        return false;
    auto order = free;
    shift(order, from, best);
    set(order);
    return true;
}

// Exchanges one song with the best of those that come soon after it.
bool Search::swap(std::size_t from)
{
    double bound = total - kSame - toll(free[from]);
    auto best = from;
    songs = current.songs;
    for (auto to = from + 2; to < std::min(free.size(), from + 1 + kSwapReach); ++to)
    {
        std::swap(songs[places[from]], songs[places[to]]);
        const double other = toll(free[to]);
        const double cost = splice(songs, current, current, places[from], places[to], bound - other);
        if (cost < bound - other)
        {
            bound = cost + other;
            best = to;
        }
        std::swap(songs[places[from]], songs[places[to]]);
    }
    if (best == from)
        return false;
    auto order = free;
    std::swap(order[from], order[best]);
    set(order);
    return true;
}

bool Search::moveGroups()
{
    bool changed = false;
    for (std::size_t start = 0, end = 0; start < free.size(); start = end)
    {
        const auto leader = [&](std::size_t i) { return current.leader[places[i] + 1]; };
        while (++end < free.size() && leader(end) == free[start])
            ;
        if (end - start > 1)
            changed = move(start, end - start) || changed;
    }
    return changed;
}

void Search::improve()
{
    for (bool changed = true; changed;)
    {
        changed = false;
        // From the end of the queue, so that a song that just arrived finds its place before the others move.
        auto pending = free;
        while (!pending.empty())
        {
            const auto song = pending.back();
            const auto find = [&] { return static_cast<std::size_t>(std::ranges::find(free, song) - free.begin()); };
            const auto from = find();
            pending.pop_back();
            if (!move(from, 1) && !swap(from))
                continue;
            changed = true;
            // The songs around the change have a new reason to move.
            for (const auto near : {from, find()})
                for (auto i = near - std::min<std::size_t>(near, 1); i < std::min(free.size(), near + 2); ++i)
                    pending.push_back(free[i]);
        }
        changed = moveGroups() || changed;
    }
}

// The songs by speed, slower and faster first, starting at the widest gaps between one speed and the next. It does not
// depend on the order of now, so a queue that is already in order never finds a reason to change.
std::vector<Search::Songs> Search::otherOrders() const
{
    auto songs = free;
    std::ranges::sort(songs, {}, [&](std::size_t song) { return queue.songs[song].id; });
    const auto withoutBeat = std::ranges::stable_partition(songs, [&](std::size_t song) { return groupBpm[song] > 0; });
    const Songs rest(withoutBeat.begin(), withoutBeat.end());
    songs.erase(withoutBeat.begin(), withoutBeat.end());
    const auto octave = [&](std::size_t song) {
        const double pitch = std::log2(groupBpm[song]);
        return pitch - std::floor(pitch);
    };
    std::ranges::stable_sort(songs, {}, octave);

    std::vector<std::pair<double, std::size_t>> gaps;
    for (std::size_t i = 0; i < songs.size(); ++i)
        gaps.emplace_back(i > 0 ? octave(songs[i - 1]) - octave(songs[i]) : octave(songs.back()) - octave(songs[0]) - 1,
                          i);
    std::ranges::sort(gaps);
    gaps.resize(std::min({gaps.size(), kMostTries, kTrySongs / std::max<std::size_t>(1, free.size())}));

    std::vector<Songs> orders;
    for (const auto &[gap, start] : gaps)
    {
        auto order = songs;
        std::ranges::rotate(order, order.begin() + static_cast<std::ptrdiff_t>(start));
        for (int direction = 0; direction < 2; ++direction)
        {
            orders.push_back(order);
            orders.back().insert(orders.back().end(), rest.begin(), rest.end());
            std::ranges::reverse(order);
        }
    }
    return orders;
}

// The toll of all the songs that left the order that the person sees: all but the longest part still in that order.
double Search::moveCost() const
{
    Songs kept;
    std::size_t seen = 0;
    for (const auto song : free)
    {
        if (song >= queue.seen)
            continue;
        ++seen;
        const auto next = std::ranges::lower_bound(kept, song);
        if (next == kept.end())
            kept.push_back(song);
        else
            *next = song;
    }
    return weights.moveCost * static_cast<double>(seen - kept.size());
}

std::vector<OrderedSong> Search::run()
{
    const auto arrival = free;
    set(arrival);
    improve();
    auto best = free;
    double bestCost = total + moveCost();
    // These do not start from what the person sees, so they pay for all the difference at the end.
    holdsSeen = false;
    for (const auto &order : otherOrders())
    {
        set(order);
        improve();
        if (const double cost = total + moveCost(); cost < bestCost - kSame)
        {
            best = free;
            bestCost = cost;
        }
    }
    holdsSeen = true;
    set(best);
    for (bool changed = true; changed;)
    {
        changed = false;
        for (std::size_t i = 0; i < free.size(); ++i)
            changed = move(i, 1, true) || changed;
        if (changed)
            improve();
    }
    return result();
}

std::vector<OrderedSong> Search::result() const
{
    std::vector<OrderedSong> order;
    auto before = queue.playing ? playing : nothing;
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
            reason.meeting = !from->bpm || !to->bpm ? Meeting::ShortCrossfade
                             : newGroup == group    ? Meeting::Together
                                                    : Meeting::Fade;
            if (reason.meeting != Meeting::ShortCrossfade)
                reason.speed = speedInGroup(groupBpm[group], groupBpm[song]);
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
} // namespace deejai::mix
