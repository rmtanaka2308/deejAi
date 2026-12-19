#pragma once
#include <juce_audio_formats/juce_audio_formats.h>
#include <cmath>
#include <numbers>
#include <stdexcept>
#include <vector>

struct Fixture {
    static constexpr int rate = 48000, frames = rate, block = 256;
    std::vector<float> reference;
    juce::MemoryOutputStream wav;
    Fixture() {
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
        for (int i = 0; i < frames; ++i) {
            auto sample = static_cast<short>(std::lround(256 * std::sin(2 * std::numbers::pi * 440 * i / rate)));
            wav.writeShort(sample);
            reference.push_back(sample / 32768.0f);
        }
    }
};
