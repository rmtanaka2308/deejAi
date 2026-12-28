#include "BeatAttacks.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <functional>
#include <limits>
#include <optional>
#include <utility>

namespace deejai::media::detail
{
namespace
{
// Times are in seconds. Tuned on generated audio only: drums with and without a clear attack, weaker sounds before and
// after them, drummers who are not exact, and melodies without drums, where no mark may move.

// Most marks are up to 30 ms away from their attack. An attack at the end of this reach counts 30% less, so that the
// closest of two equal ones wins.
constexpr double reach = 0.040, distancePenalty = 0.3;
// At an attack, the sound is louder during this time than during the same time before it.
constexpr double riseTime = 0.008;
// How far before and after that point to look for the start of the attack. The wide search is better for sounds that
// rise slowly, but when it answers too far from the other one it has found an earlier sound.
constexpr double closeBefore = 0.010, closeAfter = 0.008, wideBefore = 0.030, wideAfter = 0.004;
constexpr double maxSearchDifference = 0.008;
constexpr double shortestPart = 0.0005; // Shorter ones have no reliable mean.
constexpr double silence = 0.01;        // Of the energy of the attack.
// In a steep attack, the energy grows this many times from one side to the other.
constexpr double steepTime = 0.003, steepRatio = 10;

// The marks that must agree on a steady beat: 8 on each side of the one to move, when there are.
constexpr std::size_t windowMarks = 17, leastMarks = 8;
constexpr double agreement = 0.65;       // Part of them with an attack on the beat.
constexpr double beatTolerance = 0.004;  // Looser than this, melodies without drums start to agree by chance.
constexpr std::size_t slopeMarks = 4;    // Closer marks say too little about the tempo.
constexpr std::size_t closeMarks = 2;    // The beat must also hold this close to the mark, on both sides.
constexpr double viewDifference = 0.007; // Up to here, the two views of the sound tell of the same beat.
constexpr double frame = 0.020;          // The step of the model, also long enough to average a low bass wave.
constexpr double maxMove = 0.080;        // Less than a sixteenth note at up to 187 BPM.
// The attacks of a drummer are farther than this from a steady beat, and those of a machine are closer.
constexpr double machineScatter = 0.001;
// A cut on the mark must not lose the first samples of the attack.
constexpr double lead = 0.001;

// In a steady song, at least half of the beats are this close to one straight line. The beats of a drummer who plays
// without a click wander away from any line, and one mean tempo is as good as another.
constexpr double lineTolerance = 0.005;

// The energy of the sound around a mark, as running sums, so that the mean of any part of it costs two reads. There is
// silence before the start and after the end of the audio.
class Energy
{
  public:
    void measureLoudness(std::span<const float> mono, std::int64_t first, std::int64_t last)
    {
        measure(first, last, [&](std::int64_t i) {
            const double x = sampleOf(mono, i);
            return x * x;
        });
    }

    // The Teager-Kaiser energy, which also grows with the square of the frequency. The soft click of a drum stands out
    // from louder low notes, and the waves of a low sound do not look like attacks.
    void measureEdges(std::span<const float> mono, std::int64_t first, std::int64_t last, std::int64_t step)
    {
        measure(first, last, [&](std::int64_t i) {
            const double x = sampleOf(mono, i);
            return std::max(0.0, x * x - sampleOf(mono, i - step) * sampleOf(mono, i + step));
        });
    }

    double mean(std::int64_t from, std::int64_t to) const
    {
        return (sums[static_cast<std::size_t>(to - start)] - sums[static_cast<std::size_t>(from - start)]) /
               static_cast<double>(to - from);
    }

  private:
    static double sampleOf(std::span<const float> mono, std::int64_t i)
    {
        return i >= 0 && i < std::ssize(mono) ? mono[static_cast<std::size_t>(i)] : 0;
    }

    void measure(std::int64_t first, std::int64_t last, const auto &energyOf)
    {
        start = first;
        sums.assign(1, 0);
        for (auto i = first; i < last; ++i)
            sums.push_back(sums.back() + energyOf(i));
    }

    std::int64_t start = 0;
    std::vector<double> sums;
};

struct Attack
{
    double time = 0;
    bool steep = false;
};

using Attacks = std::vector<std::optional<Attack>>;

// The same thing by loudness and by edges.
template <class T> struct Both
{
    T loudness{}, edges{};

    const T &of(bool byLoudness) const
    {
        return byLoudness ? loudness : edges;
    }
};

// Rise in power across an edge and at each millisecond up to the end of the search.
using Rise = std::array<double, 1 + static_cast<std::size_t>(reach * 1000)>;

class AttackFinder
{
  public:
    AttackFinder(std::span<const float> audio, int sampleRate) : mono(audio), rate(sampleRate)
    {
    }

    Rise powerRise(double time)
    {
        const auto side = length(frame);
        energy.measureLoudness(mono, at(time) - side, at(time + reach) + side);
        Rise rise{};
        for (std::size_t i = 0; i < rise.size(); ++i)
        {
            const auto center = at(time + static_cast<double>(i) / 1000);
            rise[i] = energy.mean(center, center + side) - energy.mean(center - side, center);
        }
        return rise;
    }

    // The attack close to a mark.
    Both<std::optional<Attack>> find(double mark)
    {
        const auto first = at(mark - reach) - length(wideBefore) - length(riseTime);
        const auto last = at(mark + reach) + length(closeAfter) + length(riseTime);
        Both<std::optional<Attack>> attacks;
        energy.measureLoudness(mono, first, last);
        attacks.loudness = strongest(mark);
        // At the higher sample rates, the same time as at 48 kHz, so that sounds nobody hears do not count more.
        energy.measureEdges(mono, first, last, length(1 / 48000.0));
        attacks.edges = strongest(mark);
        return attacks;
    }

  private:
    std::int64_t at(double time) const
    {
        return std::llround(time * rate);
    }

    // Never empty, even at the lowest sample rates.
    std::int64_t length(double time) const
    {
        return std::max<std::int64_t>(1, at(time));
    }

    std::optional<Attack> strongest(double mark) const
    {
        const auto rise = length(riseTime), step = length(1 / 6000.0);
        double best = 1e-12; // -120 dBFS
        double loudest = 0;
        std::int64_t top = 0;
        for (auto sample = at(mark - reach); sample <= at(mark + reach); sample += step)
        {
            const double before = energy.mean(sample - rise, sample), after = energy.mean(sample, sample + rise);
            if (after <= before)
                continue;
            const double distance = std::abs(static_cast<double>(sample) / rate - mark);
            const double strength =
                (after - before) * (after - before) / (after + before) * (1 - distancePenalty * distance / reach);
            if (strength > best)
            {
                best = strength;
                loudest = after;
                top = sample;
            }
        }
        if (loudest == 0)
            return {};

        const auto close = startOfRise(top - length(closeBefore), top + length(closeAfter), silence * loudest);
        const auto wide = startOfRise(top - length(wideBefore), top + length(wideAfter), silence * loudest);
        const auto start = std::abs(wide - close) <= length(maxSearchDifference) ? wide : close;
        const auto side = length(steepTime);
        const bool steep = energy.mean(start, start + side) > steepRatio * energy.mean(start - side, start);
        return Attack{static_cast<double>(start) / rate, steep};
    }

    // Splits a stretch where its two parts differ the most, as if each were noise with a level of its own. This is the
    // Akaike information criterion, which also finds when the wave of an earthquake arrives.
    std::int64_t startOfRise(std::int64_t from, std::int64_t to, double floor) const
    {
        const auto shortest = length(shortestPart), step = length(1 / 12000.0);
        double least = std::numeric_limits<double>::infinity();
        auto start = from;
        for (auto sample = from + shortest; sample <= to - shortest; sample += step)
        {
            const double cost =
                static_cast<double>(sample - from) * std::log(std::max(energy.mean(from, sample), floor)) +
                static_cast<double>(to - sample) * std::log(std::max(energy.mean(sample, to), floor));
            if (cost < least)
            {
                least = cost;
                start = sample;
            }
        }
        return start;
    }

    std::span<const float> mono;
    double rate;
    Energy energy;
};

// Not empty.
double median(std::vector<double> values)
{
    std::ranges::sort(values);
    return (values[(values.size() - 1) / 2] + values[values.size() / 2]) / 2;
}

// The number of the beat of each mark, counted from any of them. The model may skip some beats. All zero when the marks
// are at the same place, which leaves no beat to count by.
std::vector<double> beatNumbers(std::span<const double> marks)
{
    std::vector<double> intervals;
    for (std::size_t i = 1; i < marks.size(); ++i)
        intervals.push_back(marks[i] - marks[i - 1]);
    std::ranges::sort(intervals);
    const double typical = intervals[intervals.size() / 5];
    double total = 0, count = 0;
    for (const double interval : intervals)
        if (std::abs(interval - typical) <= 0.12 * typical)
        {
            total += interval;
            ++count;
        }
    // The mark that leaves the others closest to whole beats, because any of them may be an extra one between two
    // beats.
    std::vector<double> best(marks.size());
    double least = std::numeric_limits<double>::infinity();
    for (const double from : marks)
    {
        std::vector<double> numbers;
        double distance = 0;
        for (const double mark : marks)
        {
            const double beats = (mark - from) * count / total;
            numbers.push_back(std::round(beats));
            distance += std::abs(beats - numbers.back());
        }
        if (distance < least)
        {
            least = distance;
            best = std::move(numbers);
        }
    }
    return best;
}

// The steady beat that most attacks of a window follow.
struct SteadyBeat
{
    std::vector<double> times; // One for each mark of the window.
    std::vector<bool> follows; // Whether the attack of the mark is on it.
    double scatter = 0;        // The standard deviation of the attacks around it, if most errors are normal.
    bool steep = false;        // Whether at least half of the attacks are.
};

std::optional<SteadyBeat> steadyBeat(std::span<const double> marks, std::span<const std::optional<Attack>> attacks)
{
    const auto numbers = beatNumbers(marks);
    std::vector<std::size_t> found;
    for (std::size_t i = 0; i < marks.size(); ++i)
        if (attacks[i])
            found.push_back(i);

    // The medians ignore a minority of wrong attacks.
    std::vector<double> periods, starts, errors;
    for (std::size_t a = 0; a < found.size(); ++a)
        for (auto b = a + slopeMarks; b < found.size(); ++b)
            if (const double beats = numbers[found[b]] - numbers[found[a]]; beats > 0)
                periods.push_back((attacks[found[b]]->time - attacks[found[a]]->time) / beats);
    if (periods.empty())
        return {};
    const double period = median(std::move(periods));
    for (const auto i : found)
        starts.push_back(attacks[i]->time - period * numbers[i]);
    const double start = median(std::move(starts));

    SteadyBeat beat;
    std::size_t following = 0;
    for (std::size_t i = 0; i < marks.size(); ++i)
    {
        beat.times.push_back(start + period * numbers[i]);
        if (attacks[i])
            errors.push_back(std::abs(attacks[i]->time - beat.times[i]));
        beat.follows.push_back(attacks[i] && errors.back() <= beatTolerance);
        following += beat.follows[i];
    }
    if (following < leastMarks || static_cast<double>(following) < agreement * static_cast<double>(marks.size()))
        return {};
    beat.scatter = 1.4826 * median(std::move(errors));
    const auto steep = std::ranges::count_if(attacks, [](const auto &attack) { return attack && attack->steep; });
    beat.steep = 2 * steep >= std::ssize(attacks);
    return beat;
}

// Where a window places the mark number i of it, or nothing when it is not sure.
std::optional<double> placeOf(std::size_t i, const Both<std::optional<SteadyBeat>> &window,
                              const Both<std::optional<Attack>> &attacks, AttackFinder &finder)
{
    const auto &[loud, edge] = window;
    bool byLoudness = false;
    if (loud && edge && std::abs(loud->times[i] - edge->times[i]) <= viewDifference)
        byLoudness = loud->times[i] < edge->times[i]; // The later one missed the start of the sound.
    else if (loud && loud->steep) // Not steep, it may be a slow bass note that comes after the drum.
        byLoudness = true;
    else if (loud || !edge)
        return {};

    const auto &beat = *window.of(byLoudness);
    std::size_t near = 0, following = 0;
    for (auto j = i - std::min(i, closeMarks); j < beat.follows.size() && j <= i + closeMarks; ++j, ++near)
        following += beat.follows[j];
    if (!beat.follows[i] && 2 * following < near)
    {
        const auto there = finder.find(beat.times[i]).of(byLoudness);
        if (!there || std::abs(there->time - beat.times[i]) > beatTolerance)
            return {};
    }

    // A hit a little off the beat is marked where it sounds, not where a machine would play it. Farther than that, a
    // machine must have made two sounds, but a drummer may have made only this one, so the mark is not sure.
    if (beat.steep)
    {
        const double close = std::clamp(3 * beat.scatter, 0.001, 0.015);
        const auto isClose = [&](const Attack &hit) { return std::abs(hit.time - beat.times[i]) <= close; };
        const auto &own = attacks.of(byLoudness), &other = attacks.of(!byLoudness);
        if (own && own->steep && isClose(*own))
            return own->time;
        for (const auto *hit : {&own, &other})
            if (beat.scatter > machineScatter && *hit && (*hit)->steep && !isClose(**hit))
                return {};
    }
    return beat.times[i];
}

// The attack of each mark and the steady beat of each window of marks. It looks for them when they are needed, and
// again only after a mark moves.
class MarkWindows
{
  public:
    MarkWindows(std::span<const double> seconds, AttackFinder &attackFinder)
        : original(seconds), marks(seconds.begin(), seconds.end()), finder(attackFinder),
          size(std::min(marks.size(), windowMarks)), known(marks.size()), rises(marks.size()),
          attacks{Attacks(marks.size()), Attacks(marks.size())}, beats(marks.size() - size + 1)
    {
    }

    // Use the same windows for both passes. Only the first pass can propagate a steady beat to its neighbours.
    enum class Pass
    {
        Steady,
        LocalDelay
    };
    std::optional<double> place(std::size_t mark, Pass pass)
    {
        // The window around the mark or, where the beat starts or stops being steady, the one after or before it.
        for (const auto marksBefore : {windowMarks / 2, std::size_t{0}, windowMarks - 1})
        {
            const auto first = std::min(mark - std::min(mark, marksBefore), beats.size() - 1);
            const auto &window = beatOf(first); // Also finds the attacks of the mark.
            if (pass == Pass::Steady)
            {
                if (const auto time =
                        placeOf(mark - first, window, {attacks.loudness[mark], attacks.edges[mark]}, finder))
                    return time;
            }
            else if (!window.loudness || !window.edges)
            {
                if (const auto time = byDelay(mark, first))
                    return time;
            }
        }
        return {};
    }

    void move(std::size_t mark, double time)
    {
        marks[mark] = time;
        known[mark] = false;
        rises[mark].reset();
        for (auto first = mark - std::min(mark, size - 1); first <= std::min(mark, beats.size() - 1); ++first)
            beats[first].reset();
    }

  private:
    // A drummer can strike clearly on every beat without keeping machine time. A model frame of scatter around
    // the median delay allows for rounding in either direction without assuming a tempo.
    std::optional<double> byDelay(std::size_t mark, std::size_t first)
    {
        std::vector<double> steepOffsets, loud, edges;
        for (auto i = first; i < first + size; ++i)
        {
            if (const auto &hit = attacks.edges[i])
            {
                edges.push_back(hit->time - original[i]);
                if (hit->steep)
                    steepOffsets.push_back(edges.back());
            }
            if (const auto &hit = attacks.loudness[i]; hit)
                loud.push_back(hit->time - original[i]);
        }
        if (edges.size() < leastMarks || !attacks.edges[mark])
            return {};
        const auto support = [](const auto &values, double delay, double tolerance = frame) {
            return static_cast<std::size_t>(
                std::ranges::count_if(values, [&](double d) { return std::abs(d - delay) <= tolerance; }));
        };
        const auto enough = [&](std::size_t n) {
            return static_cast<double>(n) >= agreement * static_cast<double>(size);
        };
        // When the snare comes through on alternate beats, its delay repeats even if the bass hides the kick.
        const auto precise = median(edges);
        if (std::abs(precise) > frame && support(edges, precise, machineScatter) >= leastMarks &&
            enough(support(loud, precise)) && !growsLater(first))
            return original[mark] + precise;
        if (steepOffsets.size() < leastMarks)
            return {};
        const auto expected = median(steepOffsets);
        if (enough(support(steepOffsets, expected)) && !growsLater(first))
        {
            // Recenter the search when a late mark missed the start of the hit.
            const auto center = original[mark] + expected;
            auto hit = attacks.edges[mark];
            if (!hit || !hit->steep || std::abs(hit->time - center) > frame)
                hit = finder.find(center).edges;
            if (hit && hit->steep && std::abs(hit->time - center) <= reach)
                return hit->time;
        }
        // When the edges alone are ambiguous, remove only a systematic error larger than a model frame.
        // Loudness must show it too, so an early hat cannot impose its own delay.
        if (loud.size() < leastMarks || !attacks.loudness[mark])
            return {};
        const auto delay = median(loud);
        if (std::abs(delay) > frame && enough(support(loud, delay)) && support(steepOffsets, delay) >= leastMarks)
            return original[mark] + delay;
        return {};
    }

    // A quiet hat can have the sharpest edge. Pool power over the window to average out the phase of a sustained
    // bass. If a much bigger rise follows the edges, they are probably the lead-in to the beat.
    bool growsLater(std::size_t first)
    {
        Rise sum{};
        for (auto i = first; i < first + size; ++i)
        {
            const auto &edge = attacks.edges[i];
            if (!edge)
                continue;
            if (!rises[i])
                rises[i] = finder.powerRise(edge->time);
            for (std::size_t j = 0; j < sum.size(); ++j)
                sum[j] += (*rises[i])[j];
        }
        return *std::max_element(sum.begin() + static_cast<int>(viewDifference * 1000), sum.end()) >
               2 * std::max(0.0, sum.front());
    }

    const Both<std::optional<SteadyBeat>> &beatOf(std::size_t first)
    {
        auto &beat = beats[first];
        if (beat)
            return *beat;
        for (auto i = first; i < first + size; ++i)
        {
            if (known[i])
                continue;
            const auto found = finder.find(marks[i]);
            attacks.loudness[i] = found.loudness;
            attacks.edges[i] = found.edges;
            known[i] = true;
        }
        const auto times = std::span<const double>(marks).subspan(first, size);
        const auto part = [&](const Attacks &all) {
            return std::span<const std::optional<Attack>>(all).subspan(first, size);
        };
        beat = Both<std::optional<SteadyBeat>>{steadyBeat(times, part(attacks.loudness)),
                                               steadyBeat(times, part(attacks.edges))};
        if (!beat->loudness && beat->edges && growsLater(first))
            beat->edges.reset();
        return *beat;
    }

    std::span<const double> original;
    std::vector<double> marks;
    AttackFinder &finder;
    std::size_t size;
    std::vector<bool> known; // Whether the attacks of the mark are up to date.
    std::vector<std::optional<Rise>> rises;
    Both<Attacks> attacks;
    std::vector<std::optional<Both<std::optional<SteadyBeat>>>> beats; // By the first mark of the window.
};
} // namespace

std::vector<std::int64_t> moveToAttacks(std::span<const std::int64_t> marks, std::span<const float> mono,
                                        int sampleRate)
{
    std::vector<std::int64_t> moved(marks.begin(), marks.end());
    if (marks.size() < leastMarks || std::ranges::adjacent_find(marks, std::greater_equal{}) != marks.end())
        return moved;

    std::vector<double> seconds;
    for (const auto mark : marks)
        seconds.push_back(static_cast<double>(mark) / sampleRate);
    AttackFinder finder(mono, sampleRate);
    MarkWindows windows(seconds, finder);

    // Where the model is far from the beat for a while, only the marks at both ends have enough right ones around them.
    // With those in place, the next ones do too. A mark moves only once, and then only the ones close to it are looked
    // at again, so a song twice as long takes twice the time.
    std::vector<bool> placed(marks.size()), look(marks.size(), true);
    std::vector<std::pair<std::size_t, double>> moves;
    const auto tryMove = [&](std::size_t i, MarkWindows::Pass pass) {
        const auto place = windows.place(i, pass);
        if (!place || std::abs(*place - seconds[i]) > maxMove)
            return;
        const auto sample = std::max<std::int64_t>(0, std::llround((*place - lead) * sampleRate));
        if (sample >= std::ssize(mono) || (i > 0 && sample <= moved[i - 1]) ||
            (i + 1 < marks.size() && sample >= moved[i + 1]))
            return;
        moved[i] = sample;
        placed[i] = true;
        if (pass == MarkWindows::Pass::Steady)
            moves.emplace_back(i, *place);
    };
    do
    {
        moves.clear();
        for (std::size_t i = 0; i < marks.size(); ++i)
        {
            if (placed[i] || !look[i])
                continue;
            look[i] = false;
            tryMove(i, MarkWindows::Pass::Steady);
        }
        for (const auto &[i, place] : moves)
        {
            windows.move(i, place);
            for (auto near = i - std::min(i, windowMarks - 1); near < std::min(marks.size(), i + windowMarks); ++near)
                look[near] = true;
        }
    } while (!moves.empty());

    // These individual hits are not evidence of a steady beat for their neighbours.
    for (std::size_t i = 0; i < marks.size(); ++i)
        if (!placed[i])
            tryMove(i, MarkWindows::Pass::LocalDelay);
    return moved;
}

std::optional<double> steadyTempo(std::span<const std::int64_t> beats, int sampleRate, double roughBpm)
{
    if (beats.size() < leastMarks)
        return {};
    // The first mark may be an extra one between two beats, so the count starts at two marks that are one beat apart.
    const double roughPeriod = 60 * sampleRate / roughBpm;
    const auto isOneBeat = [&](std::int64_t a, std::int64_t b) {
        return std::abs(static_cast<double>(b - a) / roughPeriod - 1) <= 0.25;
    };
    const auto first = std::ranges::adjacent_find(beats, isOneBeat);
    if (first == beats.end())
        return {};
    std::vector<double> numbers{0}, times{static_cast<double>(*first)};
    for (auto beat = first + 1; beat != beats.end(); ++beat)
    {
        // From the beat before, because the error of the rough tempo adds up. The marks between two beats are left out.
        const double steps = (static_cast<double>(*beat) - times.back()) / roughPeriod;
        const double whole = std::round(steps);
        if (whole >= 1 && std::abs(steps - whole) <= 0.25)
        {
            numbers.push_back(numbers.back() + whole);
            times.push_back(static_cast<double>(*beat));
        }
    }
    // Beats half a song apart, so that the error of each one weighs little. The medians ignore a minority of them.
    const auto half = times.size() / 2; // Never 0, because there are at least two.
    std::vector<double> periods, starts;
    for (std::size_t i = 0; i + half < times.size(); ++i)
        periods.push_back((times[i + half] - times[i]) / (numbers[i + half] - numbers[i]));
    const double period = median(std::move(periods));
    for (std::size_t i = 0; i < times.size(); ++i)
        starts.push_back(times[i] - period * numbers[i]);
    const double start = median(starts);
    const auto close = std::ranges::count_if(
        starts, [&](double other) { return std::abs(other - start) <= lineTolerance * sampleRate; });
    if (2 * close < std::ssize(beats))
        return {};
    return 60 * sampleRate / period;
}
} // namespace deejai::media::detail
