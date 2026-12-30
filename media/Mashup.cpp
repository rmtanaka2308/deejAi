#include "Mashup.h"

#include "ClipTime.h"
#include "Loudness.h"
#include "MediaImporter.h"
#include "PlatformFile.h"
#include "ProjectModel.h"
#include "TimeStretch.h"
#include "Utf8.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <exception>
#include <numeric>
#include <span>
#include <system_error>
#include <thread>
#include <utility>
#include <vector>

namespace deejai::media
{
namespace
{
namespace fs = std::filesystem;
using Code = MashupErrorCode;

constexpr std::size_t kBlockFrames = 4096;
// Long enough not to click, and short enough to keep the hit of the first beat.
constexpr double kFadeSeconds = 0.005;
// The stretcher blends 120 ms at a time. With what comes before and after the part, its edges sound like its middle.
constexpr double kMarginSeconds = 0.25;
constexpr double kMaxLengthErrorSeconds = 0.01;
// Where the peak goes when the sum passes full scale. The rest is for the rounding to 32 bits.
constexpr double kPeakWhenLoud = 0.99;

// How far the work is when each part ends.
constexpr double kVoiceRead = 0.3, kVoiceCut = 0.33, kVoiceStretched = 0.6, kBackingRead = 0.85, kLevelled = 0.9,
                 kPeakFound = 0.95;

struct Cancelled
{
};

struct Failure
{
    Code code;
    std::string message;
};

void check(bool ok, Code code, const std::string &message)
{
    if (!ok)
        throw Failure{code, message};
}

double factorOf(double db)
{
    return std::pow(10, db / 20);
}

class Control
{
  public:
    explicit Control(const MashupOptions &options) : options_(options)
    {
    }

    bool cancelled()
    {
        return cancelled_ = cancelled_ || (options_.isCancelled && options_.isCancelled());
    }

    void poll()
    {
        if (cancelled())
            throw Cancelled{};
    }

    void report(double progress)
    {
        if (cancelled_ || !(progress > progress_))
            return;
        progress_ = progress;
        if (options_.onProgress)
            options_.onProgress(progress_);
    }

    std::function<void(double)> between(double from, double to)
    {
        return [this, from, to](double fraction) { report(std::lerp(from, to, fraction)); };
    }

  private:
    const MashupOptions &options_;
    bool cancelled_ = false;
    double progress_ = 0;
};

// Next to the output. Deletes itself on every way out, so nothing in it waits for the disk.
class WorkFolder
{
  public:
    explicit WorkFolder(const fs::path &parent)
    {
        auto id = generateId();
        std::erase(id, '-');
        // The name that the rest of media/ gives to what is half made.
        path = detail::toNativeLongPath(parent / (".deejai-media-" + id + ".tmp"));
        std::error_code error;
        fs::create_directory(path, error);
        check(!error, Code::WriteFailed, error.message());
    }
    ~WorkFolder()
    {
        std::error_code error;
        // On Windows an antivirus may hold a new file for a moment.
        for (int attempt = 0; attempt < 5; ++attempt)
        {
            fs::remove_all(path, error);
            if (!error)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(20 << attempt));
        }
    }
    WorkFolder(const WorkFolder &) = delete;
    WorkFolder &operator=(const WorkFolder &) = delete;

    fs::path path;
};

SampleRange heardOf(const MashupPart &part)
{
    return {part.startSample, part.endSample};
}

// All that is read of the voice.
SampleRange readOf(const MashupPart &voice)
{
    return withVoiceMargin(heardOf(voice), voice.stems->sampleRate).within(voice.stems->durationSamples);
}

void checkPart(const MashupPart &part)
{
    check(part.stems != nullptr, Code::InvalidArgument, "Both songs need their stems");
    check(!part.songTitle.empty() && internal::isValidUtf8Text(part.songTitle), Code::InvalidArgument,
          "Both songs need a title in UTF-8");
    check(part.startSample >= 0 && part.startSample < part.endSample && part.endSample <= part.stems->durationSamples,
          Code::InvalidArgument, "A part is outside its song");
    const auto channels = part.stems->channels;
    check(part.stems->sampleRate > 0 && (channels == 1 || channels == 2) && std::isfinite(part.stems->gainDb),
          Code::InvalidArgument, "The stems are not described as the cache does");
}

void checkOptions(const MashupOptions &options)
{
    checkPart(options.voice);
    checkPart(options.backing);
    check(options.voice.stems->range().contains(readOf(options.voice)) &&
              options.backing.stems->range().contains(heardOf(options.backing)),
          Code::InvalidArgument, "The stems do not have all that is heard");
    check(!options.backingSongPath.empty() && !options.outputPath.empty(), Code::InvalidArgument,
          "The backing song and the output need a path");
    check(options.voiceSpeed >= kMinSpeedRatio && options.voiceSpeed <= kMaxSpeedRatio, Code::InvalidArgument,
          "The speed of the voice is out of range"); // Also refuses NaN.
    check(std::abs(static_cast<double>(options.voiceSemitones)) <= kMaxPitchSemitones, Code::InvalidArgument,
          "The pitch of the voice is out of range");
    const auto volumes = options.volumes.value_or(MashupVolumes{});
    for (const double volume : {volumes.voiceDb, volumes.baseDb})
        check(std::abs(volume) <= kMaxMashupVolumeDb, Code::InvalidArgument, "A volume is out of range");
    const auto rate = options.backing.stems->sampleRate;
    check(options.voice.stems->sampleRate == rate, Code::SourceMismatch, "The songs have different sample rates");
    const auto voiceFrames =
        static_cast<double>(options.voice.endSample - options.voice.startSample) / options.voiceSpeed;
    const auto backingFrames = static_cast<double>(options.backing.endSample - options.backing.startSample);
    check(std::abs(voiceFrames - backingFrames) <= kMaxLengthErrorSeconds * rate, Code::InvalidArgument,
          "The voice does not last as long as the base");

    std::string message;
    const auto output = detail::inspectPathNoFollow(options.outputPath, message);
    check(output != detail::PathStatus::Exists, Code::OutputAlreadyExists, "The output already exists");
    check(output != detail::PathStatus::Error, Code::WriteFailed, message);
}

void openWav(detail::WavReader &reader, const fs::path &path)
{
    std::string message;
    check(reader.open(path, kBlockFrames, message) == detail::WavOpenStatus::Ok, Code::SourceUnreadable, message);
}

void skip(detail::WavReader &reader, std::int64_t frames)
{
    std::string message;
    check(reader.skipFrames(frames, message), Code::SourceUnreadable, message);
}

void read(detail::WavReader &reader, std::span<float> block)
{
    std::string message;
    check(reader.readInterleaved(block.data(), block.size() / static_cast<std::size_t>(reader.channels()), message),
          Code::SourceUnreadable, message);
}

// The cache turned the stems down when they did not fit in 16 bits. The song itself was not. How much depends on all
// that was separated with them, so nothing may be measured before they get it back.
float volumeBack(const CachedStems &stems)
{
    return static_cast<float>(factorOf(-stems.gainDb));
}

void write(detail::WavWriter &writer, std::span<const float> block, int channels)
{
    std::string message;
    check(writer.writeInterleavedFrames(block.data(), block.size() / static_cast<std::size_t>(channels), message),
          Code::WriteFailed, message);
}

// All the vocals that there are of a song, as a WAV, because only a WAV can be read from the middle.
fs::path readVocals(const CachedStems &stems, const fs::path &output, Control &control, double from, double to)
{
    DecodeOptions options;
    options.sourcePath = stems.files[static_cast<std::size_t>(Stem::Vocals)];
    options.outputPath = output;
    options.targetSampleRate = stems.sampleRate;
    options.rebuildable = true;
    options.onProgress = control.between(from, to);
    options.isCancelled = [&] { return control.cancelled(); };
    const auto decoded = decodeToWav(options);
    if (decoded.cancelled())
        throw Cancelled{};
    if (decoded.error)
    {
        const auto code = decoded.error->code;
        throw Failure{code == DecodeErrorCode::WriteFailed     ? Code::WriteFailed
                      : code == DecodeErrorCode::InternalError ? Code::InternalError
                                                               : Code::SourceUnreadable,
                      decoded.error->message};
    }
    check(decoded.info->warningCount == 0 && !decoded.info->truncated, Code::SourceUnreadable,
          "The vocals are damaged");
    check(decoded.info->channels == stems.channels && decoded.info->durationSamples == stems.range().length() &&
              decoded.info->sourceSampleRate == stems.sampleRate,
          Code::SourceMismatch, "The vocals do not have the length, the rate or the channels of the song");
    return output;
}

struct Voice
{
    fs::path path;
    // Where the part starts in the file. Before it comes the margin.
    std::int64_t startSample = 0;
};

// The part of the voice at the speed and the pitch of the base, as loud as in its song.
Voice prepareVoice(const MashupOptions &options, const fs::path &folder, Control &control)
{
    const auto &part = options.voice;
    const auto rate = part.stems->sampleRate, channels = part.stems->channels;
    const auto [first, last] = readOf(part);
    const auto cut = folder / "part.wav";
    {
        detail::WavReader reader;
        openWav(reader, readVocals(*part.stems, folder / "voice.wav", control, 0, kVoiceRead));
        skip(reader, first - part.stems->range().startSample);
        detail::WavWriter writer(detail::Durability::Rebuildable);
        std::string message;
        check(writer.open(cut, rate, channels, 0xFFFFFFFFULL, {}, message), Code::WriteFailed, message);
        const auto factor = volumeBack(*part.stems);
        std::vector<float> block;
        for (auto at = first; at < last;)
        {
            control.poll();
            const auto frames = std::min<std::int64_t>(kBlockFrames, last - at);
            block.resize(static_cast<std::size_t>(frames * channels));
            read(reader, block);
            for (auto &sample : block)
                sample *= factor;
            write(writer, block, channels);
            at += frames;
        }
        bool usedRf64 = false;
        check(writer.finalize(usedRf64, message) &&
                  writer.publishNoOverwrite(cut, message) == detail::PublishStatus::Ok,
              Code::WriteFailed, message);
        control.report(kVoiceCut);
    }

    StretchOptions stretch;
    stretch.sourcePath = cut;
    stretch.outputPath = folder / "stretched.wav";
    stretch.speedRatio = options.voiceSpeed;
    stretch.pitchSemitones = options.voiceSemitones;
    stretch.projectSampleRate = rate;
    stretch.rebuildable = true;
    stretch.onProgress = control.between(kVoiceCut, kVoiceStretched);
    stretch.isCancelled = [&] { return control.cancelled(); };
    const auto stretched = stretchWav(stretch);
    if (stretched.cancelled())
        throw Cancelled{};
    if (stretched.error)
        throw Failure{stretched.error->code == StretchErrorCode::WriteFailed       ? Code::WriteFailed
                      : stretched.error->code == StretchErrorCode::InvalidArgument ? Code::InvalidArgument
                                                                                   : Code::InternalError,
                      stretched.error->message};
    return {stretch.outputPath, heardSample(part.startSample - first, options.voiceSpeed)};
}

// Reads the voice and the base together, from the start of the part, as many times as needed.
class Parts
{
  public:
    Parts(const MashupOptions &options, Voice voice, fs::path backingVocals, Control &control)
        : options_(options), voice_(std::move(voice)), backingVocals_(std::move(backingVocals)), control_(control),
          frames_(options.backing.endSample - options.backing.startSample),
          vocalsFactor_(volumeBack(*options.backing.stems))
    {
    }

    // Calls use(first frame, voice, base) for each block, each with the channels of its own song.
    template <class Use> void forEachBlock(double from, double to, Use use)
    {
        detail::WavReader voice, song, vocals;
        openWav(voice, voice_.path);
        openWav(song, options_.backingSongPath);
        openWav(vocals, backingVocals_);
        skip(voice, voice_.startSample);
        skip(song, options_.backing.startSample);
        skip(vocals, options_.backing.startSample - options_.backing.stems->range().startSample);
        std::vector<float> voiceBlock, base, sung;
        for (std::int64_t at = 0; at < frames_;)
        {
            control_.poll();
            const auto frames = std::min<std::int64_t>(kBlockFrames, frames_ - at);
            voiceBlock.resize(static_cast<std::size_t>(frames * voice.channels()));
            base.resize(static_cast<std::size_t>(frames * song.channels()));
            sung.resize(base.size());
            read(voice, voiceBlock);
            read(song, base);
            read(vocals, sung);
            for (std::size_t i = 0; i < base.size(); ++i)
                base[i] -= sung[i] * vocalsFactor_;
            use(at, std::span<const float>(voiceBlock), std::span<const float>(base));
            at += frames;
            control_.report(std::lerp(from, to, static_cast<double>(at) / static_cast<double>(frames_)));
        }
    }

  private:
    const MashupOptions &options_;
    const Voice voice_;
    const fs::path backingVocals_;
    Control &control_;
    const std::int64_t frames_;
    const float vocalsFactor_;
};

void checkBackingSong(const MashupOptions &options)
{
    detail::WavReader song;
    openWav(song, options.backingSongPath);
    const auto &stems = *options.backing.stems;
    check(song.sampleRate() == stems.sampleRate && song.channels() == stems.channels &&
              song.frames() == stems.durationSamples,
          Code::SourceMismatch, "The backing stems are not of this song");
}

// Compare equal windows on the changing part only. An accent about 6 dB above its neighbour keeps the short cut.
double windowEnergy(std::span<const float> block, int channels, std::int64_t first, std::int64_t start,
                    std::int64_t length)
{
    const auto begin = std::max<std::int64_t>(0, start - first) * channels;
    const auto end =
        std::min<std::int64_t>(static_cast<std::int64_t>(block.size()), (start + length - first) * channels);
    double energy = 0;
    for (auto i = begin; i < end; ++i)
    {
        const double sample = block[static_cast<std::size_t>(i)];
        energy += sample * sample;
    }
    return energy;
}

struct EdgeEnergy
{
    double edge = 0, inside = 0;

    double fade(int rate) const
    {
        return (edge >= 4 * inside ? kFadeSeconds : 0.020) * rate;
    }
};

MashupInfo makeMashup(const MashupOptions &options, Control &control)
{
    control.poll();
    checkOptions(options);
    checkBackingSong(options);
    const auto &backing = *options.backing.stems;
    const auto rate = backing.sampleRate, voiceChannels = options.voice.stems->channels;
    MashupInfo info{rate, std::max(voiceChannels, backing.channels),
                    options.backing.endSample - options.backing.startSample,
                    "Voz de " + options.voice.songTitle + " com a base de " + options.backing.songTitle};

    const WorkFolder work(options.outputPath.parent_path());
    auto voice = prepareVoice(options, work.path, control);
    Parts parts(options, std::move(voice),
                readVocals(backing, work.path / "backing.wav", control, kVoiceStretched, kBackingRead), control);

    LoudnessMeter voiceMeter(rate, voiceChannels), baseMeter(rate, backing.channels);
    EdgeEnergy entrance, leaving;
    const std::int64_t window = std::llround(0.015 * rate);
    parts.forEachBlock(kBackingRead, kLevelled, [&](std::int64_t first, auto voiceBlock, auto base) {
        voiceMeter.add(voiceBlock);
        baseMeter.add(base);
        if (options.bridge && info.durationSamples >= 2 * window)
        {
            entrance.edge += windowEnergy(base, backing.channels, first, 0, window);
            entrance.inside += windowEnergy(base, backing.channels, first, window, window);
            leaving.edge += windowEnergy(voiceBlock, voiceChannels, first, info.durationSamples - window, window);
            leaving.inside += windowEnergy(voiceBlock, voiceChannels, first, info.durationSamples - 2 * window, window);
        }
    });
    const auto voiceLufs = voiceMeter.result().integratedLufs, baseLufs = baseMeter.result().integratedLufs;
    check(voiceLufs.has_value(), Code::SilentVoice, "Nobody sings in this part");
    check(baseLufs.has_value(), Code::SilentBacking, "Nothing is left of the base in this part");
    const auto volumes =
        options.volumes.value_or(MashupVolumes{std::min(*baseLufs - *voiceLufs, kMaxLoudnessGainDb), 0});
    const double voiceFactor = factorOf(volumes.voiceDb), baseFactor = factorOf(volumes.baseDb);

    const double fadeFrames = kFadeSeconds * rate;
    const double baseIn = entrance.fade(rate), voiceOut = leaving.fade(rate);
    std::vector<float> mixed;
    const auto mix = [&](std::int64_t first, std::span<const float> voiceBlock, std::span<const float> base,
                         double gain) {
        const auto frames = voiceBlock.size() / static_cast<std::size_t>(voiceChannels);
        const auto channels = static_cast<std::size_t>(info.channels);
        // A mono song sounds the same on both sides.
        const auto at = [&](std::span<const float> block, int blockChannels, std::size_t frame, std::size_t channel) {
            return static_cast<double>(blockChannels == 1 ? block[frame] : block[frame * 2 + channel]);
        };
        mixed.resize(frames * channels);
        for (std::size_t frame = 0; frame < frames; ++frame)
        {
            const auto position = first + static_cast<std::int64_t>(frame);
            const auto in = static_cast<double>(position);
            const auto out = static_cast<double>(info.durationSamples - 1 - position);
            const double voiceLevel = voiceFactor * std::min({1.0, in / fadeFrames, out / voiceOut});
            const double baseLevel = baseFactor * std::min({1.0, in / baseIn, out / fadeFrames});
            for (std::size_t channel = 0; channel < channels; ++channel)
                mixed[frame * channels + channel] =
                    static_cast<float>(gain * (voiceLevel * at(voiceBlock, voiceChannels, frame, channel) +
                                               baseLevel * at(base, backing.channels, frame, channel)));
        }
    };

    double peak = 0;
    if (!options.volumes)
        parts.forEachBlock(kLevelled, kPeakFound, [&](std::int64_t first, auto voiceBlock, auto base) {
            mix(first, voiceBlock, base, 1);
            for (const auto sample : mixed)
                peak = std::max(peak, std::abs(static_cast<double>(sample)));
        });
    const double gain = peak > 1 ? kPeakWhenLoud / peak : 1, gainDb = 20 * std::log10(gain);
    info.voiceVolumeDb = volumes.voiceDb + gainDb;
    info.baseVolumeDb = volumes.baseDb + gainDb;

    detail::WavWriter writer; // Waits for the disk, because this file is the one that stays.
    std::string message;
    check(writer.open(options.outputPath, rate, info.channels, 0xFFFFFFFFULL, {}, message), Code::WriteFailed, message);
    writer.setTitle(info.title);
    parts.forEachBlock(kPeakFound, 0.99, [&](std::int64_t first, auto voiceBlock, auto base) {
        mix(first, voiceBlock, base, gain);
        write(writer, mixed, info.channels);
    });
    control.poll();
    bool usedRf64 = false;
    check(writer.finalize(usedRf64, message), Code::WriteFailed, message);
    control.report(1);
    control.poll();
    const auto published = writer.publishNoOverwrite(options.outputPath, message);
    check(published != detail::PublishStatus::AlreadyExists, Code::OutputAlreadyExists, message);
    check(published == detail::PublishStatus::Ok, Code::WriteFailed, message);
    return info;
}

// The windows and the mono sound are the ones of analyzeKeyEnergy().
std::vector<EnergyPoint> vocalsLevels(const CachedStems &stems, const fs::path &folder, Control &control)
{
    control.poll();
    const WorkFolder work(folder);
    detail::WavReader reader;
    openWav(reader, readVocals(stems, work.path / "vocals.wav", control, 0, 1));
    const auto [first, last] = stems.range();
    const auto startOf = [&](std::int64_t window) { return window * stems.sampleRate / 2; };
    auto window = first * 2 / stems.sampleRate;
    while (startOf(window) < first)
        ++window;
    skip(reader, startOf(window) - first);
    const auto channels = static_cast<std::size_t>(stems.channels);
    const auto factor = volumeBack(stems);
    std::vector<EnergyPoint> levels;
    std::vector<float> block;
    for (;; ++window)
    {
        control.poll();
        const auto start = startOf(window), end = std::min(startOf(window + 1), stems.durationSamples);
        if (start >= end || end > last)
            return levels;
        const auto frames = static_cast<std::size_t>(end - start);
        block.resize(frames * channels);
        read(reader, block);
        double power = 0;
        for (std::size_t frame = 0; frame < frames; ++frame)
        {
            const double mono = factor * std::midpoint(block[frame * channels], block[(frame + 1) * channels - 1]);
            power += mono * mono;
        }
        levels.push_back({start, 10 * std::log10(std::max(1e-12, power / static_cast<double>(frames)))});
    }
}
} // namespace

SampleRange withVoiceMargin(const SampleRange &heard, int sampleRate)
{
    const std::int64_t margin = std::llround(kMarginSeconds * sampleRate);
    return {heard.startSample - margin, heard.endSample + margin};
}

MashupResult renderMashup(const MashupOptions &options)
{
    const auto fail = [](Code code, std::string message) {
        return MashupResult{MashupStatus::Error, {}, MashupError{code, std::move(message)}};
    };
    try
    {
        Control control(options);
        return {MashupStatus::Ok, makeMashup(options, control), {}};
    }
    catch (const Cancelled &)
    {
        return {MashupStatus::Cancelled, {}, {}};
    }
    catch (const Failure &failure)
    {
        return fail(failure.code, failure.message);
    }
    catch (const std::exception &error)
    {
        return fail(Code::InternalError, error.what());
    }
    catch (...)
    {
        return fail(Code::InternalError, "Unknown error");
    }
}

std::vector<EnergyPoint> measureVocals(const CachedStems &stems, const fs::path &folder,
                                       const std::function<bool()> &isCancelled)
{
    try
    {
        std::error_code error;
        fs::create_directories(detail::toNativeLongPath(folder), error);
        MashupOptions options;
        options.isCancelled = isCancelled;
        Control control(options);
        return vocalsLevels(stems, folder, control);
    }
    catch (...)
    {
        return {};
    }
}
} // namespace deejai::media
