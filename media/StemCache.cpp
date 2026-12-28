#include "CacheFiles.h"
#include "CacheText.h"
#include "FlacWriter.h"
#include "MediaInternal.h"
#include "PlatformFile.h"
#include "ProjectModel.h"
#include "Sha256.h"
#include "StemCacheInternal.h"
#include "StemsFolder.h"
#include "TimeStretchInternal.h"
#include "WavReader.h"
#include "WavWriter.h"

#include <algorithm>
#include <cmath>
#include <exception>
#include <map>
#include <mutex>
#include <numeric>
#include <optional>
#include <regex>
#include <set>
#include <span>
#include <system_error>
#include <utility>
#include <vector>

namespace deejai::media
{
namespace
{
namespace fs = std::filesystem;
using Code = StemErrorCode;
using detail::Pin;
using detail::pins;
using detail::retry;

// Raise it when a change here changes the files: the conversion of the rate, the volume or the rounding.
constexpr std::string_view kRules = "1";
constexpr int kFormatVersion = 1;
constexpr std::uint64_t kMaxManifestBytes = 64 * 1024;
constexpr std::size_t kBlockFrames = 16 * 1024;
constexpr auto kManifestName = "manifest.json";
// The largest sample of 16 bits.
constexpr double kLoudest = 32767.0 / 32768;
// A stem with a louder sample is a failure of the separator, 24 dB above full scale. The other stems would go down so
// much with it that 16 bits could not keep them, and what is lost there does not come back with the volume. Below it,
// the noise of the 16 bits stays 72 dB under full scale. Real stems pass full scale by a few dB.
constexpr double kAbsurdPeak = 16;
// How many more frames of the model a part has on each side, for the filter that brings it back to the rate of the
// song. That filter hears 16 frames on each side for 48 kHz, and about 90 for 8 kHz, the lowest rate.
constexpr std::int64_t kFilterFrames = 1024;

// How far the work is when each part ends. Separating takes nearly all of the time.
constexpr double kCheckedSong = 0.02, kCheckedCache = 0.03, kConverted = 0.05, kSeparated = 0.9, kSaved = 0.98;

struct Cancelled
{
};

struct Failure
{
    Code code;
    std::string message;
};

Code failureCode(SeparationErrorCode code)
{
    switch (code)
    {
    case SeparationErrorCode::Unavailable:
        return Code::SeparatorUnavailable;
    case SeparationErrorCode::ModelMissing:
        return Code::ModelMissing;
    case SeparationErrorCode::OtherVersion:
        return Code::SeparatorOtherVersion;
    case SeparationErrorCode::WriteFailed:
        return Code::WriteFailed;
    case SeparationErrorCode::UnsupportedDisk:
        return Code::UnsupportedDisk;
    case SeparationErrorCode::NoMemory:
        return Code::NoMemory;
    case SeparationErrorCode::Failed:
        break;
    }
    return Code::SeparatorFailed;
}

class Control
{
  public:
    explicit Control(const StemCacheOptions &options) : options_(options)
    {
    }

    bool cancelled() const
    {
        return options_.isCancelled && options_.isCancelled();
    }

    void poll() const
    {
        if (cancelled())
            throw Cancelled{};
    }

    // The separator may report from a thread of its own.
    void report(double from, double to, double fraction)
    {
        if (!std::isfinite(fraction))
            return;
        const std::lock_guard lock(mutex_);
        progress_ = std::max(progress_, std::lerp(from, to, std::clamp(fraction, 0.0, 1.0)));
        if (options_.onProgress)
            options_.onProgress(progress_);
    }

  private:
    const StemCacheOptions &options_;
    std::mutex mutex_;
    double progress_ = 0;
};

template <class Hash>
std::optional<std::string> hashFile(const fs::path &path, Control &control, double from, double to,
                                    std::string &message)
{
    return detail::hashFile<Hash>(
        path,
        [&](double fraction) {
            control.report(from, to, fraction);
            control.poll();
        },
        message);
}

struct StemFile
{
    std::string name;
    std::uint64_t bytes = 0;
    std::string checksum;
};

// Everything that has to be as expected for the stems of a folder to be used.
struct Manifest
{
    int format = kFormatVersion;
    std::string song;
    std::string model;
    std::string modelVersion;
    std::string rules{kRules};
    int sampleRate = 0;
    int channels = 0;
    std::int64_t frames = 0; // of the whole song
    std::optional<SampleRange> part;
    double gainDb = 0;
    std::vector<StemFile> stems;
};

template <class File, class Content> void describe(File &file, Content &manifest)
{
    file.text("{\n  \"formatVersion\": ");
    file.number(manifest.format);
    file.text(",\n  \"songSha256\": \"");
    file.text(manifest.song);
    file.text("\",\n  \"model\": \"");
    file.text(manifest.model);
    file.text("\",\n  \"modelVersion\": \"");
    file.text(manifest.modelVersion);
    file.text("\",\n  \"rules\": \"");
    file.text(manifest.rules);
    file.text("\",\n  \"sampleRate\": ");
    file.number(manifest.sampleRate);
    file.text(",\n  \"channels\": ");
    file.number(manifest.channels);
    file.text(",\n  \"durationSamples\": ");
    file.number(manifest.frames);
    // Not even a word about it for a whole song, or those that are ready would have to be separated again. Whoever
    // reads the manifest of a part knows that from the name of the folder.
    if (manifest.part)
    {
        file.text(",\n  \"startSample\": ");
        file.number(manifest.part->startSample);
        file.text(",\n  \"endSample\": ");
        file.number(manifest.part->endSample);
    }
    file.text(",\n  \"gainDb\": ");
    file.number(manifest.gainDb);
    file.text(",\n  \"stems\": ");
    file.list(manifest.stems, [&](auto &stem) {
        file.text("{\"name\": \"");
        file.text(stem.name);
        file.text("\", \"bytes\": ");
        file.number(stem.bytes);
        file.text(", \"checksum\": \"");
        file.text(stem.checksum);
        file.text("\"}");
    });
}

std::string encode(const Manifest &manifest)
{
    detail::CacheTextWriter file;
    describe(file, manifest);
    detail::Sha256 checksum;
    checksum.update(file.out.data(), file.out.size());
    file.text(",\n  \"checksum\": \"" + checksum.hexDigest() + "\"\n}\n");
    return std::move(file.out);
}

// Empty unless it is exactly what encode() writes, for this song, part, model and rules.
std::optional<Manifest> readManifest(const fs::path &path, const Manifest &expected)
{
    const auto text = detail::readSmallFile(path, kMaxManifestBytes);
    if (!text)
        return {};
    detail::CacheTextReader file{*text};
    Manifest found;
    found.part = expected.part;
    describe(file, found);
    if (!file.ok || found.stems.size() != kStemCount || !std::isfinite(found.gainDb) || found.gainDb > 0)
        return {};
    auto wanted = expected;
    wanted.gainDb = found.gainDb;
    wanted.stems = found.stems;
    for (std::size_t i = 0; i < kStemCount; ++i)
        wanted.stems[i].name = kStemNames[i];
    return encode(wanted) == *text ? std::optional(std::move(found)) : std::nullopt;
}

fs::path stemFile(const fs::path &folder, std::size_t stem, const char *extension)
{
    return folder / (std::string(kStemNames[stem]) + extension);
}

// A folder whose name says that it is half made. Whoever finds it when nobody is working deletes it.
fs::path temporaryFolder(const fs::path &folder)
{
    auto id = generateId();
    std::erase(id, '-');
    return folder / (".deejai-media-" + id + ".tmp");
}

// Deletes itself on every way out, unless it was renamed. Nothing in it waits for the disk: what the work needs is
// deleted with it, and the checksums of the manifest tell stems damaged by a power cut, which are then made again.
class WorkFolder
{
  public:
    explicit WorkFolder(const fs::path &parent) : path(temporaryFolder(parent))
    {
        std::error_code error;
        fs::create_directories(path / "work", error);
        if (error)
            throw Failure{Code::WriteFailed, error.message()};
    }
    ~WorkFolder()
    {
        retry([this](std::error_code &error) { fs::remove_all(path, error); });
    }
    WorkFolder(const WorkFolder &) = delete;
    WorkFolder &operator=(const WorkFolder &) = delete;

    const fs::path path;
};

// What a folder has, or what someone wants.
struct Sound
{
    std::string song;
    std::optional<SampleRange> part; // Nothing for the whole song.

    // Whether this has all of the other one.
    bool serves(const Sound &wanted) const
    {
        return song == wanted.song && (!part || (wanted.part && part->contains(*wanted.part)));
    }
};

// As readStemsFolderName() reads it. The song is the SHA-256 of its WAV.
std::string nameOf(const Sound &sound)
{
    return sound.part ? sound.song + "-" + std::to_string(sound.part->startSample) + "-" +
                            std::to_string(sound.part->endSample)
                      : sound.song;
}

struct Entry
{
    fs::path path;
    Sound sound;
};

std::vector<Entry> entriesIn(const fs::path &folder)
{
    static const std::regex sha256("[0-9a-f]{64}");
    std::vector<Entry> entries;
    detail::forEachName(folder, [&](const fs::path &path, const std::string &name) {
        const auto song = name.substr(0, 64);
        const auto stems = std::regex_match(song, sha256) ? readStemsFolderName(name, song) : std::nullopt;
        std::error_code error;
        if (stems && fs::symlink_status(path, error).type() == fs::file_type::directory)
            entries.push_back({path, {song, stems->part}});
    });
    return entries;
}

// Whether the cache made everything in the folder. The person may keep files of their own in stems/, and a folder with
// anything else in it never leaves.
bool hasOnlyStems(const fs::path &folder)
{
    std::set<fs::path> made{folder / kManifestName};
    for (std::size_t i = 0; i < kStemCount; ++i)
        made.insert(stemFile(folder, i, ".flac"));
    std::error_code error;
    for (fs::directory_iterator it(folder, error), end; !error && it != end; it.increment(error))
        if (!made.contains(it->path()) || it->symlink_status(error).type() != fs::file_type::regular)
            return false;
    return !error; // In doubt, it stays.
}

// It leaves its name at once, so nobody ever finds half of a song. False when some program has a file of it open.
bool removeSong(const fs::path &folder)
{
    const auto gone = temporaryFolder(folder.parent_path());
    std::error_code error;
    fs::rename(folder, gone, error);
    if (error)
        return false;
    fs::remove_all(gone, error); // What is left goes with the leftovers of the next time.
    return true;
}

void removeLeftovers(const fs::path &folder)
{
    std::vector<fs::path> leftovers;
    detail::forEachName(folder, [&](const fs::path &path, const std::string &name) {
        std::error_code error;
        if (detail::isTemporaryName(name) && fs::symlink_status(path, error).type() == fs::file_type::directory)
            leftovers.push_back(path);
    });
    std::error_code ignored;
    for (const auto &path : leftovers)
        fs::remove_all(path, ignored);
}

struct SavedSong
{
    Sound sound;
    // Its path is the one of the manifest.
    detail::CacheItem item;
};

// Those that may leave some day. The others do not count, or what the person keeps there would push the songs out.
std::vector<SavedSong> savedSongs(const fs::path &folder)
{
    std::vector<SavedSong> songs;
    for (const auto &entry : entriesIn(folder))
    {
        if (!hasOnlyStems(entry.path))
            continue;
        detail::CacheItem item{entry.path / kManifestName, {}};
        // Without a manifest it looks the oldest, and leaves first.
        if (const auto use = detail::inspectFileUse(item.path))
            item.use.lastUse = use->lastUse;
        detail::forEachName(entry.path, [&](const fs::path &path, const std::string &) {
            if (const auto use = detail::inspectFileUse(path))
                item.use.size += use->size;
        });
        songs.push_back({entry.sound, std::move(item)});
    }
    return songs;
}

std::uint64_t totalSize(const std::vector<SavedSong> &songs)
{
    std::uint64_t total = 0;
    for (const auto &song : songs)
        total += song.item.use.size;
    return total;
}

bool servesAny(const SavedSong &song, const std::vector<Sound> &wanted)
{
    return std::ranges::any_of(wanted, [&](const Sound &one) { return song.sound.serves(one); });
}

// The oldest first. Call it with the mutex of pins() locked, like the next two.
std::vector<SavedSong> removableSongs(const fs::path &folder, const std::vector<Sound> &needed)
{
    auto songs = savedSongs(folder);
    std::erase_if(songs,
                  [&](const SavedSong &song) { return servesAny(song, needed) || pins().contains(song.item.path); });
    std::ranges::sort(songs, {}, [](const SavedSong &song) { return song.item.use.lastUse; });
    return songs;
}

// All or nothing: when what can leave does not add up to this many bytes, everything stays and the answer is empty. The
// songs only change their name, which can be undone, because another program may have a file open and hold its folder.
// Whoever calls deletes the folders of the answer, without the mutex.
std::vector<fs::path> setOldestAside(const fs::path &folder, std::uint64_t bytes, const std::vector<Sound> &needed)
{
    const auto songs = removableSongs(folder, needed);
    if (totalSize(songs) < bytes)
        return {};
    std::vector<std::pair<fs::path, fs::path>> moved;
    std::uint64_t found = 0;
    for (const auto &song : songs)
    {
        if (found >= bytes)
            break;
        const auto from = song.item.path.parent_path(), to = temporaryFolder(folder);
        std::error_code error;
        fs::rename(from, to, error);
        if (error)
            continue;
        moved.emplace_back(from, to);
        found += song.item.use.size;
    }
    std::vector<fs::path> aside;
    for (const auto &[from, to] : moved)
        if (found < bytes)
            retry([&](std::error_code &error) { fs::rename(to, from, error); });
        else
            aside.push_back(to);
    return aside;
}

// Removes the songs used the longest ago until the rest fits, except the needed ones. Returns the size of the rest.
std::uint64_t trimSongs(const fs::path &folder, std::uint64_t limit, const std::vector<Sound> &needed)
{
    std::vector<detail::CacheItem> items;
    std::set<fs::path> staying;
    for (auto &song : savedSongs(folder))
    {
        if (servesAny(song, needed))
            staying.insert(song.item.path);
        items.push_back(std::move(song.item));
    }
    return detail::trimCache(std::move(items), limit, [&](const fs::path &manifest) {
        return !staying.contains(manifest) && removeSong(manifest.parent_path());
    });
}

bool canBeWritten(const std::string &name)
{
    return !name.empty() &&
           std::ranges::all_of(name, [](char c) { return c >= ' ' && c <= '~' && c != '"' && c != '\\'; });
}

class Preparation
{
  public:
    Preparation(const StemCacheOptions &options, const detail::StemCacheHooks &hooks)
        : options_(options), control_(options), freeBytes_(hooks.freeBytes), writeBudget_(hooks.failWriteAfterBytes)
    {
    }

    StemCacheResult run()
    {
        if (options_.sourcePath.empty() || options_.cacheDirectory.empty() || !options_.separator)
            throw Failure{Code::InvalidArgument, "Source, cache and separator are required"};
        const auto identity = options_.separator->identity();
        if (!canBeWritten(identity.model) || !canBeWritten(identity.version) || identity.sampleRate < kMinSampleRate ||
            identity.sampleRate > kMaxSampleRate)
            throw Failure{Code::InvalidArgument, "The separator does not say which one it is"};
        modelRate_ = identity.sampleRate;
        manifest_.model = identity.model;
        manifest_.modelVersion = identity.version;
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

        readSong();
        StemCacheResult result{StemStatus::Ok, find(), {}, true, 0};
        if (!result.stems)
        {
            if (options_.onlyReady)
                throw Failure{Code::NotReady, "The song has no whole stems in the cache"};
            result.reused = false;
            result.stems = make();
        }
        result.cacheBytes = trim();
        control_.report(0, 1, 1);
        return result;
    }

  private:
    void readSong()
    {
        std::string message;
        detail::WavReader reader;
        if (reader.open(options_.sourcePath, 1, message) != detail::WavOpenStatus::Ok)
            throw Failure{Code::SourceUnreadable, message};
        if (reader.frames() == 0 || reader.sampleRate() < kMinSampleRate || reader.sampleRate() > kMaxSampleRate)
            throw Failure{Code::SourceUnreadable, "The song has no sound"};
        const auto hash = hashFile<detail::Sha256>(options_.sourcePath, control_, 0, kCheckedSong, message);
        if (!hash)
            throw Failure{Code::SourceUnreadable, message};
        manifest_.song = *hash;
        manifest_.sampleRate = reader.sampleRate();
        manifest_.channels = reader.channels();
        manifest_.frames = reader.frames();
        manifest_.part = partOfSong(options_.part, manifest_.frames);
        if (manifest_.part && manifest_.part->length() <= 0)
            throw Failure{Code::InvalidArgument, "The song has nothing of the part"};
    }

    // What this call is for.
    Sound sound() const
    {
        return {manifest_.song, manifest_.part};
    }

    // Calls remove with the mutex of pins() locked and what has to stay: what serves this call and those that wait for
    // their turn. Each of these songs is read whole, which takes time, so only call it when something may leave. They
    // are read without the mutex, and someone may ask for another one meanwhile, so the list has to be the same after
    // locking. Each round reads at least one more song of the project, so it ends.
    template <class Remove> auto removeUnneeded(Remove remove)
    {
        std::map<fs::path, std::optional<std::string>> read{{options_.sourcePath, manifest_.song}};
        for (;;)
        {
            std::set<fs::path> unread;
            {
                const std::lock_guard lock(pins().mutex);
                std::vector<Sound> needed{sound()};
                for (const auto &[path, part] :
                     options_.waitingSongs ? options_.waitingSongs() : std::vector<WaitingStems>{})
                {
                    if (const auto song = read.find(path); song == read.end())
                        unread.insert(path);
                    else if (song->second)
                        needed.push_back({*song->second, part});
                }
                if (unread.empty())
                    return remove(needed);
            }
            std::string ignored; // Without the song, its stems cannot be asked for either.
            for (const auto &path : unread)
                read[path] = hashFile<detail::Sha256>(path, control_, 0, 0, ignored);
        }
    }

    std::uint64_t trim()
    {
        const auto limit = options_.maxCacheBytes;
        {
            const std::lock_guard lock(pins().mutex);
            if (totalSize(savedSongs(folder_)) <= limit)
                return trimSongs(folder_, limit, {}); // Only counts them.
        }
        return removeUnneeded([&](const std::vector<Sound> &needed) { return trimSongs(folder_, limit, needed); });
    }

    // The pointer given to the caller keeps the pin alive.
    std::shared_ptr<const CachedStems> give(std::shared_ptr<const Pin> pin, const Manifest &manifest) const
    {
        struct Held
        {
            std::shared_ptr<const Pin> pin;
            CachedStems stems;
        };
        const auto folder = options_.cacheDirectory / pin->path.parent_path().filename();
        CachedStems stems{{}, manifest.sampleRate, manifest.channels, manifest.frames, manifest.gainDb, manifest.part};
        for (std::size_t i = 0; i < kStemCount; ++i)
            stems.files[i] = stemFile(folder, i, ".flac");
        const auto held = std::make_shared<const Held>(Held{std::move(pin), std::move(stems)});
        return {held, &held->stems};
    }

    bool isWhole(const fs::path &folder, const Manifest &manifest)
    {
        for (std::size_t i = 0; i < kStemCount; ++i)
        {
            const auto path = stemFile(folder, i, ".flac");
            const auto use = detail::inspectFileUse(path);
            std::string message;
            if (!use || use->size != manifest.stems[i].bytes ||
                hashFile<detail::ContentHash>(path, control_, kCheckedSong, kCheckedCache, message) !=
                    manifest.stems[i].checksum)
                return false;
        }
        return true;
    }

    // Reads each candidate whole. The bad ones stay until there is something to put in their place.
    std::shared_ptr<const CachedStems> find()
    {
        auto entries = entriesIn(folder_);
        // The whole song first, which serves everyone.
        std::ranges::stable_partition(entries, [](const Entry &entry) { return !entry.sound.part; });
        for (const auto &entry : entries)
        {
            if (!entry.sound.serves(sound()))
                continue;
            std::shared_ptr<const Pin> pin;
            {
                // From here on nobody deletes it. If someone just has, it cannot be read below.
                const std::lock_guard lock(pins().mutex);
                pin = pins().pin(entry.path / kManifestName);
            }
            auto expected = manifest_;
            expected.part = entry.sound.part;
            if (const auto manifest = readManifest(pin->path, expected); manifest && isWhole(entry.path, *manifest))
            {
                detail::markFileUsed(pin->path); // Again, because the manifest was read. See markFileUsed().
                return give(std::move(pin), *manifest);
            }
        }
        return nullptr;
    }

    std::shared_ptr<const CachedStems> make()
    {
        // Before making room, or other songs would lose their stems for nothing.
        if (const auto error = options_.separator->missing([this] { control_.poll(); }))
            throw Failure{failureCode(error->code), error->message};
        requireSpace();
        const WorkFolder folder(folder_);
        const auto work = folder.path / "work";
        const auto input = prepareInput(work);
        const auto asked = separate(work, input, folder.path.filename());
        std::error_code ignored;
        fs::remove(input, ignored);

        double peak = 0;
        for (std::size_t i = 0; i < kStemCount; ++i)
            peak = std::max(peak, bringBack(work, i, asked));
        auto manifest = manifest_;
        if (peak > kLoudest)
            manifest.gainDb = 20 * std::log10(kLoudest / peak);
        for (std::size_t i = 0; i < kStemCount; ++i)
            manifest.stems.push_back(save(folder.path, work, i, asked, std::pow(10, manifest.gainDb / 20)));
        writeManifest(folder.path, manifest);

        // The stems have to be the ones of the song that gives the name.
        std::string message;
        if (hashFile<detail::Sha256>(options_.sourcePath, control_, kSaved, 0.99, message) != manifest_.song)
            throw Failure{Code::SourceChanged, "Another program changed the song while it was being separated"};
        // Nothing of the separator is published, not even a temporary file that it forgot.
        if (const auto error = retry([&](std::error_code &e) { fs::remove_all(work, e); }))
            throw Failure{Code::WriteFailed, error.message()};
        // Another call may have finished the same song first.
        if (auto stems = find())
            return stems;
        control_.poll();
        return publish(folder.path, manifest);
    }

    // At most, the song and four stems are there at the same time without compression, each one at the larger rate. The
    // stems of a part are short, and then the most is the song at both rates. Minutes of work should not end in a disk
    // that was full from the start, and old stems that nobody needs should not stop it from starting.
    void requireSpace()
    {
        const auto frameBytes =
            manifest_.channels * sizeof(float) * std::max(1.0, static_cast<double>(modelRate_) / manifest_.sampleRate);
        const auto song = static_cast<double>(manifest_.frames) * frameBytes;
        const auto asked = askedOf(manifest_.frames * modelRate_ / manifest_.sampleRate);
        const auto stem = static_cast<double>(asked.song.length()) * frameBytes;
        const auto needed = static_cast<std::uint64_t>(std::ceil(std::max(2 * song, song + kStemCount * stem)));
        const auto lacking = [&]() -> std::uint64_t {
            std::error_code error;
            const std::uint64_t free = freeBytes_ ? freeBytes_() : fs::space(folder_, error).available;
            return error || free >= needed ? 0 : needed - free;
        };
        const auto bytes = lacking();
        if (bytes == 0)
            return;
        // Reading the songs that wait takes time, so not for an answer that is already known.
        const auto mayFit = [&] {
            const std::lock_guard lock(pins().mutex);
            return totalSize(removableSongs(folder_, {sound()})) >= bytes;
        }();
        std::vector<fs::path> aside;
        if (mayFit)
            aside = removeUnneeded(
                [&](const std::vector<Sound> &staying) { return setOldestAside(folder_, bytes, staying); });
        for (const auto &song : aside)
            retry([&](std::error_code &error) { fs::remove_all(song, error); });
        if (aside.empty() || lacking() > 0)
            throw Failure{Code::WriteFailed, "There is not enough space on the disk"};
    }

    void spend(const fs::path &file)
    {
        std::error_code error;
        if (writeBudget_)
            *writeBudget_ -= std::min<std::uint64_t>(*writeBudget_, fs::file_size(file, error));
    }

    // Like the time stretch and the analysis, the separator hears silence where a sample of the song is damaged.
    fs::path prepareInput(const fs::path &work)
    {
        std::string message;
        detail::WavReader reader;
        if (reader.open(options_.sourcePath, kBlockFrames, message) != detail::WavOpenStatus::Ok)
            throw Failure{Code::SourceUnreadable, message};
        if (reader.sampleRate() != manifest_.sampleRate || reader.channels() != manifest_.channels ||
            reader.frames() != manifest_.frames)
            throw Failure{Code::SourceChanged, "Another program changed the song"};
        const auto song = work / "song.wav";
        detail::WavWriter writer(detail::Durability::Rebuildable);
        if (!writer.open(song, reader.sampleRate(), reader.channels(), detail::kRf64ThresholdBytes, writeBudget_,
                         message))
            throw Failure{Code::WriteFailed, message};
        std::span<const float> block;
        do
        {
            control_.poll();
            if (!reader.nextBlock(block, message))
                throw Failure{Code::SourceUnreadable, message};
            if (!writer.writeInterleavedFrames(block.data(), block.size() / static_cast<std::size_t>(reader.channels()),
                                               message))
                throw Failure{Code::WriteFailed, message};
        } while (!block.empty());
        bool rf64 = false;
        if (!writer.finalize(rf64, message) || writer.publishNoOverwrite(song, message) != detail::PublishStatus::Ok)
            throw Failure{Code::WriteFailed, message};
        spend(song);
        if (modelRate_ == manifest_.sampleRate)
            return song;
        const auto input = work / "input.wav";
        convert(song, input, modelRate_, kCheckedCache, kConverted);
        return input;
    }

    // Both ways go through the converter of the import, which keeps the start of the sound in its place.
    void convert(const fs::path &from, const fs::path &to, int rate, double start, double end)
    {
        DecodeOptions options;
        options.sourcePath = from;
        options.outputPath = to;
        options.targetSampleRate = rate;
        options.rebuildable = true;
        options.onProgress = [&](double fraction) { control_.report(start, end, fraction); };
        options.isCancelled = [&] { return control_.cancelled(); };
        detail::DecodeHooks hooks;
        hooks.failWriteAfterBytes = writeBudget_;
        const auto result = detail::decodeToWavWithHooks(options, hooks);
        if (result.cancelled())
            throw Cancelled{};
        if (!result.ok())
            throw Failure{result.error->code == DecodeErrorCode::WriteFailed ? Code::WriteFailed : Code::InternalError,
                          result.error->message};
        spend(to);
        std::error_code ignored;
        fs::remove(from, ignored);
    }

    // What the separator is asked for.
    struct Asked
    {
        SampleRange input; // in frames of the model
        SampleRange song;  // the samples of the song at the same instants
    };
    // For a part, a little more than it has, because the filter that brings the stems back hears both sides of each
    // sample. It has to start at an instant that has a frame at the two rates, like the start of the song. From another
    // place, the samples would not be the ones that the whole song gives.
    Asked askedOf(std::int64_t inputFrames) const
    {
        const auto &part = manifest_.part;
        if (!part)
            return {{0, inputFrames}, {0, manifest_.frames}};
        if (modelRate_ == manifest_.sampleRate)
            return {*part, *part};
        // Such an instant comes every so many frames, and samples of the song.
        const auto common = std::gcd(modelRate_, manifest_.sampleRate);
        const std::int64_t frames = modelRate_ / common, samples = manifest_.sampleRate / common;
        const auto first = std::max<std::int64_t>(part->startSample * frames / samples - kFilterFrames, 0) / frames;
        const auto end = std::min(part->endSample * frames / samples + 1 + kFilterFrames, inputFrames);
        return {{first * frames, end},
                {first * samples, end == inputFrames ? manifest_.frames : end * samples / frames}};
    }

    Asked separate(const fs::path &work, const fs::path &input, const fs::path &folderName)
    {
        std::string message;
        detail::WavReader reader;
        if (reader.open(input, 1, message) != detail::WavOpenStatus::Ok)
            throw Failure{Code::InternalError, message};
        // Other programs may not know the long form of the paths of Windows.
        const auto given = options_.cacheDirectory / folderName / work.filename();
        SeparationRequest request;
        request.input = given / input.filename();
        for (std::size_t i = 0; i < kStemCount; ++i)
            request.outputs[i] = stemFile(given, i, ".wav");
        request.onProgress = [&](double fraction) { control_.report(kConverted, kSeparated, fraction); };
        request.isCancelled = [&] { return control_.cancelled(); };
        const auto asked = askedOf(reader.frames());
        if (manifest_.part)
            request.part = asked.input;

        SeparationResult result;
        try
        {
            result = options_.separator->separate(request);
        }
        catch (const std::exception &error)
        {
            throw Failure{Code::SeparatorFailed, error.what()};
        }
        control_.poll();
        if (result.status == SeparationStatus::Cancelled)
            throw Failure{Code::SeparatorFailed, "The separator stopped without being asked to"};
        if (result.status == SeparationStatus::Error)
        {
            const auto error = result.error.value_or(SeparationError{});
            throw Failure{failureCode(error.code), error.message};
        }
        return asked;
    }

    // Checks what the separator wrote and leaves it at the rate of the song. Returns its loudest sample.
    double bringBack(const fs::path &work, std::size_t stem, const Asked &asked)
    {
        const auto path = stemFile(work, stem, ".wav");
        const auto peak = measure(path, modelRate_, asked.input.length(), 0);
        if (modelRate_ == manifest_.sampleRate)
            return peak;
        const auto back = stemFile(work, stem, "-back.wav");
        const auto step = (kSaved - kSeparated) / 2 / kStemCount;
        const auto start = kSeparated + step * static_cast<double>(stem);
        convert(path, back, manifest_.sampleRate, start, start + step);
        if (const auto error = retry([&](std::error_code &e) { fs::rename(back, path, e); }))
            throw Failure{Code::WriteFailed, error.message()};
        // The length goes through two roundings, each of less than a sample of its own rate.
        return measure(path, manifest_.sampleRate, asked.song.length(), manifest_.sampleRate / modelRate_ + 2);
    }

    double measure(const fs::path &path, int rate, std::int64_t frames, std::int64_t margin)
    {
        std::string message;
        detail::WavReader reader;
        if (reader.open(path, kBlockFrames, message) != detail::WavOpenStatus::Ok)
            throw Failure{Code::SeparatorFailed, message};
        if (reader.sampleRate() != rate || reader.channels() != manifest_.channels ||
            std::abs(reader.frames() - frames) > margin)
            throw Failure{Code::SeparatorFailed, "A stem does not have the length, rate or channels of the song"};
        double peak = 0;
        std::span<const float> block;
        do
        {
            control_.poll();
            if (!reader.nextBlock(block, message))
                throw Failure{Code::SeparatorFailed, message};
            for (const auto sample : block)
                peak = std::max(peak, std::abs(static_cast<double>(sample)));
        } while (!block.empty());
        if (reader.damaged() || peak > kAbsurdPeak)
            throw Failure{Code::SeparatorFailed, "A stem has samples that are not sound"};
        return peak;
    }

    StemFile save(const fs::path &folder, const fs::path &work, std::size_t stem, const Asked &asked, double gain)
    {
        std::string message;
        const auto source = stemFile(work, stem, ".wav"), target = stemFile(folder, stem, ".flac");
        detail::WavReader reader;
        const auto kept = manifest_.part.value_or(SampleRange{0, manifest_.frames});
        if (reader.open(source, kBlockFrames, message) != detail::WavOpenStatus::Ok ||
            !reader.skipFrames(kept.startSample - asked.song.startSample, message))
            throw Failure{Code::InternalError, message};
        const auto step = (kSaved - kSeparated) / 2 / kStemCount;
        const auto start = (kSeparated + kSaved) / 2 + step * static_cast<double>(stem);
        detail::FlacWriter writer;
        if (!writer.open(target, manifest_.sampleRate, manifest_.channels, writeBudget_, message))
            throw Failure{Code::WriteFailed, message};
        std::vector<float> block(kBlockFrames * static_cast<std::size_t>(manifest_.channels));
        for (std::int64_t done = 0; done < kept.length();)
        {
            control_.report(start, start + step, static_cast<double>(done) / static_cast<double>(kept.length()));
            control_.poll();
            const auto count = std::min<std::int64_t>(kBlockFrames, kept.length() - done);
            // Gives silence past the end, if the rounding of the rates left the stem short.
            if (!reader.readInterleaved(block.data(), static_cast<std::size_t>(count), message))
                throw Failure{Code::InternalError, message};
            if (!writer.write(std::span(block).first(static_cast<std::size_t>(count * manifest_.channels)), gain,
                              message))
                throw Failure{Code::WriteFailed, message};
            done += count;
        }
        if (!writer.publish(target, message))
            throw Failure{Code::WriteFailed, message};
        spend(target);

        // Read back from the disk, so what is checked later is what was really written.
        const auto checksum = hashFile<detail::ContentHash>(target, control_, start, start + step, message);
        const auto use = detail::inspectFileUse(target);
        if (!checksum || !use)
            throw Failure{Code::WriteFailed, message};
        reader = detail::WavReader{}; // Closes the file, or Windows would not delete it.
        std::error_code ignored;
        fs::remove(source, ignored);
        return {std::string(kStemNames[stem]), use->size, *checksum};
    }

    void writeManifest(const fs::path &folder, const Manifest &manifest) const
    {
        const auto text = encode(manifest);
        std::string message;
        detail::AtomicTempFile file(detail::Durability::Rebuildable);
        if (!file.createForTarget(folder / kManifestName, writeBudget_, message) ||
            !file.writeAll(text.data(), text.size(), message) || !file.flushAndClose(message) ||
            file.publishNoOverwrite(folder / kManifestName, message) != detail::PublishStatus::Ok)
            throw Failure{Code::WriteFailed, message};
    }

    std::shared_ptr<const CachedStems> publish(const fs::path &folder, const Manifest &manifest)
    {
        const std::lock_guard lock(pins().mutex);
        // Damaged, from another model, or a part of what is now ready. What has more of the song than that stays, even
        // when find() could not use it: this does not replace it, and it may be good again by now.
        for (const auto &entry : entriesIn(folder_))
            if (sound().serves(entry.sound) && !pins().contains(entry.path / kManifestName) && hasOnlyStems(entry.path))
                removeSong(entry.path);
        std::string message;
        const auto name = nameOf(sound());
        auto target = folder_ / name;
        for (int i = 2; detail::inspectPathNoFollow(target, message) == detail::PathStatus::Exists; ++i)
            target = folder_ / (name + "-" + std::to_string(i));
        if (const auto error = retry([&](std::error_code &e) { fs::rename(folder, target, e); }))
            throw Failure{Code::WriteFailed, error.message()};
        return give(pins().pin(target / kManifestName), manifest);
    }

    const StemCacheOptions &options_;
    Control control_;
    const std::function<std::uint64_t()> freeBytes_;
    std::optional<std::uint64_t> writeBudget_;
    int modelRate_ = 0;
    fs::path folder_; // canonical
    // What is known before the separation. The volume and the files come after it.
    Manifest manifest_;
};
} // namespace

std::optional<SampleRange> partOfSong(const std::optional<SampleRange> &asked, std::int64_t durationSamples)
{
    if (!asked)
        return {};
    const auto part = asked->within(durationSamples);
    return part.contains({0, durationSamples}) ? std::nullopt : std::optional(part);
}

StemCacheResult prepareStems(const StemCacheOptions &options)
{
    return detail::prepareStemsWithHooks(options, {});
}

std::optional<std::string> stemsFolderOf(const std::filesystem::path &wav)
{
    try
    {
        std::string ignored;
        return detail::hashFile<detail::Sha256>(wav, [](double) {}, ignored);
    }
    catch (...)
    {
        return {};
    }
}

StemCacheResult detail::prepareStemsWithHooks(const StemCacheOptions &options, const StemCacheHooks &hooks)
{
    const auto failed = [](Code code, std::string message) {
        return StemCacheResult{StemStatus::Error, {}, StemError{code, std::move(message)}, false, 0};
    };
    try
    {
        return Preparation(options, hooks).run();
    }
    catch (const Cancelled &)
    {
        return {StemStatus::Cancelled, {}, {}, false, 0};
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
        return failed(Code::InternalError, "Unknown failure while separating the song");
    }
}
} // namespace deejai::media
