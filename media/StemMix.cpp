#include "StemMix.h"

#include "MediaImporter.h"
#include "PlatformFile.h"
#include "TimeStretch.h"
#include "WavReader.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <system_error>
#include <thread>
#include <utility>

namespace deejai::media::detail
{
namespace
{
namespace fs = std::filesystem;
using Code = StretchErrorCode;

// Raise this when a change here makes the same volumes sound different. Otherwise the cache goes on giving the files
// made before it.
constexpr int kRules = 1;
constexpr std::size_t kOther = static_cast<std::size_t>(Stem::Other);
constexpr std::size_t kBlockFrames = 4096;

double gainOf(double db)
{
    return db <= kMinVolumeDb ? 0 : std::pow(10, db / 20);
}

[[noreturn]] void fail(Code code, std::string message)
{
    throw StretchError{code, std::move(message)};
}

// Removes the file on every way out.
struct TemporaryFile
{
    explicit TemporaryFile(const fs::path &folder)
    {
        auto id = generateId();
        std::erase(id, '-');
        // The name of what is half made in media/. If the app dies, the next one to use the folder deletes it.
        path = folder / (".deejai-media-" + id + ".tmp");
    }
    ~TemporaryFile()
    {
        std::error_code error;
        // On Windows an antivirus may hold a new file for a moment.
        for (int attempt = 0; attempt < 5; ++attempt)
        {
            fs::remove(path, error);
            if (!error)
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(20 << attempt));
        }
    }
    TemporaryFile(const TemporaryFile &) = delete;
    TemporaryFile &operator=(const TemporaryFile &) = delete;

    fs::path path;
};
} // namespace

std::optional<std::string> findLevelsProblem(const StemLevels &levels)
{
    for (const auto &[name, points] : levels)
    {
        if (std::ranges::find(kStemNames, name) == kStemNames.end())
            return "Unknown part";
        std::int64_t previous = -1;
        for (const auto &point : points)
        {
            if (point.sample <= previous)
                return "The points of a part are not in order";
            if (!(point.db >= kMinVolumeDb && point.db <= kMaxVolumeDb)) // also true for NaN
                return "The volume of a part is out of range";
            previous = point.sample;
        }
    }
    return std::nullopt;
}

StemLevels withoutUnchanged(const StemLevels &levels)
{
    auto changed = levels;
    std::erase_if(changed, [](const auto &part) {
        return std::ranges::all_of(part.second, [](const StemLevelPoint &point) { return point.db == 0; });
    });
    return changed;
}

std::string describeLevels(const StemLevels &levels)
{
    auto text = "parts, rules " + std::to_string(kRules);
    for (const auto &[name, points] : levels)
    {
        text += " " + name;
        for (const auto &point : points)
            // Adding 0 makes -0 the same as 0.
            text +=
                " " + std::to_string(point.sample) + ":" + std::to_string(std::bit_cast<std::uint64_t>(point.db + 0.0));
    }
    return text;
}

StemMix::Line::Line(std::vector<StemLevelPoint> points) : points_(std::move(points))
{
    if (!points_.empty())
        flat_ = gainOf(points_.front().db);
}

double StemMix::Line::gainAt(std::int64_t frame)
{
    while (next_ < points_.size() && points_[next_].sample <= frame)
        flat_ = gainOf(points_[next_++].db);
    if (next_ == 0 || next_ == points_.size() || points_[next_ - 1].db == points_[next_].db)
        return flat_;
    const auto &from = points_[next_ - 1], &to = points_[next_];
    return gainOf(std::lerp(from.db, to.db,
                            static_cast<double>(frame - from.sample) / static_cast<double>(to.sample - from.sample)));
}

SampleRange StemMix::Line::changed(std::int64_t frames) const
{
    const auto isChanged = [](const StemLevelPoint &point) { return point.db != 0; };
    const auto first = std::ranges::find_if(points_, isChanged);
    if (first == points_.end())
        return {0, 0};
    const auto last = std::find_if(points_.rbegin(), points_.rend(), isChanged).base(); // the point after it
    const std::int64_t start = first == points_.begin() ? 0 : std::prev(first)->sample + 1;
    const std::int64_t end = last == points_.end() ? frames : last->sample;
    return {std::min(start, frames), std::min(end, frames)};
}

// One stem of the cache, as loud as in the song.
struct StemMix::Part
{
    explicit Part(const fs::path &folder) : file(folder)
    {
    }

    std::size_t line = 0;
    double volumeBack = 1;
    TemporaryFile file; // Before the reader, which has to close it first.
    WavReader reader;
    std::vector<float> block;
};

StemMix::StemMix(StemLevels levels, std::shared_ptr<const CachedStems> stems, int sampleRate, int channels,
                 std::int64_t frames)
    : stems_(std::move(stems)), sampleRate_(sampleRate), channels_(channels)
{
    for (std::size_t i = 0; i < kStemCount; ++i)
    {
        const auto it = levels.find(std::string(kStemNames[i]));
        if (it == levels.end())
            continue;
        lines_[i] = Line(it->second);
        const auto part = lines_[i].changed(frames);
        if (part.length() <= 0)
            continue;
        changed_ = changed_.length() <= 0 ? part
                                          : SampleRange{std::min(changed_.startSample, part.startSample),
                                                        std::max(changed_.endSample, part.endSample)};
        // The others are only needed to know what "other" is.
        if (i != kOther)
            needed_.push_back(i);
        else
            needed_ = {0, 1, 2};
    }
    if (needed_.empty())
        return;
    if (!stems_)
        fail(Code::StemsMissing, "The song was not separated");
    if (stems_->sampleRate != sampleRate || stems_->channels != channels || stems_->durationSamples != frames ||
        !std::isfinite(stems_->gainDb))
        fail(Code::StemsUnreadable, "The stems are not of this song");
    if (!stems_->range().contains(changed_))
        fail(Code::StemsMissing, "The stems do not have all that changes");
}

StemMix::~StemMix() = default;

bool StemMix::prepare(const fs::path &folder, const std::function<void(double)> &onProgress,
                      const std::function<bool()> &isCancelled)
{
    for (const auto stem : needed_)
    {
        auto part = std::make_unique<Part>(folder);
        part->line = stem;
        // The cache turned the stems down when they did not fit in 16 bits.
        part->volumeBack = std::pow(10, -stems_->gainDb / 20);

        // Only a WAV can be read from the middle and in step with the song.
        DecodeOptions options;
        options.sourcePath = stems_->files[stem];
        options.outputPath = part->file.path;
        options.targetSampleRate = sampleRate_;
        options.rebuildable = true;
        options.onProgress = [&, done = parts_.size()](double fraction) {
            onProgress((static_cast<double>(done) + fraction) / static_cast<double>(needed_.size()));
        };
        options.isCancelled = isCancelled;
        const auto decoded = decodeToWav(options);
        if (decoded.cancelled())
            return false;
        if (decoded.error)
        {
            const auto code = decoded.error->code;
            fail(code == DecodeErrorCode::WriteFailed ? Code::WriteFailed
                 // The decoder gives this one when it cannot allocate.
                 : code == DecodeErrorCode::InternalError ? Code::NoMemory
                                                          : Code::StemsUnreadable,
                 decoded.error->message);
        }
        const auto &info = *decoded.info;
        if (info.warningCount != 0 || info.truncated || info.channels != channels_ ||
            info.sourceSampleRate != sampleRate_ || info.durationSamples != stems_->range().length())
            fail(Code::StemsUnreadable, "A stem is damaged or does not have the shape of the song");

        std::string message;
        if (part->reader.open(part->file.path, kBlockFrames, message) != WavOpenStatus::Ok ||
            !part->reader.skipFrames(changed_.startSample - stems_->range().startSample, message))
            fail(Code::StemsUnreadable, message);
        parts_.push_back(std::move(part));
    }
    return true;
}

void StemMix::apply(std::int64_t firstFrame, std::span<float> block)
{
    const auto channels = static_cast<std::size_t>(channels_);
    const auto blockFrames = static_cast<std::int64_t>(block.size() / channels);
    const std::int64_t first = std::max(firstFrame, changed_.startSample);
    const std::int64_t last = std::min(firstFrame + blockFrames, changed_.endSample);
    if (first >= last)
        return;
    const auto frames = static_cast<std::size_t>(last - first);
    for (const auto &part : parts_)
    {
        std::string message;
        part->block.resize(frames * channels);
        if (!part->reader.readInterleaved(part->block.data(), frames, message))
            fail(Code::StemsUnreadable, message);
    }
    const auto song = block.subspan(static_cast<std::size_t>(first - firstFrame) * channels);
    for (std::size_t frame = 0; frame < frames; ++frame)
    {
        const auto at = first + static_cast<std::int64_t>(frame);
        const double other = lines_[kOther].gainAt(at);
        std::array<double, kStemCount> change{};
        // What "other" loses, the stem gets back, because "other" is the song without it.
        for (std::size_t i = 0; i < parts_.size(); ++i)
            change[i] = (lines_[parts_[i]->line].gainAt(at) - other) * parts_[i]->volumeBack;
        for (std::size_t sample = frame * channels; sample < (frame + 1) * channels; ++sample)
        {
            double sum = song[sample] + (other - 1) * song[sample];
            for (std::size_t i = 0; i < parts_.size(); ++i)
                sum += change[i] * parts_[i]->block[sample];
            song[sample] = static_cast<float>(sum);
        }
    }
}
} // namespace deejai::media::detail
