#pragma once

#include "Transition.h"

#include <filesystem>
#include <optional>
#include <string>

// Listening program of F1-18: joins two songs in a WAV, so the alignment can be judged by ear before the project format
// for transitions is decided (ADR 0009). It is disposable. It registers the stretched song as ordinary media, which the
// real assembly in mix/ must not do, and leaves the repository when that assembly arrives. The math in mix/ stays.
namespace deejai::probe
{
struct SpliceOptions
{
    std::filesystem::path first, second;
    // Never replaces a file that exists.
    std::filesystem::path output;
    mix::TransitionOptions transition{};
    // Adds a click on every beat of the first song, while it plays.
    bool clicks = false;
    // Where the temporary folder is created. It is gone when spliceSongs returns, with or without a WAV.
    std::filesystem::path workFolder = std::filesystem::temp_directory_path();
};

struct SpliceReport
{
    // What the program prints, in Portuguese. Never has the name or the path of a song.
    std::string text;
    // When false, text says why and there is no output file.
    bool written = false;
    // Absent when a song could not be read.
    std::optional<mix::TransitionPlan> plan;
    // Where the first song starts to fade and where the second one starts to play, in samples of the output. The same
    // point when they play together.
    std::int64_t fadeOutStart = 0, secondStart = 0;
    // How much the master went down to keep the peak below full scale. Zero when that was not needed.
    double loweredDb = 0;
};

SpliceReport spliceSongs(const SpliceOptions &options);
} // namespace deejai::probe
