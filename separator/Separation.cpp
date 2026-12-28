#include "Separation.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <stdexcept>
#include <vector>

namespace deejai::separator
{
namespace
{
constexpr auto kSide = static_cast<std::size_t>(kSegmentFrames); // of one channel in a segment

// The part of the song around the current segment.
class SongWindow
{
  public:
    SongWindow(const ReadFrames &read, int channels, std::int64_t start)
        : read_(read), channels_(channels), start_(start), end_(start)
    {
    }

    void readUntil(std::int64_t end)
    {
        const auto before = samples_.size();
        samples_.resize(before + static_cast<std::size_t>((end - end_) * channels_));
        if (end > end_)
            read_(end_, std::span(samples_).subspan(before));
        end_ = end;
    }

    void forgetBefore(std::int64_t frame)
    {
        frame = std::min(frame, end_);
        if (frame <= start_)
            return;
        samples_.erase(samples_.begin(), samples_.begin() + (frame - start_) * channels_);
        start_ = frame;
    }

    // Silence outside of the song.
    void copy(std::int64_t first, int channel, std::span<float> destination) const
    {
        for (std::size_t i = 0; i < destination.size(); ++i)
        {
            const auto frame = first + static_cast<std::int64_t>(i);
            destination[i] = frame >= start_ && frame < end_
                                 ? samples_[static_cast<std::size_t>((frame - start_) * channels_ + channel)]
                                 : 0.0f;
        }
    }

  private:
    const ReadFrames &read_;
    const int channels_;
    std::vector<float> samples_; // interleaved, of the frames from start_ to end_
    std::int64_t start_, end_;
};

// Segments on top of each other, from the current one on.
class Overlap
{
  public:
    explicit Overlap(int channels) : channels_(static_cast<std::size_t>(channels)), weights_(kSide)
    {
        for (auto &sum : sums_)
            sum.resize(kSide * channels_);
    }

    // The answer of the model, without the margin that was put before the song.
    void add(std::span<const float> answer, std::size_t margin, std::size_t frames)
    {
        for (std::size_t frame = 0; frame < frames; ++frame)
        {
            // A triangle, so that one segment fades into the next.
            const auto weight = static_cast<float>(std::min(frame + 1, kSide - frame)) / static_cast<float>(kSide / 2);
            weights_[frame] += weight;
            for (std::size_t stem = 0; stem < kStems; ++stem)
            {
                const float left = answer[2 * stem * kSide + margin + frame];
                const float right = answer[(2 * stem + 1) * kSide + margin + frame];
                auto *sum = &sums_[stem][frame * channels_];
                sum[0] += weight * (channels_ == 1 ? (left + right) / 2 : left);
                if (channels_ == 2)
                    sum[1] += weight * right;
            }
        }
    }

    // Hands over the first frames, which no other segment reaches, and moves on to what comes after them. The unwanted
    // ones at the start are left out, because they may miss a segment that nobody asked for.
    void deliver(std::size_t unwanted, std::size_t frames, const WriteFrames &write)
    {
        std::array<std::span<const float>, kStems> blocks;
        for (std::size_t stem = 0; stem < kStems; ++stem)
        {
            for (std::size_t i = unwanted * channels_; i < frames * channels_; ++i)
                sums_[stem][i] /= weights_[i / channels_];
            blocks[stem] = std::span(sums_[stem]).subspan(unwanted * channels_, (frames - unwanted) * channels_);
        }
        write(blocks);
        for (auto &sum : sums_)
            drop(sum, frames * channels_);
        drop(weights_, frames);
    }

  private:
    static void drop(std::vector<float> &values, std::size_t count)
    {
        const auto kept = std::copy(values.begin() + static_cast<std::ptrdiff_t>(count), values.end(), values.begin());
        std::fill(kept, values.end(), 0.0f);
    }

    const std::size_t channels_;
    std::array<std::vector<float>, kStems> sums_; // interleaved
    std::vector<float> weights_;
};
} // namespace

void separate(std::int64_t frames, int channels, const SampleRange &part, const ReadFrames &read, SegmentModel &model,
              const WriteFrames &write, const std::function<void(double)> &onProgress)
{
    if (frames < 0 || channels < 1 || channels > 2)
        throw std::invalid_argument("Only mono and stereo songs can be separated");
    if (part.startSample < 0 || part.length() < 0 || part.endSample > frames)
        throw std::invalid_argument("The part is not inside the song");
    if (part.length() == 0)
    {
        onProgress(1.0);
        return;
    }

    // The first segment that ends after the start of the part.
    const auto start =
        part.startSample < kSegmentFrames ? 0 : ((part.startSample - kSegmentFrames) / kSegmentStep + 1) * kSegmentStep;
    SongWindow song(read, channels, std::max<std::int64_t>(start - kSegmentFrames / 2, 0));
    Overlap overlap(channels);
    std::vector<float> mix(2 * kSide), answer(kStems * mix.size());
    for (auto offset = start; offset < part.endSample; offset += kSegmentStep)
    {
        const auto length = std::min(kSegmentFrames, frames - offset);
        // A short last segment goes in the middle, with the song that comes before it.
        const auto margin = (kSegmentFrames - length) / 2;
        song.readUntil(offset + length);
        song.copy(offset - margin, 0, std::span(mix).first(kSide));
        song.copy(offset - margin, channels - 1, std::span(mix).last(kSide));

        model.run(mix, answer);
        if (!std::ranges::all_of(answer, [](float value) { return std::isfinite(value); }))
            throw std::runtime_error("The model answered something that is not finite");
        overlap.add(answer, static_cast<std::size_t>(margin), static_cast<std::size_t>(length));

        const auto next = offset + kSegmentStep;
        const auto ready = std::min(next, part.endSample) - offset;
        const auto unwanted = std::clamp<std::int64_t>(part.startSample - offset, 0, ready);
        overlap.deliver(static_cast<std::size_t>(unwanted), static_cast<std::size_t>(ready), write);
        song.forgetBefore(next - kSegmentFrames / 2);
        onProgress(next >= part.endSample
                       ? 1.0
                       : static_cast<double>(next - start) / static_cast<double>(part.endSample - start));
    }
}
} // namespace deejai::separator
