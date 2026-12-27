#include "HtdemucsModel.h"

#include "Program.h"
#include "SegmentSpectrum.h"
#include "SeparatorData.h"

#define ORT_API_MANUAL_INIT
#include <onnxruntime_cxx_api.h>
#undef ORT_API_MANUAL_INIT

#include <algorithm>
#include <array>
#include <new>
#include <string_view>
#include <thread>
#include <vector>

namespace deejai::separator
{
namespace
{
// 955717e8-8726e21a.th, the only member of the official "htdemucs".
constexpr auto kWeightsSha256 = "8726e21a993978c7ba086d3872e7608d7d5bfca646ca4aca459ffda844faa8b4";
constexpr auto kSide = static_cast<std::size_t>(kSegmentFrames);
constexpr int kMostThreads = 4;

Ort::Env openRuntime()
{
    // Windows can load its older system DLL, so check before any C++ wrapper uses the API.
    const auto *base = OrtGetApiBase();
    const auto *api = base->GetApi(ORT_API_VERSION);
    if (!api)
        throw ModelUnavailable(std::string("Incompatible ONNX Runtime version: ") + base->GetVersionString());
    Ort::InitApi(api);
    return Ort::Env(ORT_LOGGING_LEVEL_WARNING, "deejAi");
}

Ort::MemoryInfo cpu()
{
    return Ort::MemoryInfo::CreateCpu(OrtDeviceAllocator, OrtMemTypeDefault);
}

template <std::size_t Rank> Ort::Value view(std::span<float> values, const std::array<std::int64_t, Rank> &shape)
{
    return Ort::Value::CreateTensor<float>(cpu(), values.data(), values.size(), shape.data(), shape.size());
}

// ONNX Runtime catches std::bad_alloc and gives back an error of any kind, with only the text of it inside.
template <typename Action> auto withMemoryErrors(Action action)
{
    try
    {
        return action();
    }
    catch (const Ort::Exception &error)
    {
        if (std::string_view(error.what()).find(std::bad_alloc().what()) != std::string_view::npos)
            throw std::bad_alloc();
        throw;
    }
}

class HtdemucsModel final : public SegmentModel
{
  public:
    explicit HtdemucsModel(const std::map<std::string, Tensor> &weights)
        : env_(openRuntime()), session_(openSession(env_, weights))
    {
    }

    void run(std::span<const float> mix, std::span<float> stems) override
    {
        if (mix.size() != 2 * kSide || stems.size() != kStems * mix.size())
            throw std::invalid_argument("Wrong size for a segment");
        std::ranges::copy(mix, mix_.begin());
        for (std::size_t channel = 0; channel < 2; ++channel)
            spectrum_.forward(mix.subspan(channel * kSide, kSide), plane(mixSpectrum_, 2 * channel),
                              plane(mixSpectrum_, 2 * channel + 1));

        constexpr std::int64_t bins = SegmentSpectrum::kBins, columns = SegmentSpectrum::kColumns;
        const std::array inputs{view(std::span(mix_), std::array<std::int64_t, 3>{1, 2, kSegmentFrames}),
                                view(std::span(mixSpectrum_), std::array<std::int64_t, 4>{1, 4, bins, columns})};
        // The wave of the model has the same layout as the answer, so it goes straight there.
        std::array outputs{view(std::span(stemSpectra_), std::array<std::int64_t, 5>{1, 4, 4, bins, columns}),
                           view(stems, std::array<std::int64_t, 4>{1, 4, 2, kSegmentFrames})};
        constexpr std::array inputNames{"input_time", "input_spec"}, outputNames{"output_spec", "output_time"};
        withMemoryErrors([&] {
            session_.Run(Ort::RunOptions{nullptr}, inputNames.data(), inputs.data(), inputs.size(), outputNames.data(),
                         outputs.data(), outputs.size());
        });

        // Each side of each stem is its wave plus the sound of its spectrum.
        for (std::size_t side = 0; side < 2 * kStems; ++side)
            spectrum_.addInverse(plane(stemSpectra_, 2 * side), plane(stemSpectra_, 2 * side + 1),
                                 stems.subspan(side * kSide, kSide));
    }

  private:
    static std::span<float> plane(std::vector<float> &spectra, std::size_t index)
    {
        return std::span(spectra).subspan(index * SegmentSpectrum::kValues, SegmentSpectrum::kValues);
    }

    static Ort::Session openSession(const Ort::Env &env, const std::map<std::string, Tensor> &weights)
    {
        std::vector<std::string> names;
        std::vector<Ort::Value> values;
        for (const auto &[name, tensor] : weights)
        {
            names.push_back("model." + name);
            // ONNX Runtime has no tensor of constant values, and only reads these.
            values.push_back(Ort::Value::CreateTensor<float>(cpu(), const_cast<float *>(tensor.values.data()),
                                                             tensor.values.size(), tensor.shape.data(),
                                                             tensor.shape.size()));
        }
        Ort::SessionOptions options;
        options.SetIntraOpNumThreads(
            std::clamp(static_cast<int>(std::thread::hardware_concurrency()), 1, kMostThreads));
        // Keeping memory for the next segment doubles the peak, from 2.4 to 4.7 GiB, and saves no time.
        options.DisableCpuMemArena();
        options.DisableMemPattern();
        options.AddExternalInitializers(names, values);
        return withMemoryErrors([&] {
            return Ort::Session(env, SeparatorData::htdemucsgraph_onnx, SeparatorData::htdemucsgraph_onnxSize, options);
        });
    }

    Ort::Env env_;
    Ort::Session session_;
    SegmentSpectrum spectrum_;
    std::vector<float> mix_ = std::vector<float>(2 * kSide);
    // Left and right, each with its real part and then the imaginary one.
    std::vector<float> mixSpectrum_ = std::vector<float>(4 * SegmentSpectrum::kValues);
    std::vector<float> stemSpectra_ = std::vector<float>(kStems * mixSpectrum_.size());
};
} // namespace

std::unique_ptr<SegmentModel> makeHtdemucs(const std::map<std::string, Tensor> &weights)
{
    return std::make_unique<HtdemucsModel>(weights);
}

std::unique_ptr<SegmentModel> openHtdemucs(const std::filesystem::path &weights)
{
    std::map<std::string, Tensor> tensors;
    try
    {
        tensors = readCheckpoint(weights, kWeightsSha256);
    }
    catch (const CheckpointError &error)
    {
        throw ModelUnavailable(error.what());
    }
    return makeHtdemucs(tensors);
}
} // namespace deejai::separator
