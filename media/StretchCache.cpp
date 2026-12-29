#include "CacheFiles.h"
#include "PlatformFile.h"
#include "StemMix.h"
#include "StretchCacheInternal.h"
#include "TimeStretchInternal.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <bit>
#include <cmath>
#include <exception>
#include <mutex>
#include <new>
#include <optional>
#include <regex>
#include <span>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

namespace deejai::media
{
namespace
{
namespace fs = std::filesystem;
using Code = StretchErrorCode;
using detail::ContentHash;
using detail::Pin;
using detail::pins;

struct Cancelled
{
};

struct Failure
{
    Code code;
    std::string message;
};

class Control
{
  public:
    explicit Control(const StretchCacheOptions &options) : options_(options)
    {
    }

    // After the first yes, nobody is asked again.
    bool cancelled()
    {
        return cancelled_ = cancelled_ || (options_.isCancelled && options_.isCancelled());
    }

    void poll()
    {
        if (cancelled())
            throw Cancelled{};
    }

    // Checking a file that turns out to be damaged comes before the stretch, so the parts can overlap.
    void report(double fraction)
    {
        progress_ = std::max(progress_, fraction);
        if (options_.onProgress)
            options_.onProgress(progress_);
    }

  private:
    const StretchCacheOptions &options_;
    bool cancelled_ = false;
    double progress_ = 0;
};

// deejai-stretch-<song, speed, rate, version, pitch and parts>-<checksum of the file>.wav. With the checksum in the
// name, a file and what proves that it is whole appear together, and no index can get out of step. The number at the
// end is only used when a damaged file cannot be deleted and holds the name.
const std::regex &stretchedName()
{
    static const std::regex pattern("deejai-stretch-([0-9a-f]{32})-([0-9a-f]{32})(-[0-9]+)?\\.wav");
    return pattern;
}

// Throws Failure when the file cannot be read.
std::string hashFile(const fs::path &path, Control &control, double from, double to)
{
    std::string message;
    const auto hash = detail::hashFile<ContentHash>(
        path,
        [&](double fraction) {
            control.report(std::lerp(from, to, fraction));
            control.poll();
        },
        message);
    if (!hash)
        throw Failure{Code::FileNotFoundOrAccess, message};
    return *hash;
}

struct Entry
{
    fs::path path;
    std::string key;
    std::string checksum;
    detail::FileUse use;
};

std::vector<Entry> entriesIn(const fs::path &folder)
{
    std::vector<Entry> entries;
    detail::forEachName(folder, [&](const fs::path &path, const std::string &name) {
        std::smatch parts;
        if (!std::regex_match(name, parts, stretchedName()))
            return;
        if (const auto use = detail::inspectFileUse(path))
            entries.push_back({path, parts[1], parts[2], *use});
    });
    return entries;
}

// Only for when nobody is writing in the folder: whatever is half made there was left by a run that died.
void removeLeftovers(const fs::path &folder)
{
    std::vector<fs::path> leftovers;
    detail::forEachName(folder, [&](const fs::path &path, const std::string &name) {
        if (detail::isTemporaryName(name) && detail::inspectFileUse(path))
            leftovers.push_back(path);
    });
    std::error_code ignored;
    for (const auto &path : leftovers)
        fs::remove(path, ignored);
}

// Deletes what was used the longest ago until the rest fits, and returns the size of the rest. A file that the system
// does not let go is tried again next time.
std::uint64_t trim(const fs::path &folder, std::uint64_t limit)
{
    const std::lock_guard lock(pins().mutex);
    std::vector<detail::CacheItem> items;
    for (const auto &entry : entriesIn(folder))
        items.push_back({entry.path, entry.use});
    return detail::trimCache(std::move(items), limit, [](const fs::path &path) {
        std::error_code error;
        fs::remove(path, error);
        return !error;
    });
}

class Preparation
{
  public:
    Preparation(const StretchCacheOptions &options, const detail::StretchCacheHooks &hooks)
        : options_(options), hooks_(hooks), control_(options)
    {
    }

    StretchCacheResult run()
    {
        if (options_.sourcePath.empty() || options_.cacheDirectory.empty())
            throw Failure{Code::InvalidArgument, "Source and cache paths are required"};
        stretch_ = {options_.sourcePath,
                    {},
                    options_.speedRatio,
                    options_.projectSampleRate,
                    [this](double fraction) { control_.report(std::lerp(stretchStart_, 0.98, fraction)); },
                    [this] {
                        control_.poll();
                        return false;
                    },
                    options_.pitchSemitones};
        if (const auto problem = detail::findRequestProblem(stretch_))
            throw Failure{problem->code, problem->message};
        if (const auto problem = detail::findLevelsProblem(options_.stemLevels))
            throw Failure{Code::InvalidArgument, *problem};
        levels_ = detail::withoutUnchanged(options_.stemLevels);
        control_.poll();

        const auto folder = detail::toNativeLongPath(options_.cacheDirectory);
        std::error_code error; // Without a folder, writing in it fails below and says why.
        fs::create_directories(folder, error);
        folder_ = detail::toNativeLongPath(fs::weakly_canonical(folder, error));
        if (error)
            folder_ = folder;
        const auto presence = [&] {
            const std::lock_guard lock(pins().mutex);
            return detail::FolderPresence(folder_, [&] { removeLeftovers(folder_); });
        }();

        const auto source = hashFile(options_.sourcePath, control_, 0, 0.05);
        key_ = keyOf(source);
        StretchCacheResult result{StretchStatus::Ok, find(), {}, true, 0};
        if (!result.file)
        {
            result.reused = false;
            result.file = make(source);
        }
        result.cacheBytes = trim(folder_, options_.maxCacheBytes);
        control_.report(1);
        return result;
    }

  private:
    std::string keyOf(const std::string &source) const
    {
        auto text = source + " " + std::to_string(std::bit_cast<std::uint64_t>(options_.speedRatio)) + " " +
                    std::to_string(options_.projectSampleRate) + " " + hooks_.version;
        // Only when it changes the sound, so that everything prepared before the pitch existed is still found.
        if (options_.pitchSemitones != 0)
            text += " pitch " + std::to_string(options_.pitchSemitones);
        // The same for the parts. The stems have no say in it, not even the version of the separator: a file that is
        // ready must still be found after the person deletes the stems, or the song would be separated again, which
        // takes minutes. The price is that a better separator does not improve the files that already exist.
        if (!levels_.empty())
            text += " " + detail::describeLevels(levels_);
        ContentHash hash;
        hash.update(text.data(), text.size());
        return hash.hexDigest();
    }

    // The pointer given to the caller keeps the pin alive.
    std::shared_ptr<const CachedStretch> give(std::shared_ptr<const Pin> pin, std::int64_t frames) const
    {
        struct Held
        {
            std::shared_ptr<const Pin> pin;
            CachedStretch file;
        };
        const auto path = options_.cacheDirectory / pin->path.filename();
        const auto held = std::make_shared<const Held>(Held{std::move(pin), {path, frames}});
        return {held, &held->file};
    }

    // Reads each candidate whole. A damaged one is deleted, unless it is in use.
    std::shared_ptr<const CachedStretch> find()
    {
        for (const auto &entry : entriesIn(folder_))
        {
            if (entry.key != key_)
                continue;
            std::shared_ptr<const Pin> pin;
            {
                // From here on nobody deletes it. If someone just has, it cannot be read below.
                const std::lock_guard lock(pins().mutex);
                pin = pins().pin(entry.path);
            }
            std::optional<std::int64_t> frames;
            try
            {
                detail::WavReader header;
                std::string message;
                if (hashFile(entry.path, control_, 0.05, 0.1) == entry.checksum &&
                    header.open(entry.path, 1, message) == detail::WavOpenStatus::Ok)
                    frames = header.frames();
            }
            catch (const Failure &)
            {
                // Another program may have it locked. The song is made again under another name.
            }
            if (frames)
            {
                detail::markFileUsed(entry.path); // Again, now that nothing here has it open. See markFileUsed().
                return give(std::move(pin), *frames);
            }
            const std::lock_guard lock(pins().mutex);
            pin.reset();
            std::error_code ignored;
            if (!pins().contains(entry.path))
                fs::remove(entry.path, ignored);
        }
        return nullptr;
    }

    std::shared_ptr<const CachedStretch> make(const std::string &source)
    {
        // The hash comes from the same bytes that are stretched. So if it is the one of the first reading, the file
        // that is stored under it was made from that song, no matter what other programs did in the meantime.
        ContentHash read;
        detail::WavReader reader([&](std::span<const std::uint8_t> bytes) {
            read.update(bytes.data(), bytes.size());
            control_.poll();
        });
        if (const auto problem = detail::openStretchSource(reader, stretch_, detail::StretchHooks{}.readBlockFrames))
            throw Failure{problem->code, problem->message};
        std::optional<detail::StemMix> parts;
        if (!levels_.empty())
        {
            parts.emplace(levels_, options_.stems, reader.sampleRate(), reader.channels(), reader.frames());
            constexpr double prepared = 0.35;
            const bool isReady = parts->prepare(
                folder_, [&](double fraction) { control_.report(std::lerp(stretchStart_, prepared, fraction)); },
                [&] { return control_.cancelled(); });
            if (!isReady)
                throw Cancelled{};
            stretchStart_ = prepared;
            reader.setEdit([&](std::int64_t first, std::span<float> block) { parts->apply(first, block); });
        }

        std::string message;
        // Deletes its temporary file on every way out except a successful publish. The hash in the name tells a file
        // damaged by a power cut, which is then made again, so nobody waits for the disk.
        detail::WavWriter writer(detail::Durability::Rebuildable);
        if (!writer.open(folder_ / "new.wav", reader.sampleRate(), reader.channels(), detail::kRf64ThresholdBytes,
                         hooks_.failWriteAfterBytes, message))
            throw Failure{Code::WriteFailed, message};
        const auto stretched = detail::stretchInto(reader, writer, stretch_);
        if (!stretched.ok())
            throw Failure{stretched.error->code, stretched.error->message};
        if (!reader.readRest(message))
            throw Failure{reader.diskFailed() ? Code::FileNotFoundOrAccess : Code::SourceChanged, message};
        if (read.hexDigest() != source)
            throw Failure{Code::SourceChanged, "Another program changed the song while it was being read"};

        // Read back from the disk, so what is checked later is what was really written.
        const auto name = "deejai-stretch-" + key_ + "-" + hashFile(writer.tempPath(), control_, 0.98, 0.99);
        // Another call may have finished the same song first.
        if (auto file = find())
            return file;
        control_.poll();
        const std::lock_guard lock(pins().mutex);
        auto path = folder_ / (name + ".wav");
        for (int i = 2; detail::inspectPathNoFollow(path, message) == detail::PathStatus::Exists; ++i)
            path = folder_ / (name + "-" + std::to_string(i) + ".wav");
        if (writer.publishNoOverwrite(path, message) != detail::PublishStatus::Ok)
            throw Failure{Code::WriteFailed, message};
        return give(pins().pin(path), stretched.info->durationSamples);
    }

    const StretchCacheOptions &options_;
    const detail::StretchCacheHooks &hooks_;
    Control control_;
    StretchOptions stretch_;
    StemLevels levels_;
    // How far the work is when the stretch starts.
    double stretchStart_ = 0.05;
    fs::path folder_; // canonical
    std::string key_;
};
} // namespace

StretchCacheResult prepareStretchedWav(const StretchCacheOptions &options)
{
    return detail::prepareStretchedWavWithHooks(options, {});
}

StretchCacheResult detail::prepareStretchedWavWithHooks(const StretchCacheOptions &options,
                                                        const StretchCacheHooks &hooks)
{
    const auto failed = [](Code code, std::string message) {
        return StretchCacheResult{StretchStatus::Error, {}, StretchError{code, std::move(message)}, false, 0};
    };
    try
    {
        return Preparation(options, hooks).run();
    }
    catch (const Cancelled &)
    {
        return {StretchStatus::Cancelled, {}, {}, false, 0};
    }
    catch (const Failure &failure)
    {
        return failed(failure.code, failure.message);
    }
    catch (const StretchError &error)
    {
        return failed(error.code, error.message);
    }
    catch (const std::bad_alloc &)
    {
        return failed(Code::NoMemory, "Out of memory while preparing the song");
    }
    catch (const std::exception &error)
    {
        return failed(Code::InternalError, error.what());
    }
    catch (...)
    {
        return failed(Code::InternalError, "Unknown failure while preparing the song");
    }
}
} // namespace deejai::media
