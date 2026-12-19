#include "Fixture.h"
#include "Observe.h"
#include "Wasapi.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <juce_audio_devices/juce_audio_devices.h>
#include <string_view>

struct Player : juce::AudioIODeviceCallback
{
    juce::AudioBuffer<float> source{1, Fixture::frames};
    int cursor = 0;
    int callbacks = 0;

    explicit Player(const Fixture &f)
    {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> reader(
            format.createReaderFor(new juce::MemoryInputStream(f.wav.getData(), f.wav.getDataSize(), false), true));
        if (!reader || reader->lengthInSamples != Fixture::frames ||
            !reader->read(&source, 0, Fixture::frames, 0, true, false))
            throw std::runtime_error("WAV decode failed");
    }

    void audioDeviceAboutToStart(juce::AudioIODevice *) override
    {
        cursor = callbacks = 0;
    }
    void audioDeviceStopped() override
    {
    }

    void audioDeviceIOCallbackWithContext(const float *const *, int, float *const *outputs, int channels, int frames,
                                          const juce::AudioIODeviceCallbackContext &) override
    {
        ++callbacks;
        for (int i = 0; i < frames; ++i)
        {
            const auto sample = source.getSample(0, cursor);
            for (int ch = 0; ch < channels; ++ch)
                if (outputs[ch])
                    outputs[ch][i] = sample;
            if (++cursor == Fixture::frames)
                cursor = 0;
        }
    }
};

int runOffline(const Fixture &fixture, Player &player, const ControlReport &controls)
{
    Counts measured;
    std::array<float, Fixture::block> block{};
    auto *output = block.data();
    float maxError = 0.0f;
    double sqError = 0.0;

    for (int offset = 0; offset < Fixture::frames; offset += Fixture::block)
    {
        const int count = std::min(Fixture::block, Fixture::frames - offset);
        activeCounts = &measured;
        player.audioDeviceIOCallbackWithContext(nullptr, 0, &output, 1, count, {});
        activeCounts = nullptr;
        for (int i = 0; i < count; ++i)
        {
            const float diff =
                output[static_cast<std::size_t>(i)] - fixture.reference[static_cast<std::size_t>(offset + i)];
            maxError = std::max(maxError, std::abs(diff));
            sqError += static_cast<double>(diff) * static_cast<double>(diff);
        }
    }

    const double rmsError = std::sqrt(sqError / Fixture::frames);
    constexpr float tolerance = 1e-7f;
    std::cout << "{\"engine\":\"minimal\",\"frames\":" << Fixture::frames << ",\"callbacks\":" << player.callbacks
              << ",\"max_error\":" << maxError << ",\"rms_error\":" << rmsError << ",\"tolerance\":" << tolerance
              << ",\"audio_thread\":";
    writeCountsJson(std::cout, measured);
    std::cout << ",\"controls\":";
    controls.writeJson(std::cout);
    std::cout << "}\n";

    const bool ok = maxError <= tolerance && measured.totalAllocations() == 0 && measured.totalLocks() == 0 &&
                    measured.waits == 0 && controls.allRequiredPassed();
    return ok ? 0 : 1;
}

int main(int argc, char **argv)
{
    initObserver();
    const auto controls = runControls();
    Fixture fixture;
    Player player(fixture);
    if (argc == 1)
        return runOffline(fixture, player, controls);
#if JUCE_WINDOWS
    if (argc >= 2 && std::string_view(argv[1]) == "--wasapi")
    {
        const int seconds = (argc >= 3) ? std::atoi(argv[2]) : 0;
        const int duration = seconds > 0 ? seconds : 5;
        const bool withInput = std::string_view(argv[argc - 1]) == "--with-input";
        juce::ScopedJuceInitialiser_GUI init;
        return runWasapi("minimal", player, controls, duration, withInput);
    }
#endif
    return 2;
}
