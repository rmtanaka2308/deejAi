#include "Equalizer.h"
#include <algorithm>
#include <juce_audio_basics/juce_audio_basics.h>
#include <limits>

namespace deejai
{
namespace
{
// Samples louder than +120 dBFS are damage, not music. NaN fails the comparison too. The filters would never
// forget one.
constexpr float loudestValid = 1e6f;
// A corner that moves in 4 ms, like the gains, would be heard from one end of its range to the other.
constexpr int cornerFades = 5;

double gainOf(double root) noexcept
{
    root *= root;
    root *= root;
    return root * root;
}

double rootOf(double gain) noexcept
{
    return std::sqrt(std::sqrt(std::sqrt(gain)));
}

// The eighth root of a band's gain, which is what the filters take. A straight line in dB is a constant ratio.
struct RootLine
{
    double root;
    double ratio;
    int length;
};

double rootOfDb(double db) noexcept
{
    return db == 0 ? 1.0 : std::pow(10.0, db / (20.0 * ShelfFilter::order));
}

RootLine rootAt(const EqSettings::Band &band, std::int64_t sample, double samplesPerBeat) noexcept
{
    if (band.curve.empty())
        return {rootOfDb(band.gainDb), 1, std::numeric_limits<int>::max()};
    const auto line = automationAt(band.curve, sample, samplesPerBeat);
    return {rootOfDb(band.gainDb + line.value), rootOfDb(line.perSample), line.length};
}

bool isSilent(const Equalizer::Block &block) noexcept
{
    for (int channel = 0; channel < block.numChannels; ++channel)
        for (int i = 0; i < block.frames; ++i)
            if (block.channels[channel][block.start + i] != 0)
                return false;
    return true;
}
} // namespace

std::vector<EqSettings> readEqs(const std::vector<Effect> &effects, const std::vector<AutomationCurve> &automation,
                                double sampleRate)
{
    std::vector<EqSettings> eqs;
    for (const auto &effect : effects)
    {
        if (effect.type != "eq3")
            continue;
        const auto &spec = *findEffectType(effect.type);
        const auto value = [&](const char *name) {
            const auto found = effect.params.find(name);
            return found != effect.params.end() ? found->second : findEffectParam(spec, name)->defaultValue;
        };
        const auto band = [&](const char *name) {
            EqSettings::Band result{value(name)};
            for (const auto &curve : automation)
                if (curve.param == effect.id + "." + name)
                    result.curve = curve.points;
            return result;
        };
        EqSettings eq{effect.id, {band("lowGainDb"), band("midGainDb"), band("highGainDb")}};
        eq.lowCorner = ShelfFilter::warp(value("lowFreqHz"), sampleRate);
        eq.highCorner = ShelfFilter::warp(value("highFreqHz"), sampleRate);
        const auto &mid = eq.bands[EqSettings::mid];
        eq.usesLow = eq.bands[EqSettings::low] != mid;
        eq.usesHigh = eq.bands[EqSettings::high] != mid;
        eq.usesMid = mid.gainDb != 0 || std::any_of(mid.curve.begin(), mid.curve.end(),
                                                    [](const AutomationPoint &point) { return point.value != 0; });
        eqs.push_back(std::move(eq));
    }
    std::sort(eqs.begin(), eqs.end(), [](const EqSettings &a, const EqSettings &b) { return a.id < b.id; });
    return eqs;
}

bool Equalizer::isRamping() const noexcept
{
    return ramps[0].remaining > 0 || ramps[1].remaining > 0 || ramps[2].remaining > 0;
}

void Equalizer::startRamps(const EqSettings &settings, const Block &block) noexcept
{
    for (int band = 0; band < 3; ++band)
    {
        // As with volume, an edit elsewhere on the curve changes nothing here. Compare with the old curve, not
        // with the gain heard, so that it does not restart a ramp in progress either.
        auto &ramp = ramps[band];
        const auto line = rootAt(settings.bands[band], block.position - 1, block.samplesPerBeat);
        if (std::abs(gainOf(line.root) - ramp.target) > 1e-6)
        {
            ramp.from = ramp.last;
            ramp.remaining = block.fadeLength;
        }
    }
}

void Equalizer::readRoots(const EqSettings &settings, int band, const Block &block, int offset, int count,
                          double *roots) noexcept
{
    for (int done = 0; done < count;)
    {
        const auto line = rootAt(settings.bands[band], block.position + offset + done, block.samplesPerBeat);
        const int end = done + std::min(line.length, count - done);
        for (double root = line.root; done < end; ++done, root *= line.ratio)
            roots[done] = root;
    }
    auto &ramp = ramps[band];
    ramp.target = gainOf(roots[count - 1]);
    for (int i = 0; i < count && ramp.remaining > 0; ++i)
    {
        const double progress = 1 - double(--ramp.remaining) / block.fadeLength;
        ramp.last = ramp.from + (gainOf(roots[i]) - ramp.from) * progress;
        roots[i] = rootOf(ramp.last);
    }
    if (ramp.remaining == 0)
        ramp.last = ramp.target;
}

bool Equalizer::process(const EqSettings &settings, bool edited, const Block &block) noexcept
{
    const juce::ScopedNoDenormals noDenormals;
    if (!started)
    {
        ramps = {};
        lowRuns = highRuns = false;
    }
    else if (edited)
        startRamps(settings, block);
    started = true;

    if (settings.isFlat() && !isRamping())
    {
        ramps = {};
        lowRuns = highRuns = false;
        return true;
    }
    // A song that is not playing costs nothing once its last notes have left the filters.
    if (isSilent(block) && (!lowRuns || lowFilter.isQuiet()) && (!highRuns || highFilter.isQuiet()))
    {
        started = false;
        return settings.isFlat();
    }

    constexpr int most = 128;
    std::array<double, most> low, mid, high;
    for (int done = 0; done < block.frames;)
    {
        const int count = std::min(most, block.frames - done);
        const bool ramping = isRamping();
        const auto prepare = [&](ShelfFilter &filter, bool &runs, bool wanted, double corner) {
            if (wanted && !runs)
                filter.reset(corner);
            else if (wanted && filter.corner() != corner)
                filter.moveTo(corner, cornerFades * block.fadeLength);
            runs = wanted;
        };
        prepare(lowFilter, lowRuns, settings.usesLow || ramping, settings.lowCorner);
        prepare(highFilter, highRuns, settings.usesHigh || ramping, settings.highCorner);
        readRoots(settings, EqSettings::low, block, done, count, low.data());
        readRoots(settings, EqSettings::mid, block, done, count, mid.data());
        readRoots(settings, EqSettings::high, block, done, count, high.data());

        for (int i = 0; i < count; ++i)
        {
            ShelfFilter::Frame sound{};
            const int frame = block.start + done + i;
            for (int channel = 0; channel < block.numChannels; ++channel)
                if (const float x = block.channels[channel][frame]; std::abs(x) <= loudestValid)
                    sound[channel] = x;
            const double middle = mid.data()[i];
            if (lowRuns)
                lowFilter.process<true>(sound, low.data()[i] / middle);
            if (highRuns)
                highFilter.process<false>(sound, high.data()[i] / middle);
            const double gain = gainOf(middle);
            for (int channel = 0; channel < block.numChannels; ++channel)
                block.channels[channel][frame] = static_cast<float>(sound[channel] * gain);
        }
        done += count;
    }
    return settings.isFlat() && !isRamping();
}
} // namespace deejai
