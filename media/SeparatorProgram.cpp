#include "SeparatorProgram.h"

#include "CacheFiles.h"
#include "ChildProgram.h"
#include "PlatformFile.h"
#include "Sha256.h"

#include <charconv>
#include <cstddef>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace deejai::media
{
namespace
{
namespace fs = std::filesystem;
using Code = SeparationErrorCode;
using End = detail::ChildProgram::End;

// What the exit codes of separator/Program.h mean, and the ends of which it cannot say anything.
std::optional<Code> problemOf(const End &end)
{
    switch (end.cause)
    {
    case End::Cause::Missing:
        return Code::Unavailable;
    case End::Cause::NoMemory:
        return Code::NoMemory;
    case End::Cause::Failed:
        return Code::Failed;
    case End::Cause::Exited:
        break;
    }
    switch (end.code)
    {
    case 0:
        return {};
    case 3:
        return Code::Unavailable;
    case 4:
        return Code::WriteFailed;
    case 6:
        return Code::NoMemory;
    case 7:
        return Code::UnsupportedDisk;
    default:
        return Code::Failed;
    }
}

// Where the program writes, because it chooses the names. It goes away with what is still inside.
class WorkFolder
{
  public:
    explicit WorkFolder(fs::path folder) : path(std::move(folder))
    {
        // Without a folder, the program says that it cannot write.
        std::error_code ignored;
        fs::create_directories(detail::toNativeLongPath(path), ignored);
    }
    ~WorkFolder()
    {
        detail::retry([this](std::error_code &error) { fs::remove_all(detail::toNativeLongPath(path), error); });
    }
    WorkFolder(const WorkFolder &) = delete;
    WorkFolder &operator=(const WorkFolder &) = delete;

    const fs::path path;
};

std::optional<double> progressIn(std::string_view line)
{
    constexpr std::string_view start = R"({"type":"progress","value":)";
    double value = 0;
    if (!line.starts_with(start) ||
        std::from_chars(line.data() + start.size(), line.data() + line.size(), value).ec != std::errc{})
        return {};
    return value;
}
} // namespace

SeparatorProgram::SeparatorProgram(std::filesystem::path program, std::filesystem::path weights,
                                   std::string weightsSha256, std::function<void()> weightsUnusable)
    : program_(std::move(program)), weights_(std::move(weights)), weightsSha256_(std::move(weightsSha256)),
      weightsUnusable_(std::move(weightsUnusable))
{
}

SeparatorIdentity SeparatorProgram::identity() const
{
    return {"htdemucs-955717e8", "1", 44100};
}

std::optional<SeparatorProgram::VerifiedStamp> SeparatorProgram::currentStamp() const
{
    std::error_code error;
    const auto programPath = detail::toNativeLongPath(program_);
    const auto weightsPath = detail::toNativeLongPath(weights_);
    const auto programSize = fs::file_size(programPath, error);
    if (error)
        return {};
    const auto programTime = fs::last_write_time(programPath, error);
    if (error)
        return {};
    const auto weightsSize = fs::file_size(weightsPath, error);
    if (error)
        return {};
    const auto weightsTime = fs::last_write_time(weightsPath, error);
    if (error)
        return {};
    return VerifiedStamp{programSize, programTime, weightsSize, weightsTime};
}

std::optional<SeparationError> SeparatorProgram::missing(const std::function<void()> &poll) const
{
    const auto stamp = currentStamp();
    if (stamp)
    {
        const std::lock_guard lock(verifiedMutex_);
        if (verified_ && *verified_ == *stamp)
            return {};
    }
    else
    {
        const std::lock_guard lock(verifiedMutex_);
        verified_.reset();
    }

    // Without arguments it ends at once, but the system had to open it, with its libraries.
    detail::ChildProgram program({program_});
    for (std::string ignored; program.follow(ignored);)
        poll();
    if (const auto end = program.end(); end.cause != End::Cause::Exited)
        return SeparationError{*problemOf(end), "The system did not open the separator"};

    std::string message;
    if (detail::inspectPathNoFollow(weights_, message) == detail::PathStatus::NotFound)
        return SeparationError{Code::ModelMissing, "There are no weights"};
    // Whatever is wrong with them, they stay: by now another open app may have put good ones under the same name. The
    // download reads them again before it brings others.
    bool held = false;
    const auto hash = detail::hashFile<detail::Sha256>(weights_, [&](double) { poll(); }, message, &held);
    if (!hash)
    {
        // Another program may hold them for a moment, which does not make them wrong.
        if (held || !weightsUnusable_)
            return SeparationError{Code::Unavailable, "Cannot read the weights: " + message};
        weightsUnusable_();
        return SeparationError{Code::ModelMissing, "Cannot read the weights: " + message};
    }
    if (weightsSha256_.empty() || *hash == weightsSha256_)
    {
        if (const auto verified = currentStamp())
        {
            const std::lock_guard lock(verifiedMutex_);
            verified_ = verified;
        }
        return {};
    }
    if (weightsUnusable_)
        weightsUnusable_();
    return SeparationError{Code::ModelMissing, "The weights were not those of the model"};
}

SeparationResult SeparatorProgram::separate(const SeparationRequest &request)
{
    const auto failed = [](Code code, std::string message) {
        return SeparationResult{SeparationStatus::Error, SeparationError{code, std::move(message)}};
    };
    const WorkFolder folder(request.outputs[0].parent_path() / "separator");
    std::vector<fs::path> words{program_, "--weights", weights_, "--input", request.input, "--output", folder.path};
    if (const auto &part = request.part)
        words.insert(words.end(),
                     {"--from", std::to_string(part->startSample), "--to", std::to_string(part->endSample)});
    // Ends before the folder goes away.
    detail::ChildProgram program(words);
    std::string written, last;
    for (bool running = true; running;)
    {
        running = program.follow(written);
        for (auto end = written.find('\n'); end != std::string::npos; end = written.find('\n'))
        {
            last = written.substr(0, end);
            written.erase(0, end + 1);
            if (const auto progress = progressIn(last))
                request.onProgress(*progress);
        }
        if (request.isCancelled())
            return {SeparationStatus::Cancelled, {}};
    }
    const auto end = program.end();
    // The other arguments are as old as the program itself, so only an older one refuses them.
    if (request.part && end.cause == End::Cause::Exited && end.code == 2)
        return failed(Code::OtherVersion, "The separator is of another version, without --from and --to: " + last);
    if (const auto problem = problemOf(end))
    {
        if (*problem == Code::Unavailable || *problem == Code::ModelMissing)
        {
            const std::lock_guard lock(verifiedMutex_);
            verified_.reset();
        }
        return failed(*problem, last);
    }

    for (std::size_t i = 0; i < kStemCount; ++i)
    {
        const auto stem = detail::toNativeLongPath(folder.path / (std::string(kStemNames[i]) + ".wav"));
        const auto target = detail::toNativeLongPath(request.outputs[i]);
        if (const auto error = detail::retry([&](std::error_code &e) { fs::rename(stem, target, e); }))
            return failed(Code::Failed, error.message());
    }
    return {SeparationStatus::Ok, {}};
}
} // namespace deejai::media
