#pragma once
#include "JobManager.h"
#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace deejai
{
// Reads what is known about the songs of the open project (RF-16, RF-18). The analysis is not part of the project:
// reading it never changes the revision or the undo history. Message thread only, and never touches the disk.
// Samples count from the start of the imported WAV.
class SongAnalyses
{
  public:
    enum class State
    {
        None,
        Pending,
        Ready,
        Failed,
    };
    struct Key
    {
        // Named as in the contract.
        std::string tonic, mode, camelot;
        // The Camelot codes that fit this key, itself included.
        std::vector<std::string> matches;
        // How much of the song agrees with the key, from 0 to 1. Absent in songs too short to compare.
        std::optional<double> agreement;
    };
    struct Summary
    {
        int sampleRate = 0;
        std::int64_t durationSamples = 0;
        // Absent when the song has no beat.
        std::optional<double> bpm;
        std::optional<int> beatsPerBar;
        // How far the beat can be trusted, named as in the contract, and the share of the song in the main tempo.
        std::string beatPattern;
        double steadyShare = 0;
        std::optional<Key> key;
    };
    struct Range
    {
        std::int64_t startSample = 0;
        // Exclusive.
        std::int64_t endSample = 0;
    };
    using Block = std::pair<std::int64_t, std::int64_t>;
    // Whatever starts inside a range.
    struct Detail
    {
        std::vector<std::int64_t> beats, downbeats;
        // Start and exclusive end.
        std::vector<Block> blocks8, blocks16, blocks32;
        // Start of each window and its RMS in dBFS.
        std::vector<std::pair<std::int64_t, double>> energy;
    };
    struct Status
    {
        State state = State::None;
        // While pending: the job to follow or cancel.
        std::optional<Id> jobId;
        std::optional<JobError> error;
        std::optional<Summary> summary;
        // Only when ready and asked for.
        std::optional<Detail> detail;
    };
    // How strong the song is in each bar of the Sala over time (RF-30). It does not wait for the rest.
    struct Spectrum
    {
        // Never Failed: without the levels the song plays the same, and the bars just stay still.
        State state = State::None;
        // The others only have something when it is ready. Step n is the sound around n / stepsPerSecond seconds.
        int stepsPerSecond = 0;
        std::int64_t firstStep = 0;
        // Bar b goes from edge b to edge b + 1, from the lowest sounds to the highest.
        std::vector<int> edgesHz;
        // One level for each bar, step after step, in units of unitDb above silence.
        double unitDb = 0;
        std::vector<std::uint8_t> levels;
    };

    virtual ~SongAnalyses() = default;
    virtual Status read(const Id &mediaId, const std::optional<Range> &range) const = 0;
    // The steps inside the range. Reading a song that has no levels yet is what asks for them.
    virtual Spectrum readSpectrum(const Id & /*mediaId*/, const Range & /*range*/)
    {
        return {};
    }
};
} // namespace deejai
