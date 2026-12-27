#include "Spectrum.h"
#include "PlatformFile.h"
#include "Sha256.h"
#include "WavReader.h"

extern "C"
{
#include <libavutil/mem.h>
#include <libavutil/tx.h>
}

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <new>
#include <numbers>
#include <span>
#include <string>
#include <system_error>

namespace deejai::media
{
namespace
{
// Raise this when a change in the bars, in the steps or in how they are measured changes any level.
#define DEEJAI_SPECTRUM_RULES "1"
constexpr char header[] = "deejai espectro " DEEJAI_SPECTRUM_RULES "\n";
constexpr std::size_t headerSize = sizeof(header) - 1;
constexpr std::size_t checksumSize = 64;
// Over twelve hours of music.
constexpr std::uint64_t maxFileBytes = 64U << 20;

// The level that is drawn as silence.
constexpr double floorDb = -60;

// Turns a piece of the song into the strength of each bar.
class Bars
{
  public:
    Bars(int rate, int channels) : channels_(channels)
    {
        // Two steps long, at least. Shorter ones would not tell the lowest bars apart, and longer ones would light
        // the bars before the kick is heard.
        while (size_ < 2 * rate / kSpectrumStepsPerSecond)
            size_ *= 2;
        AVTXContext *context = nullptr;
        constexpr float scale = 1;
        if (av_tx_init(&context, &transform_, AV_TX_FLOAT_FFT, 0, size_, &scale, 0) < 0)
            throw std::bad_alloc();
        context_.reset(context);
        input_ = bins(size_);
        output_ = bins(size_);

        double energy = 0;
        for (int i = 0; i < size_; ++i)
        {
            const double value = 0.5 - 0.5 * std::cos(2 * std::numbers::pi * i / size_);
            window_.push_back(static_cast<float>(value));
            energy += value * value;
        }

        const auto &edges = spectrumEdgesHz();
        const double width = static_cast<double>(rate) / size_;
        for (std::size_t bar = 0; bar < bands_.size(); ++bar)
        {
            const double low = edges[bar], high = edges[bar + 1];
            // Music has about the same energy in every octave. Dividing by the share of the octaves in the bar makes
            // it draw a flat line, instead of one that rises with the width of the bars.
            const double octaves = std::log(high / low) / std::log(static_cast<double>(edges.back()) / edges.front());
            auto &band = bands_[bar];
            band.first = static_cast<int>(low / width + 0.5);
            // A frequency that is on the edge of two bars is divided between them.
            for (int bin = band.first; bin < size_ / 2 && (bin - 0.5) * width < high; ++bin)
            {
                const double inside = std::min(high, (bin + 0.5) * width) - std::max(low, (bin - 0.5) * width);
                band.weights.push_back(static_cast<float>(inside / width / octaves / (energy * size_ * channels)));
            }
        }
    }

    // In frames.
    int size() const noexcept
    {
        return size_;
    }

    void measure(const float *interleaved, SpectrumLevels &levels)
    {
        // Both channels in a single transform, one in each part of a complex number. Opposite channels do not cancel.
        const auto *window = window_.data();
        auto *input = input_.get();
        for (int i = 0; i < size_; ++i, interleaved += channels_)
            input[i] = {interleaved[0] * window[i], channels_ == 2 ? interleaved[1] * window[i] : 0.0f};
        transform_(context_.get(), output_.get(), input, sizeof(AVComplexFloat));
        const auto *output = output_.get();
        const auto power = [](AVComplexFloat bin) { return bin.re * bin.re + bin.im * bin.im; };
        for (const auto &band : bands_)
        {
            float sum = 0;
            int bin = band.first;
            for (const float weight : band.weights)
            {
                sum += weight * (power(output[bin]) + power(output[size_ - bin]));
                ++bin;
            }
            const double units = (10 * std::log10(std::max(sum, 1e-9f)) - floorDb) / kSpectrumUnitDb;
            levels.push_back(static_cast<std::uint8_t>(std::lround(std::clamp(units, 0.0, 255.0))));
        }
    }

  private:
    struct Release
    {
        void operator()(AVTXContext *context) const noexcept
        {
            av_tx_uninit(&context);
        }
        void operator()(AVComplexFloat *memory) const noexcept
        {
            av_free(memory);
        }
    };
    using Bins = std::unique_ptr<AVComplexFloat[], Release>;

    // Aligned as the fast transforms of FFmpeg need, which take half the time of the others.
    static Bins bins(int count)
    {
        Bins memory(static_cast<AVComplexFloat *>(av_calloc(static_cast<std::size_t>(count), sizeof(AVComplexFloat))));
        if (!memory)
            throw std::bad_alloc();
        return memory;
    }

    struct Band
    {
        int first = 0;
        std::vector<float> weights;
    };

    int size_ = 2;
    int channels_;
    std::unique_ptr<AVTXContext, Release> context_;
    av_tx_fn transform_ = nullptr;
    std::vector<float> window_;
    Bins input_, output_;
    std::array<Band, kSpectrumBars> bands_;
};

std::optional<SpectrumLevels> measure(const SpectrumRequest &request, const std::function<bool()> &isCancelled)
{
    detail::WavReader reader;
    std::string error;
    if (reader.open(request.wavPath, 16 * 1024, error) != detail::WavOpenStatus::Ok ||
        reader.sampleRate() != request.sampleRate)
        return {};
    const auto channels = static_cast<std::size_t>(reader.channels());
    Bars bars(reader.sampleRate(), reader.channels());
    const auto steps = spectrumStepAt(reader.frames(), reader.sampleRate());
    SpectrumLevels levels;
    levels.reserve(static_cast<std::size_t>(steps) * kSpectrumBars);

    // The piece around each step. Before the song and after it there is silence.
    std::vector<float> piece(static_cast<std::size_t>(bars.size()) * channels);
    std::int64_t position = 0;
    for (std::int64_t step = 0; step < steps; ++step)
    {
        if (isCancelled())
            return {};
        const auto next = step * reader.sampleRate() / kSpectrumStepsPerSecond + bars.size() / 2;
        const auto fresh = static_cast<std::size_t>(next - position);
        std::copy(piece.begin() + static_cast<std::ptrdiff_t>(fresh * channels), piece.end(), piece.begin());
        if (!reader.readInterleaved(piece.data() + piece.size() - fresh * channels, fresh, error))
            return {};
        position = next;
        bars.measure(piece.data(), levels);
    }
    return levels;
}

std::string checksum(const std::uint8_t *data, std::size_t size)
{
    detail::Sha256 sha;
    sha.update(data, size);
    return sha.hexDigest();
}

// Empty when the file is not there, is damaged or is of other rules.
std::optional<SpectrumLevels> load(const std::filesystem::path &path)
{
    detail::SourceFile file;
    std::string error;
    if (!file.open(path, error) || file.size() < headerSize + checksumSize || file.size() > maxFileBytes)
        return {};
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(file.size()));
    for (std::size_t position = 0; position < bytes.size();)
    {
        std::size_t got = 0;
        if (!file.read(bytes.data() + position, bytes.size() - position, got, error) || got == 0)
            return {};
        position += got;
    }
    const auto content = bytes.size() - checksumSize;
    if ((content - headerSize) % kSpectrumBars != 0 || !std::equal(header, header + headerSize, bytes.begin()) ||
        !std::ranges::equal(checksum(bytes.data(), content), std::span(bytes).subspan(content)))
        return {};
    return SpectrumLevels(bytes.begin() + headerSize, bytes.begin() + static_cast<std::ptrdiff_t>(content));
}

// Without the file, the levels are only measured again next time.
void save(const std::filesystem::path &path, const SpectrumLevels &levels)
{
    std::vector<std::uint8_t> bytes(header, header + headerSize);
    bytes.insert(bytes.end(), levels.begin(), levels.end());
    const auto sum = checksum(bytes.data(), bytes.size());
    bytes.insert(bytes.end(), sum.begin(), sum.end());
    std::error_code ignored; // Creating the file fails too, when the folder is not there.
    std::filesystem::create_directories(detail::toNativeLongPath(path.parent_path()), ignored);
    detail::AtomicTempFile file(detail::Durability::Rebuildable);
    std::string error;
    if (file.createForTarget(path, {}, error) && file.writeAll(bytes.data(), bytes.size(), error) &&
        file.flushAndClose(error))
        file.publishReplacing(path, error);
}
} // namespace

const std::array<int, kSpectrumBars + 1> &spectrumEdgesHz()
{
    // From 30 Hz to 16 kHz. The lowest bars are about as wide as what a piece of the song can tell apart, and from
    // there on each one is a little wider than the last, as the ear hears.
    static const auto edges = [] {
        std::array<int, kSpectrumBars + 1> result{};
        for (std::size_t i = 0; i < result.size(); ++i)
            result[i] = static_cast<int>(
                std::lround(180 * std::pow(16150.0 / 180, static_cast<double>(i) / kSpectrumBars) - 150));
        return result;
    }();
    return edges;
}

std::int64_t spectrumStepAt(std::int64_t sample, int sampleRate)
{
    return (sample * kSpectrumStepsPerSecond + sampleRate - 1) / sampleRate;
}

std::optional<SpectrumLevels> prepareSpectrum(const SpectrumRequest &request, const std::function<bool()> &isCancelled)
{
    if (!request.cachePath.empty())
        if (auto levels = load(request.cachePath))
            return levels;
    auto levels = measure(request, isCancelled);
    if (levels && !request.cachePath.empty())
        save(request.cachePath, *levels);
    return levels;
}
} // namespace deejai::media
