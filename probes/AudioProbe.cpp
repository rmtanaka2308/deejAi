#include "Fixture.h"
#include "Observe.h"
#include "Wasapi.h"
#include <juce_audio_devices/juce_audio_devices.h>
#include <array>
#include <cstdlib>
#include <iostream>
#include <mutex>
#include <new>
#include <thread>

struct Player : juce::AudioIODeviceCallback {
    juce::AudioBuffer<float> source{1, Fixture::frames};
    int cursor = 0, callbacks = 0;
    explicit Player(const Fixture& f) {
        juce::WavAudioFormat format;
        std::unique_ptr<juce::AudioFormatReader> reader(format.createReaderFor(
            new juce::MemoryInputStream(f.wav.getData(), f.wav.getDataSize(), false), true));
        if (!reader || reader->lengthInSamples != Fixture::frames ||
            !reader->read(&source, 0, Fixture::frames, 0, true, false))
            throw std::runtime_error("WAV decode failed");
    }
    void audioDeviceAboutToStart(juce::AudioIODevice*) override { cursor = callbacks = 0; }
    void audioDeviceStopped() override {}
    void audioDeviceIOCallbackWithContext(const float* const*, int, float* const* outputs, int channels,
                                          int frames, const juce::AudioIODeviceCallbackContext&) override {
        ++callbacks;
        for (int i = 0; i < frames; ++i) {
            const auto sample = source.getSample(0, cursor);
            for (int ch = 0; ch < channels; ++ch) if (outputs[ch]) outputs[ch][i] = sample;
            if (++cursor == Fixture::frames) cursor = 0;
        }
    }
};

int offline(const Fixture& fixture, Player& player) {
    Counts measured;
    auto [controlAlloc,controlLocks] = control();
    std::array<float, Fixture::block> block;
    auto* output = block.data();
    float error = 0;
    for (int offset = 0; offset < Fixture::frames; offset += Fixture::block) {
        const int count = std::min(Fixture::block, Fixture::frames - offset);
        activeCounts = &measured;
        player.audioDeviceIOCallbackWithContext(nullptr, 0, &output, 1, count, {});
        activeCounts = nullptr;
        for (int i = 0; i < count; ++i)
            error = std::max(error, std::abs(output[i] - fixture.reference[offset+i]));
    }
    auto [allocations,locks] = measured;
    constexpr float tolerance = 1e-7f;
    std::cout << "{\"frames\":" << Fixture::frames << ",\"callbacks\":" << player.callbacks
              << ",\"max_error\":" << error << ",\"allocations\":" << allocations << ",\"locks\":" << locks
              << ",\"control_allocations\":" << controlAlloc << ",\"control_locks\":" << controlLocks << "}\n";
    return !(error <= tolerance && allocations == 0 && locks == 0 && controlAlloc == 1 && controlLocks == 1);
}

int main(int argc, char** argv) {
    Fixture fixture;
    Player player(fixture);
    if (argc == 1) return offline(fixture, player);
#if JUCE_WINDOWS
    if (argc == 2 && std::string_view(argv[1]) == "--wasapi") {
        juce::ScopedJuceInitialiser_GUI init;
        return wasapi(player);
    }
#endif
    return 2;
}


