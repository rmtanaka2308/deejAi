#include "ChordAnalysis.h"
#include "FftwMutex.h"

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <functional>
#include <memory>
#include <numbers>
#include <stdexcept>

namespace deejai::media
{
namespace
{
using Chroma = std::array<double, 12>;

std::optional<Triad> identify(const Chroma &notes)
{
    double best = 0, runnerUp = 0, weakest = 0;
    Triad winner{};
    for (std::size_t root = 0; root < notes.size(); ++root)
        for (const auto mode : {Mode::Major, Mode::Minor})
        {
            const double third = notes[(root + (mode == Mode::Major ? 4 : 3)) % 12];
            const double fifth = notes[(root + 7) % 12];
            const double score = notes[root] + third + fifth;
            if (score > best)
            {
                runnerUp = best;
                best = score;
                weakest = std::min({notes[root], third, fifth});
                winner = {static_cast<PitchClass>(root), mode};
            }
            else
                runnerUp = std::max(runnerUp, score);
        }
    // Require a majority of the pitched energy, three audible notes and a clear lead.
    // In particular, a bare fifth must never break a major/minor tie by rounding.
    if (best < 0.60 || weakest < 0.08 || best - runnerUp < 0.06)
        return {};
    return winner;
}

struct DestroyPlan
{
    void operator()(fftw_plan plan) const
    {
        const std::lock_guard lock(detail::fftwMutex);
        fftw_destroy_plan(plan);
    }
};

class Spectrum
{
  public:
    explicit Spectrum(int rate)
    {
        // Around a third of a second at 44.1/48 kHz, enough to separate adjacent bass notes.
        int size = 256;
        while (size < rate / 3)
            size *= 2;
        binHz_ = static_cast<double>(rate) / size;
        input_.resize(size);
        output_.resize(size);
        for (int i = 0; i < size; ++i)
            window_.push_back(0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / size));
        const std::lock_guard lock(detail::fftwMutex);
        plan_.reset(fftw_plan_r2r_1d(size, input_.data(), output_.data(), FFTW_R2HC, FFTW_ESTIMATE));
        if (!plan_)
            throw std::bad_alloc();
    }

    Chroma measure(std::span<const float> samples, const AnalysisControl &control)
    {
        Chroma notes{};
        const auto size = input_.size();
        const auto frames = (samples.size() + size - 1) / size;
        // Spread full windows across the bar, so a short tail never gets a vote of its own.
        for (std::size_t frame = 0; frame < frames; ++frame)
        {
            control.throwIfCancelled();
            const auto offset = frames == 1 ? 0 : frame * (samples.size() - size) / (frames - 1);
            const auto count = std::min(samples.size(), size);
            const auto padding = (size - count) / 2;
            auto *input = input_.data();
            std::fill_n(input, size, 0.0);
            for (std::size_t i = 0; i < count; ++i)
                input[padding + i] = samples.data()[offset + i] * window_.data()[padding + i];
            fftw_execute(plan_.get());
            addPeaks(notes);
        }
        double sum = 0;
        for (const double power : notes)
            sum += power;
        // A Hann-windowed sinusoid has peak magnitude about N * amplitude / 4.
        if (sum < 1e-8 * size * size * frames / 16)
            return {};
        for (double &power : notes)
            power /= sum;
        return notes;
    }

  private:
    void addPeaks(Chroma &notes) const
    {
        const auto *bins = output_.data();
        const auto power = [&](std::size_t i) {
            const double real = bins[i], imag = bins[output_.size() - i];
            return real * real + imag * imag;
        };
        // Count spectral peaks, not every bin of a note spread across semitone boundaries.
        for (std::size_t i = 2; i + 1 < output_.size() / 2 && i * binHz_ <= 2000; ++i)
        {
            if (i * binHz_ < 65)
                continue;
            const double left = power(i - 1), center = power(i), right = power(i + 1);
            if (!(center > left && center >= right))
                continue;
            const double shift = 0.5 * (right - left) / ((center - left) + (center - right));
            const double hz = (i + shift) * binHz_;
            const auto midi = std::lround(69 + 12 * std::log2(hz / 440));
            notes[static_cast<std::size_t>(midi % 12)] += center;
        }
    }

    double binHz_;
    std::vector<double> input_, output_, window_;
    std::unique_ptr<fftw_plan_s, DestroyPlan> plan_;
};
} // namespace

std::vector<BarHarmony> analyzeChords(std::span<const float> mono, int sampleRate,
                                      std::span<const std::int64_t> downbeats, const AnalysisControl &control)
{
    control.throwIfCancelled();
    if (sampleRate <= 0 || (!downbeats.empty() && downbeats.front() < 0) ||
        std::ranges::adjacent_find(downbeats, std::greater_equal{}) != downbeats.end())
        throw std::invalid_argument("Invalid rate or downbeats");
    std::vector<BarHarmony> bars;
    const auto end = static_cast<std::int64_t>(mono.size());
    if (downbeats.empty() || downbeats.front() >= end)
        return bars;
    Spectrum spectrum(sampleRate);
    for (std::size_t i = 0; i < downbeats.size() && downbeats[i] < end; ++i)
    {
        const auto start = downbeats[i];
        const auto stop = i + 1 == downbeats.size() ? end : std::min(end, downbeats[i + 1]);
        const auto notes = spectrum.measure(mono.subspan(start, stop - start), control);
        bars.push_back({start, notes, identify(notes)});
        control.report(static_cast<double>(stop) / end);
    }
    return bars;
}
} // namespace deejai::media
