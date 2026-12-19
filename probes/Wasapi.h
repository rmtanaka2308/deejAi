#pragma once
#include "Fixture.h"
#include <juce_audio_devices/juce_audio_devices.h>
#include <iostream>
#include <thread>

#if JUCE_WINDOWS
// Keep the captured input in RAM only. A physical output-to-input cable provides the return path.
struct Loopback : juce::AudioIODeviceCallback {
    juce::AudioIODeviceCallback& renderer;
    std::array<float, 1024> marker{};
    std::array<float, 16384> captured{};
    static constexpr int start = Fixture::rate;
    int position{}, callbacks{};
    explicit Loopback(juce::AudioIODeviceCallback& r) : renderer(r) {
        uint32_t state = 17;
        for (auto& v : marker) {
            state = 1664525u * state + 1013904223u;
            v = state >> 31 ? 0.007f : -0.007f;
        }
    }
    void audioDeviceAboutToStart(juce::AudioIODevice* d) override { renderer.audioDeviceAboutToStart(d); }
    void audioDeviceStopped() override { renderer.audioDeviceStopped(); }
    void audioDeviceIOCallbackWithContext(const float* const* in, int ni, float* const* out, int no,
                                         int n, const juce::AudioIODeviceCallbackContext& ctx) override {
        renderer.audioDeviceIOCallbackWithContext(nullptr, 0, out, no, n, ctx);
        ++callbacks;
        for (int i = 0; i < n; ++i, ++position) {
            int offset = position - start;
            if (ni && in[0] && offset >= 0 && offset < static_cast<int>(captured.size()))
                captured[offset] = in[0][i];
            for (int ch = 0; ch < no; ++ch) if (out[ch]) {
                float value = offset >= 0 && offset < static_cast<int>(marker.size()) ? marker[offset] : out[ch][i];
                out[ch][i] = std::isfinite(value) ? std::clamp(value, -0.009f, 0.009f) : 0.0f;
            }
        }
    }
    int latency() const {
        int best = -1;
        double highest = 0.65;
        for (int lag = 0; lag <= static_cast<int>(captured.size() - marker.size()); ++lag) {
            double dot = 0, energy = 0;
            for (size_t i = 0; i < marker.size(); ++i) {
                const float v = captured[i + lag];
                dot += v * marker[i];
                energy += v * v;
            }
            if (energy < 1e-10) continue;
            const double score = std::abs(dot) / std::sqrt(energy * marker.size() * 0.007 * 0.007);
            if (score > highest) { highest = score; best = lag; }
        }
        return best;
    }
};

inline bool measure(juce::WASAPIDeviceMode mode, juce::AudioIODeviceCallback& player) {
    std::unique_ptr<juce::AudioIODeviceType> type(juce::AudioIODeviceType::createAudioIODeviceType_WASAPI(mode));
    type->scanForDevices();
    auto defaultName = [&](bool input) { return type->getDeviceNames(input)[type->getDefaultDeviceIndex(input)]; };
    juce::BigInteger inputs, outputs;
    inputs.setBit(0);
    outputs.setRange(0, 2, true);
    auto open = [&](bool duplex) {
        std::unique_ptr<juce::AudioIODevice> d(type->createDevice(defaultName(false), duplex ? defaultName(true) : juce::String{}));
        if (d && d->open(duplex ? inputs : juce::BigInteger{}, outputs, Fixture::rate, Fixture::block).isNotEmpty()) d.reset();
        return d;
    };
    auto device = open(true);
    if (!device) device = open(false);
    if (!device) { std::cout << "{\"status\":\"open_failed\"}"; return false; }
    Loopback capture(player);
    const int before = device->getXRunCount();
    device->start(&capture);
    std::this_thread::sleep_for(std::chrono::seconds(8));
    device->stop();
    const int after = device->getXRunCount();
    const int latency = capture.latency();
    std::cout << "{\"rate_hz\":" << device->getCurrentSampleRate() << ",\"buffer_frames\":"
              << device->getCurrentBufferSizeSamples() << ",\"driver_output_latency_frames\":"
              << device->getOutputLatencyInSamples() << ",\"callbacks\":" << capture.callbacks
              << ",\"loopback_roundtrip_frames\":" << (latency >= 0 ? std::to_string(latency) : "null")
              << ",\"xruns\":" << (before >= 0 && after >= before ? std::to_string(after-before) : "null") << "}";
    device->close();
    return capture.callbacks > 0;
}
inline int wasapi(juce::AudioIODeviceCallback& player) {
    std::cout << "{\"shared\":";
    auto shared = measure(juce::WASAPIDeviceMode::shared, player);
    std::cout << ",\"exclusive\":";
    auto exclusive = measure(juce::WASAPIDeviceMode::exclusive, player);
    std::cout << "}\n";
    return !(shared && exclusive);
}
#endif
