#pragma once
#include <cmath>
#include <cstdint>
#include <juce_audio_formats/juce_audio_formats.h>
#include <numbers>
#include <stdexcept>
#include <vector>

struct Fixture
{
    static constexpr int rate = 48000;
    static constexpr int frames = rate;
    static constexpr int block = 256;
    static constexpr double bpm = 120.0;
    // Amplitude 256 / 32768 = 0.0078125 (~ -42.14 dBFS), safely below the -40 dBFS cap.
    static constexpr int peakInt16 = 256;
    static constexpr float ceiling = 0.009f; // ~ -40.92 dBFS

    std::vector<float> reference;
    juce::MemoryOutputStream wav;

    Fixture()
    {
        wav.write("RIFF", 4);
        wav.writeInt(36 + frames * 2);
        wav.write("WAVEfmt ", 8);
        wav.writeInt(16);
        wav.writeShort(1);
        wav.writeShort(1);
        wav.writeInt(rate);
        wav.writeInt(rate * 2);
        wav.writeShort(2);
        wav.writeShort(16);
        wav.write("data", 4);
        wav.writeInt(frames * 2);
        reference.reserve(static_cast<std::size_t>(frames));
        for (int i = 0; i < frames; ++i)
        {
            const auto sample =
                static_cast<std::int16_t>(std::lround(peakInt16 * std::sin(2.0 * std::numbers::pi * 440.0 * i / rate)));
            wav.writeShort(sample);
            reference.push_back(static_cast<float>(sample) / 32768.0f);
        }
    }

    bool writeWavTo(const juce::File &file) const
    {
        return file.replaceWithData(wav.getData(), wav.getDataSize());
    }
};
