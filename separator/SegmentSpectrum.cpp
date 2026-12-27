#include "SegmentSpectrum.h"

#include <fftw3.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <new>
#include <numbers>
#include <stdexcept>
#include <type_traits>
#include <vector>

namespace deejai::separator
{
namespace
{
// How far before the segment the window of column 0 starts.
constexpr std::int64_t kLead = 1536;
constexpr double kScale = 64; // the square root of the window

// Only running a plan is safe in more than one thread. Everything that makes or destroys one here takes this.
std::mutex planning;

struct Free
{
    void operator()(void *memory) const noexcept
    {
        fftw_free(memory);
    }
};

struct DestroyPlan
{
    void operator()(fftw_plan plan) const noexcept
    {
        const std::scoped_lock lock(planning);
        fftw_destroy_plan(plan);
    }
};

using Plan = std::unique_ptr<std::remove_pointer_t<fftw_plan>, DestroyPlan>;

void checkSizes(std::size_t samples, std::size_t real, std::size_t imaginary)
{
    if (samples != static_cast<std::size_t>(kSegmentFrames) || real != SegmentSpectrum::kValues ||
        imaginary != SegmentSpectrum::kValues)
        throw std::invalid_argument("Wrong size for the spectrum of a segment");
}
} // namespace

struct SegmentSpectrum::Plans
{
    std::unique_ptr<double[], Free> time{fftw_alloc_real(kWindow)};
    std::unique_ptr<fftw_complex[], Free> bins{fftw_alloc_complex(kBins + 1)};
    Plan forward, inverse;
    std::vector<double> window = std::vector<double>(kWindow);
    // For each frame of the segment, one over what the windows of all columns add up to.
    std::vector<double> unwindow = std::vector<double>(static_cast<std::size_t>(kSegmentFrames));
    std::vector<double> sum = std::vector<double>(static_cast<std::size_t>(kSegmentFrames));

    Plans()
    {
        if (!time || !bins)
            throw std::bad_alloc();
        {
            const std::scoped_lock lock(planning);
            forward.reset(fftw_plan_dft_r2c_1d(kWindow, time.get(), bins.get(), FFTW_ESTIMATE));
            inverse.reset(fftw_plan_dft_c2r_1d(kWindow, bins.get(), time.get(), FFTW_ESTIMATE));
        }
        if (!forward || !inverse)
            throw std::runtime_error("Cannot prepare the Fourier transform");

        for (int i = 0; i < kWindow; ++i)
            window[i] = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / kWindow);
        // The original counts two empty columns on each side.
        for (int column = -2; column < kColumns + 2; ++column)
            eachFrame(column, [&](std::size_t i, std::size_t frame) { unwindow[frame] += window[i] * window[i]; });
        for (auto &value : unwindow)
            value = 1 / value;
    }

    // Calls action(place in the window, frame) for the part of the window that is inside the segment.
    template <typename Action> static void eachFrame(int column, Action action)
    {
        const auto start = std::int64_t{column} * kStep - kLead;
        const auto end = std::min<std::int64_t>(kWindow, kSegmentFrames - start);
        for (auto i = std::max<std::int64_t>(0, -start); i < end; ++i)
            action(static_cast<std::size_t>(i), static_cast<std::size_t>(start + i));
    }
};

SegmentSpectrum::SegmentSpectrum() : plans_(std::make_unique<Plans>())
{
}

SegmentSpectrum::~SegmentSpectrum() = default;

void SegmentSpectrum::forward(std::span<const float> samples, std::span<float> real, std::span<float> imaginary)
{
    checkSizes(samples.size(), real.size(), imaginary.size());
    auto *time = plans_->time.get();
    const auto *bins = plans_->bins.get();
    for (int column = 0; column < kColumns; ++column)
    {
        const auto start = std::int64_t{column} * kStep - kLead;
        for (int i = 0; i < kWindow; ++i)
        {
            auto frame = std::abs(start + i);
            if (frame >= kSegmentFrames)
                frame = 2 * (kSegmentFrames - 1) - frame;
            time[i] = plans_->window[i] * samples[static_cast<std::size_t>(frame)];
        }
        fftw_execute(plans_->forward.get());
        for (std::size_t bin = 0; bin < kBins; ++bin)
        {
            real[bin * kColumns + column] = static_cast<float>(bins[bin][0] / kScale);
            imaginary[bin * kColumns + column] = static_cast<float>(bins[bin][1] / kScale);
        }
    }
}

void SegmentSpectrum::addInverse(std::span<const float> real, std::span<const float> imaginary,
                                 std::span<float> samples)
{
    checkSizes(samples.size(), real.size(), imaginary.size());
    const auto *time = plans_->time.get();
    auto *bins = plans_->bins.get();
    const auto &window = plans_->window;
    auto &sum = plans_->sum;
    std::ranges::fill(sum, 0.0);
    for (int column = 0; column < kColumns; ++column)
    {
        for (std::size_t bin = 0; bin < kBins; ++bin)
        {
            bins[bin][0] = real[bin * kColumns + column];
            bins[bin][1] = imaginary[bin * kColumns + column];
        }
        // A real sound has no imaginary part at zero, and the model does not have the highest bin.
        bins[0][1] = bins[kBins][0] = bins[kBins][1] = 0;
        fftw_execute(plans_->inverse.get());
        // FFTW does not divide by the 4096 of the window. Undoing the scale of forward() leaves one over 64.
        Plans::eachFrame(column, [&](std::size_t i, std::size_t frame) { sum[frame] += time[i] * window[i] / kScale; });
    }
    for (std::size_t i = 0; i < samples.size(); ++i)
        samples[i] += static_cast<float>(sum[i] * plans_->unwindow[i]);
}
} // namespace deejai::separator
