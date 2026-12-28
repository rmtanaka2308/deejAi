#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <limits>
#include <string>
#include <vector>

namespace deejai::media::test
{
// While it exists, keeps the names of the files that waited for the storage device, in order. One at a time.
class DeviceWaits
{
  public:
    DeviceWaits();
    ~DeviceWaits();

    DeviceWaits(const DeviceWaits &) = delete;
    DeviceWaits &operator=(const DeviceWaits &) = delete;

    std::vector<std::string> names() const;
};

struct ReadWavResult
{
    bool ok = false;
    int sampleRate = 0;
    int channels = 0;
    int bitsPerSample = 0;
    bool isFloat = false;
    bool isRf64 = false;
    std::int64_t numFrames = 0;
    std::vector<float> interleaved; // numFrames * channels
    std::string error;
};

// Reads a WAV or RF64 file using JUCE's WavAudioFormatReader to verify full
// compatibility with the rest of the studio audio stack.
ReadWavResult readWavWithJuce(const std::filesystem::path &path);

// Checks the raw RIFF/RF64 header tag at offset 0 of a file.
std::string readFourCc(const std::filesystem::path &path);

// Computes lowercase hex SHA-256 of a file directly using FFmpeg's AVSHA
// (reference helper for test assertions).
std::string referenceSha256(const std::filesystem::path &path);

// Generates synthetic PCM WAV (16-bit signed or 32-bit float) directly in C++.
void writePcmWavFile(const std::filesystem::path &path, int sampleRate, int channels,
                     const std::vector<float> &interleaved, bool asFloat32 = false);

// Encodes synthetic interleaved float samples using FFmpeg's native encoders:
//   - "flac": FLAC file
//   - "aac":  AAC in MP4 container (with encoder priming/padding edit list)
//   - "alac": ALAC in MP4/M4A container
void encodeAudioWithFfmpeg(const std::filesystem::path &path, const std::string &formatTag, int sampleRate,
                           int channels, const std::vector<float> &interleaved, bool withTags = false);

// Generates an MP4 file with a synthetic MPEG-4 video stream and an optional
// native AAC audio stream. If audioStartOffsetSec > 0, audio timestamps start
// after video time 0 so relative offset preservation can be tested.
void generateMp4VideoFile(const std::filesystem::path &path, double videoDurationSec, bool includeAudio,
                          int audioSampleRate = 48000, int audioChannels = 2, double audioFreqHz = 440.0,
                          double audioStartOffsetSec = 0.0);

// Generates a multi-minute FLAC file streaming frame-by-frame (low memory)
// for cancellation latency and bounded-memory streaming tests.
void generateLongFlacFile(const std::filesystem::path &path, int sampleRate, int channels, double durationSec,
                          double freqHz = 220.0);

// Generates a tiny Matroska file with a short valid audio prefix followed by
// dozens of corrupted packets claiming large durations, to test the total
// damage-silence cap against disk-filling attacks.
void generateCorruptSilenceFloodMkv(const std::filesystem::path &path, int sampleRate, int channels,
                                    int corruptPacketCount, double packetDurationSec);

// Generates a healthy Matroska file whose packets each bundle two consecutive
// FLAC frames together so libavcodec emits multiple AVFrames per AVPacket
// (leaving the second frame's PTS as AV_NOPTS_VALUE per libavcodec/decode.c).
void generateMultiFramePacketMkv(const std::filesystem::path &path, int sampleRate, int channels,
                                 const std::vector<float> &interleaved);

enum class PtsPerturbationMode
{
    None,
    AlternatingDelayMs,
    PseudoRandomJitterMs,
    LinearDriftFraction,
};

// Generates a healthy sparse Matroska file with FLAC audio in [0, seg1Sec),
// a clean timestamp pause of pauseSec (no corrupt packets), and optional audio in
// [seg1Sec + pauseSec, seg1Sec + pauseSec + seg2Sec) containing a sharp click
// at clickOffsetInSeg2Sec into the second segment (or at clickOffsetInSeg2Sec
// into seg1 when seg2Sec <= 0).
void generatePausedMkv(const std::filesystem::path &path, int sampleRate, int channels, double seg1Sec, double pauseSec,
                       double seg2Sec, double clickOffsetInSeg2Sec);

void generatePerturbedMkv(const std::filesystem::path &path, int sampleRate, int channels, double seg1Sec,
                          double pauseSec, double seg2Sec, double clickOffsetInSeg2Sec, PtsPerturbationMode mode,
                          double param, std::uint32_t seed = 0xDEED1234U, bool corruptFirstSeg2Packet = false);

// Generates a Matroska file whose very first audio packet (at audioStartOffsetSec,
// lasting corruptFirstDurationSec) is undecodable garbage, followed by valid FLAC
// frames containing a sharp click at clickTimeFromZeroSec. Optionally includes an
// MPEG-4 video stream starting at t = 0.
void generateLeadingCorruptMkv(const std::filesystem::path &path, int sampleRate, int channels, bool includeVideo,
                               double videoDurationSec, double audioStartOffsetSec, double corruptFirstDurationSec,
                               double validDurationSec, double clickTimeFromZeroSec);

// A mono Matroska recording whose packet timestamps can be wrong while its samples are right,
// like the files browsers and phones produce.
struct MkvRecording
{
    struct Segment
    {
        double startSec;
        double durationSec; // A whole number of packets.
    };

    int sampleRate = 8000;
    int samplesPerPacket = 480; // 60 ms, what Chrome's MediaRecorder writes.
    std::vector<Segment> segments;
    double clickSec = 0.0;

    // Milliseconds added to the timestamp of a packet recorded at `sec`. May be negative.
    std::function<double(std::int64_t packet, double sec)> timestampErrorMs;
    // Packets left out of the file without any sign of damage.
    std::function<bool(std::int64_t packet)> isLost;
    // Packets whose bytes cannot be decoded.
    std::function<bool(std::int64_t packet)> isCorrupt;
    // From this packet on, the same sound comes in two channels.
    std::int64_t stereoFromPacket = std::numeric_limits<std::int64_t>::max();
    // Adds a video stream that starts at 0.
    bool withVideo = false;
    // Leaves the duration out of the header, as a live recording does.
    bool omitDuration = false;
};

// What a perfect import of the recording yields: a tone with one click, and silence between segments.
std::vector<float> recordedAudio(const MkvRecording &recording);

void generateRecordingMkv(const std::filesystem::path &path, const MkvRecording &recording);

enum class DrumHit
{
    Hat,
    Kick,
    Snare,
    Downbeat,
};

// Overwrites 100 ms of mono with one hit of the F1-15 click pattern, quantized like
// the PCM16 WAV used to run its reference CLI. Returns false when the hit does not fit.
bool setDrumHit(std::vector<float> &mono, int sampleRate, double seconds, DrumHit hit);

struct DrumBeat
{
    double seconds;
    int position; // 0 is the first beat of a bar.
};

void addBeats(std::vector<DrumBeat> &beats, double start, double bpm, int count, int position = 0);

// Plays one hit per beat of a 4/4 bar, with a hat between beats.
std::vector<float> drumTrack(int sampleRate, double seconds, const std::vector<DrumBeat> &beats);

// Adds a sustained A minor chord that swells slowly, so nothing in it marks a beat.
void addPad(std::vector<float> &mono, int sampleRate);

// DSP measurement helpers for Catch2 assertions.
std::vector<float> generateSine(int sampleRate, int channels, std::int64_t frames, double freqHz,
                                double amplitude = 0.5);
std::vector<float> generateClick(int sampleRate, int channels, std::int64_t frames, std::int64_t clickCenterFrame,
                                 double amplitude = 0.9);
double estimateDominantFrequencyHz(const std::vector<float> &interleaved, int channels, int channelIndex,
                                   int sampleRate, std::int64_t startFrame, std::int64_t frameCount);
double measurePeakAmplitude(const std::vector<float> &interleaved, int channels, int channelIndex,
                            std::int64_t startFrame, std::int64_t frameCount);
double measureRmsAmplitude(const std::vector<float> &interleaved, int channels, int channelIndex,
                           std::int64_t startFrame, std::int64_t frameCount);
std::int64_t findPeakFrame(const std::vector<float> &interleaved, int channels, int channelIndex,
                           std::int64_t startFrame, std::int64_t frameCount);
bool hasSilentGap(const std::vector<float> &interleaved, int channels, std::int64_t startFrame, std::int64_t frameCount,
                  std::int64_t minSilentFrames, float threshold = 1e-4f);

struct Onset
{
    double frame = 0; // where the burst rises through half its peak
    double peak = 0;
};

// Level of one frequency over a sliding 0.5 ms window, the same meter as the F1-14 report.
Onset findOnset(const std::vector<float> &stereo, int channel, double expected, double hz, int rate);

// Memory in use now. The peak since the process started would also count the fixtures.
std::int64_t residentBytes();

// Returns a unique temporary directory under system temp and removes it on destruction.
class ScopedTempDir
{
  public:
    explicit ScopedTempDir(const std::string &prefix);
    ~ScopedTempDir();

    ScopedTempDir(const ScopedTempDir &) = delete;
    ScopedTempDir &operator=(const ScopedTempDir &) = delete;

    const std::filesystem::path &path() const noexcept
    {
        return path_;
    }

  private:
    std::filesystem::path path_;
};

std::filesystem::path testDataDir();
std::filesystem::path beatModelPath();
} // namespace deejai::media::test
