#pragma once
#include "AutomationLine.h"
#include "ShelfFilter.h"

namespace deejai
{
// What one `eq3` of a channel is set to. Immutable once the audio can see it.
struct EqSettings
{
    enum
    {
        low,
        mid,
        high
    };
    struct Band
    {
        // In dB. The curve, if there is one, adds to the fixed gain.
        double gainDb = 0;
        std::vector<AutomationPoint> curve{};

        bool operator==(const Band &) const = default;
    };

    Id id;
    std::array<Band, 3> bands{};
    // Corners between low and mid and between mid and high, as ShelfFilter takes them.
    double lowCorner = 0, highCorner = 0;
    // Which parts have any work to do. The mid gain is the whole channel's, and each filter only
    // makes up the difference between its band and the mid.
    bool usesLow = false, usesMid = false, usesHigh = false;

    bool isFlat() const noexcept
    {
        return !usesLow && !usesMid && !usesHigh;
    }
    bool operator==(const EqSettings &) const = default;
};

// Message thread. Every `eq3` of a channel, in order of id: they give the same sound in any order, and a fixed
// one never hands a filter sound that it was not hearing. A curve belongs to the parameter "<effect id>.<name>".
std::vector<EqSettings> readEqs(const std::vector<Effect> &, const std::vector<AutomationCurve> &, double sampleRate);

// What one `eq3` remembers between blocks. No delay, and no allocation after construction.
class Equalizer
{
  public:
    // Call where the sound is cut and before a render. The next block starts at its settings, with nothing left
    // of the old sound. A new object behaves as if it had been flat, so its first settings come in smoothly.
    void reset() noexcept
    {
        started = false;
    }

    struct Block
    {
        // One or two channels.
        float *const *channels;
        int numChannels;
        int start, frames;
        // Of the first frame, in project samples.
        std::int64_t position;
        double samplesPerBeat;
        // How many frames an edit takes to come in.
        int fadeLength;
    };
    // `edited` tells that the settings may differ from those of the previous block. Returns true when the EQ is
    // flat for good and removing it would not be heard.
    bool process(const EqSettings &, bool edited, const Block &) noexcept;

  private:
    // Leads from the last gain heard to the settings after an edit. `target` is where they were at that sample.
    // All in eighth roots, as the filters take them. A straight line of the gain itself would leave -48 dB so
    // fast that sounds near the corner would jump in phase.
    struct Ramp
    {
        double from = 1, last = 1, target = 1;
        int remaining = 0;
    };

    bool isRamping() const noexcept;
    void startRamps(const EqSettings &, const Block &) noexcept;
    void readRoots(const EqSettings &, int band, const Block &, int offset, int count, double *roots) noexcept;

    std::array<Ramp, 3> ramps{};
    ShelfFilter lowFilter, highFilter;
    bool lowRuns = false, highRuns = false, started = true;
};
} // namespace deejai
