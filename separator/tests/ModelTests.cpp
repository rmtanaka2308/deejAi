// The real graph in ONNX Runtime, with weights made here (#435). The official ones never go to CI.
#include "HtdemucsModel.h"
#include "SegmentSpectrum.h"
#include "SeparatorData.h"
#include "Sha256.h"
#include "TestSong.h"
#include "TestSupport.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <map>
#include <new>
#include <regex>
#include <span>
#include <string>
#include <utility>
#include <vector>

using namespace deejai;
using namespace deejai::separator;

namespace
{
using Bytes = std::span<const std::uint8_t>;

struct Field
{
    std::uint64_t number = 0, value = 0;
    Bytes bytes;
};

std::uint64_t readVarint(Bytes &input)
{
    std::uint64_t value = 0;
    for (int shift = 0; shift < 64; shift += 7)
    {
        REQUIRE_FALSE(input.empty());
        const auto byte = input.front();
        input = input.subspan(1);
        value |= std::uint64_t{byte & 0x7FU} << shift;
        if (byte < 0x80)
            break;
    }
    return value;
}

// The fields of a protobuf message, which is what an ONNX file is.
std::vector<Field> fields(Bytes message)
{
    std::vector<Field> result;
    while (!message.empty())
    {
        const auto key = readVarint(message);
        Field field{key >> 3U};
        std::uint64_t size = 0;
        switch (key & 7U)
        {
        case 0:
            field.value = readVarint(message);
            break;
        case 1:
            size = 8;
            break;
        case 2:
            size = readVarint(message);
            break;
        case 5:
            size = 4;
            break;
        default:
            FAIL("Not a protobuf message");
        }
        REQUIRE(size <= message.size());
        field.bytes = message.first(static_cast<std::size_t>(size));
        message = message.subspan(static_cast<std::size_t>(size));
        result.push_back(field);
    }
    return result;
}

// A parameter of the graph, all zero. Fails if the graph has the values of it.
std::pair<std::string, Tensor> parameter(Bytes initializer)
{
    // The numbers of TensorProto in onnx.proto.
    constexpr std::uint64_t kDims = 1, kType = 2, kName = 8, kExternalData = 13, kLocation = 14;
    std::string name;
    Tensor tensor;
    for (auto field : fields(initializer))
    {
        // Anything else could be where values are.
        CHECK((field.number == kDims || field.number == kType || field.number == kName ||
               field.number == kExternalData || field.number == kLocation));
        if (field.number == kName)
            name.assign(field.bytes.begin(), field.bytes.end());
        if (field.number != kDims)
            continue;
        if (field.bytes.empty())
            tensor.shape.push_back(static_cast<std::int64_t>(field.value));
        while (!field.bytes.empty())
            tensor.shape.push_back(static_cast<std::int64_t>(readVarint(field.bytes)));
    }
    std::size_t count = 1;
    for (const auto size : tensor.shape)
        count *= static_cast<std::size_t>(size);
    tensor.values.resize(count);
    REQUIRE(name.starts_with("model."));
    return {name.substr(6), std::move(tensor)};
}

std::map<std::string, Tensor> parametersOfGraph()
{
    constexpr std::uint64_t kGraph = 7, kInitializer = 5;
    std::map<std::string, Tensor> parameters;
    const Bytes file(reinterpret_cast<const std::uint8_t *>(SeparatorData::htdemucsgraph_onnx),
                     static_cast<std::size_t>(SeparatorData::htdemucsgraph_onnxSize));
    for (const auto &graph : fields(file))
        if (graph.number == kGraph)
            for (const auto &initializer : fields(graph.bytes))
                if (initializer.number == kInitializer)
                    parameters.insert(parameter(initializer.bytes));
    return parameters;
}

struct Statistics
{
    double mean = 0, deviation = 0;
};

Statistics statistics(std::span<const float> values)
{
    Statistics result;
    for (const float value : values)
        result.mean += value;
    result.mean /= static_cast<double>(values.size());
    for (const float value : values)
        result.deviation += (value - result.mean) * (value - result.mean);
    result.deviation = std::sqrt(result.deviation / static_cast<double>(values.size() - 1));
    return result;
}
} // namespace

TEST_CASE("The graph has the name and size of every weight, and no value", "[model]")
{
    const auto parameters = parametersOfGraph();
    CHECK(parameters.size() == 533);
    std::size_t values = 0;
    for (const auto &[name, tensor] : parameters)
        values += tensor.values.size();
    CHECK(values == 41'984'456);
    // In half precision they alone would be 84 MB.
    CHECK(SeparatorData::htdemucsgraph_onnxSize < 1'500'000);
}

TEST_CASE("The graph is the one whose origin is written down", "[model]")
{
    // Values could hide in any kind of node, such as a Constant, and not only among the parameters above.
    std::ifstream file(DEEJAI_SEPARATOR_GRAPH_ORIGIN);
    const std::string text{std::istreambuf_iterator<char>(file), {}};
    std::smatch written;
    REQUIRE(std::regex_search(text, written, std::regex("SHA-256:\\*\\* `([0-9a-f]{64})`")));
    media::detail::Sha256 hash;
    hash.update(SeparatorData::htdemucsgraph_onnx, static_cast<std::size_t>(SeparatorData::htdemucsgraph_onnxSize));
    CHECK(hash.hexDigest() == written[1].str());
}

TEST_CASE("Each stem gets its own part of the wave and of the spectrum", "[model]")
{
    // With everything at zero, only the biases of the last layers reach the answer: each output is one constant, on the
    // scale of the song. So the whole answer is known, and any output in the wrong place shows.
    auto weights = parametersOfGraph();
    auto &waveBias = weights.at("tdecoder.3.conv_tr.bias").values;
    auto &spectrumBias = weights.at("decoder.3.conv_tr.bias").values;
    REQUIRE(waveBias.size() == 2 * kStems);
    REQUIRE(spectrumBias.size() == 4 * kStems);
    for (std::size_t i = 0; i < waveBias.size(); ++i)
        waveBias[i] = 0.1f * static_cast<float>(i + 1);
    for (std::size_t i = 0; i < spectrumBias.size(); ++i)
        spectrumBias[i] = 0.05f * static_cast<float>(i) - 0.3f;
    const auto waveBiases = waveBias, spectrumBiases = spectrumBias;
    const auto model = makeHtdemucs(weights);
    weights.clear();

    constexpr auto side = static_cast<std::size_t>(kSegmentFrames);
    constexpr auto plane = SegmentSpectrum::kValues;
    // The model takes one side after the other.
    auto mix = test::noise(kSegmentFrames, 2).samples;
    for (auto &sample : mix)
        sample += 0.25f;
    std::vector<float> stems(kStems * mix.size());

    SegmentSpectrum spectrum;
    std::vector<float> bins(4 * plane);
    for (std::size_t channel = 0; channel < 2; ++channel)
        spectrum.forward(std::span(mix).subspan(channel * side, side),
                         std::span(bins).subspan(2 * channel * plane, plane),
                         std::span(bins).subspan((2 * channel + 1) * plane, plane));
    const auto wave = statistics(mix), scale = statistics(bins);
    std::vector<float> expected;
    for (std::size_t i = 0; i < waveBiases.size(); ++i)
    {
        std::vector<float> sound(side, static_cast<float>(waveBiases[i] * wave.deviation + wave.mean));
        const auto part = [&](std::size_t index) {
            return std::vector<float>(plane, static_cast<float>(spectrumBiases[index] * scale.deviation + scale.mean));
        };
        spectrum.addInverse(part(2 * i), part(2 * i + 1), sound);
        expected.insert(expected.end(), sound.begin(), sound.end());
    }

    // Twice, because it keeps its buffers from one segment to the next.
    for (int segment = 0; segment < 2; ++segment)
    {
        std::ranges::fill(stems, 9.0f);
        model->run(mix, stems);
        double worst = 0, largest = 0;
        for (std::size_t i = 0; i < stems.size(); ++i)
        {
            worst = std::max<double>(worst, std::abs(stems[i] - expected[i]));
            largest = std::max<double>(largest, std::abs(expected[i]));
        }
        CAPTURE(segment, worst, largest);
        // Single precision, relative to the peaks that a constant spectrum gives.
        CHECK(worst < 1e-5 * largest);
    }
}

// Limits the whole process, so it runs in one of its own.
TEST_CASE("Running out of memory while the model opens or works is not just any failure", "[.memory]")
{
    constexpr std::uint64_t kMiB = 1024 * 1024, kPlenty = 64 * 1024 * kMiB;
    const auto weights = parametersOfGraph();
    std::vector<float> mix(2 * kSegmentFrames), stems(kStems * mix.size());

    // Opening takes about 750 MiB in all.
    test::limitMemory(500 * kMiB);
    CHECK_THROWS_AS(makeHtdemucs(weights), std::bad_alloc);

    test::limitMemory(kPlenty);
    const auto model = makeHtdemucs(weights);
    // A segment takes about 2.5 GiB in all.
    test::limitMemory(1200 * kMiB);
    CHECK_THROWS_AS(model->run(mix, stems), std::bad_alloc);
    test::limitMemory(kPlenty);
}
