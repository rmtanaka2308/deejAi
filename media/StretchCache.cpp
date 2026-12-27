#include "PlatformFile.h"
#include "StretchCacheInternal.h"
#include "TimeStretchInternal.h"
#include "WavReader.h"
#include "WavWriter.h"

extern "C"
{
#include <libavutil/mem.h>
#include <libavutil/murmur3.h>
}

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <exception>
#include <map>
#include <mutex>
#include <new>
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

struct Cancelled
{
};

struct Failure
{
    Code code;
    std::string message;
};

// 128-bit MurmurHash3, from FFmpeg. It is over ten times faster than SHA-256, so every file can be checked whole each
// time it is used. It protects from accidents, not from someone who builds two files with the same hash on purpose:
// all they would get is their own song playing in place of their other song.
class ContentHash
{
  public:
    ContentHash() : state_(av_murmur3_alloc())
    {
        if (!state_)
            throw std::bad_alloc();
        av_murmur3_init(state_.get());
    }

    void update(std::span<const std::uint8_t> bytes) noexcept
    {
        av_murmur3_update(state_.get(), bytes.data(), bytes.size());
    }

    // 32 lowercase hex digits. Ends the hash, so call it once.
    std::string hexDigest()
    {
        std::array<std::uint8_t, 16> digest{};
        av_murmur3_final(state_.get(), digest.data());
        std::string text;
        for (const auto byte : digest)
            for (const int digit : {byte >> 4, byte & 15})
                text += "0123456789abcdef"[digit];
        return text;
    }

  private:
    struct Release
    {
        void operator()(AVMurMur3 *state) const noexcept
        {
            av_free(state);
        }
    };
    std::unique_ptr<AVMurMur3, Release> state_;
};

class Control
{
  public:
    explicit Control(const StretchCacheOptions &options) : options_(options)
    {
    }

    void poll() const
    {
        if (options_.isCancelled && options_.isCancelled())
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
    double progress_ = 0;
};

// Reads the whole file with little memory. Throws Failure when it cannot be read.
std::string hashFile(const fs::path &path, Control &control, double from, double to)
{
    detail::SourceFile file;
    std::string message;
    if (!file.open(path, message))
        throw Failure{Code::FileNotFoundOrAccess, message};
    ContentHash hash;
    std::vector<std::uint8_t> block(256 * 1024);
    std::uint64_t done = 0;
    for (std::size_t got = 1; got > 0; done += got)
    {
        control.report(std::lerp(from, to, std::min(1.0, static_cast<double>(done) / (file.size() + 1.0))));
        control.poll();
        if (!file.read(block.data(), block.size(), got, message))
            throw Failure{Code::FileNotFoundOrAccess, message};
        hash.update(std::span(block).first(got));
    }
    return hash.hexDigest();
}

// While one exists, its file is in use. The last use is recorded by us, because many systems do not do it, and in the
// access time, because Tracktion reloads a file whose modification time changes. If it cannot be recorded, the file
// only looks older than it is.
struct Pin
{
    explicit Pin(fs::path file) : path(std::move(file))
    {
        detail::markFileUsed(path);
    }
    ~Pin()
    {
        detail::markFileUsed(path);
    }
    Pin(const Pin &) = delete;
    Pin &operator=(const Pin &) = delete;

    const fs::path path;
};

// Every pinned file of the process, by its canonical path, so that calls with different spellings of the same folder
// see each other. Callbacks never run with the mutex locked, because they may start another preparation.
struct Pins
{
    std::mutex mutex;
    std::map<fs::path, std::weak_ptr<const Pin>> files;

    std::shared_ptr<const Pin> pin(const fs::path &path)
    {
        auto &file = files[path];
        auto pin = file.lock();
        if (!pin)
            file = pin = std::make_shared<const Pin>(path);
        return pin;
    }

    bool contains(const fs::path &path) const
    {
        const auto file = files.find(path);
        return file != files.end() && !file->second.expired();
    }
};

Pins &pins()
{
    static Pins instance;
    return instance;
}

// deejai-stretch-<song, speed, rate, version and pitch>-<checksum of the file>.wav. With the checksum in the name, a
// file and what proves that it is whole appear together, and no index can get out of step. The number at the end is
// only used when a damaged file cannot be deleted and holds the name.
const std::regex &stretchedName()
{
    static const std::regex pattern("deejai-stretch-([0-9a-f]{32})-([0-9a-f]{32})(-[0-9]+)?\\.wav");
    return pattern;
}

struct Entry
{
    fs::path path;
    std::string key;
    std::string checksum;
    detail::FileUse use;
};

// Calls action with the path and the name in UTF-8 of all that is in the folder.
template <class Action> void forEachName(const fs::path &folder, Action action)
{
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        action(it->path(), detail::pathToUtf8(it->path().filename()));
}

std::vector<Entry> entriesIn(const fs::path &folder)
{
    std::vector<Entry> entries;
    forEachName(folder, [&](const fs::path &path, const std::string &name) {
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
    static const std::regex pattern("\\.deejai-media-[0-9a-f]{32}\\.tmp");
    std::vector<fs::path> leftovers;
    forEachName(folder, [&](const fs::path &path, const std::string &name) {
        if (std::regex_match(name, pattern) && detail::inspectFileUse(path))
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
    auto entries = entriesIn(folder);
    std::ranges::sort(entries, {}, [](const Entry &entry) { return entry.use.lastUse; });
    std::uint64_t total = 0;
    for (const auto &entry : entries)
        total += entry.use.size;
    for (const auto &entry : entries)
    {
        if (total <= limit)
            break;
        std::error_code error;
        if (pins().contains(entry.path))
            continue;
        fs::remove(entry.path, error);
        if (!error)
            total -= entry.use.size;
    }
    std::erase_if(pins().files, [](const auto &file) { return file.second.expired(); });
    return total;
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
                    [this](double fraction) { control_.report(std::lerp(0.05, 0.98, fraction)); },
                    [this] {
                        control_.poll();
                        return false;
                    },
                    options_.pitchSemitones};
        if (const auto problem = detail::findRequestProblem(stretch_))
            throw Failure{problem->code, problem->message};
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
        ContentHash hash;
        hash.update({reinterpret_cast<const std::uint8_t *>(text.data()), text.size()});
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
            try
            {
                detail::WavReader header;
                std::string message;
                if (hashFile(entry.path, control_, 0.05, 0.1) == entry.checksum &&
                    header.open(entry.path, 1, message) == detail::WavOpenStatus::Ok)
                    return give(std::move(pin), header.frames());
            }
            catch (const Failure &)
            {
                // Another program may have it locked. The song is made again under another name.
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
            read.update(bytes);
            control_.poll();
        });
        if (const auto problem = detail::openStretchSource(reader, stretch_, detail::StretchHooks{}.readBlockFrames))
            throw Failure{problem->code, problem->message};

        std::string message;
        detail::WavWriter writer; // Deletes its temporary file on every way out except a successful publish.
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
