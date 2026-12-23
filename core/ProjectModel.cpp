#include "ProjectModel.h"

#include <cmath>
#include <cstddef>
#include <juce_core/juce_core.h>

namespace deejai
{
namespace
{
bool isLowerHex(char c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
}
} // namespace

const std::vector<EffectTypeSpec> &effectTypes()
{
    static const std::vector<EffectTypeSpec> kTypes = {
        {
            "eq3",
            {
                // Deep enough to hold a song's bass under another's. -24 dB would still be heard.
                {"lowGainDb", -48.0, 24.0, 0.0, true},
                {"midGainDb", -24.0, 24.0, 0.0, true},
                {"highGainDb", -24.0, 24.0, 0.0, true},
                {"lowFreqHz", 20.0, 1000.0, 200.0},
                {"highFreqHz", 1000.0, 20000.0, 4000.0},
            },
        },
        {
            "compressor",
            {
                {"thresholdDb", -60.0, 0.0, -18.0},
                {"ratio", 1.0, 20.0, 4.0},
                {"attackMs", 0.1, 500.0, 10.0},
                {"releaseMs", 5.0, 2000.0, 100.0},
                {"makeupGainDb", -24.0, 24.0, 0.0},
            },
        },
        {
            "reverb",
            {
                {"roomSize", 0.0, 1.0, 0.5},
                {"damping", 0.0, 1.0, 0.5},
                {"wetMix", 0.0, 1.0, 0.25},
            },
        },
        {
            "delay",
            {
                {"timeMs", 1.0, 2000.0, 250.0},
                {"feedback", 0.0, 0.95, 0.35},
                {"wetMix", 0.0, 1.0, 0.25},
            },
        },
        {
            "highpass",
            {
                {"cutoffHz", 20.0, 20000.0, 80.0},
                {"q", 0.1, 10.0, 0.707},
            },
        },
        {
            "lowpass",
            {
                {"cutoffHz", 20.0, 20000.0, 12000.0},
                {"q", 0.1, 10.0, 0.707},
            },
        },
        {
            "limiter",
            {
                {"ceilingDb", -24.0, 0.0, -1.0},
                {"releaseMs", 5.0, 1000.0, 50.0},
            },
        },
    };
    return kTypes;
}

const EffectTypeSpec *findEffectType(std::string_view type)
{
    for (const auto &spec : effectTypes())
    {
        if (spec.type == type)
            return &spec;
    }
    return nullptr;
}

const EffectParamSpec *findEffectParam(const EffectTypeSpec &spec, std::string_view paramName)
{
    for (const auto &param : spec.params)
    {
        if (param.name == paramName)
            return &param;
    }
    return nullptr;
}

Id generateId()
{
    return juce::Uuid().toDashedString().toLowerCase().toStdString();
}

bool isValidUuid(std::string_view id)
{
    if (id.size() != 36)
        return false;

    for (std::size_t i = 0; i < id.size(); ++i)
    {
        if (i == 8 || i == 13 || i == 18 || i == 23)
        {
            if (id[i] != '-')
                return false;
        }
        else if (!isLowerHex(id[i]))
        {
            return false;
        }
    }
    return true;
}

bool isValidTimeSignatureDenominator(int denominator)
{
    switch (denominator)
    {
    case 1:
    case 2:
    case 4:
    case 8:
    case 16:
    case 32:
        return true;
    default:
        return false;
    }
}

std::optional<double> samplesToBeats(std::int64_t samples, int sampleRate, double bpm)
{
    if (samples < 0 || sampleRate <= 0 || !std::isfinite(bpm) || bpm <= 0.0)
        return std::nullopt;

    const long double seconds = static_cast<long double>(samples) / static_cast<long double>(sampleRate);
    const long double beats = seconds * (static_cast<long double>(bpm) / 60.0L);
    const double result = static_cast<double>(beats);
    if (!std::isfinite(result))
        return std::nullopt;
    return normalizeZero(result);
}

double normalizeZero(double value)
{
    return value == 0.0 ? 0.0 : value;
}

double quantizeDouble(double value)
{
    if (!std::isfinite(value))
        return value;

    // JUCE's juce::var compares doubles with an absolute tolerance of
    // std::numeric_limits<double>::epsilon() (~2.22e-16), causing
    // ValueTree::setProperty to ignore sub-epsilon writes and desynchronize
    // UndoManager/CommandBus. Quantizing to 1e-9 guarantees distinct stored
    // values always differ by >> epsilon. For |value| >= 2^22 (~4.19e6), the
    // IEEE-754 ULP is already >= 2^-30 (~9.31e-10 >> epsilon), and skipping the
    // multiply avoids overflow/precision loss while keeping quantizeDouble
    // strictly idempotent across all finite doubles.
    // Use the exact integer 1e9 rather than 1.0 / 1e-9 (since 1e-9 is not exact
    // in binary64) so integer and simple decimal values round-trip bit-exactly.
    constexpr double kScale = 1e9;
    constexpr double kMaxQuantizableMagnitude = 4194304.0; // 2^22
    if (std::abs(value) >= kMaxQuantizableMagnitude)
        return normalizeZero(value);

    return normalizeZero(std::round(value * kScale) / kScale);
}
} // namespace deejai
