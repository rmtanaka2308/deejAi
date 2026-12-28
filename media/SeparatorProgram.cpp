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
                                   std::string weightsSha256, std::function<void()> weightsUnreadable)
    : program_(std::move(program)), weights_(std::move(weights)), weightsSha256_(std::move(weightsSha256)),
      weightsUnreadable_(std::move(weightsUnreadable))
{
}

SeparatorIdentity SeparatorProgram::identity() const
{
    return {"htdemucs-955717e8", "1", 44100};
}

std::optional<SeparationError> SeparatorProgram::missing(const std::function<void()> &poll) const
{
    // Without arguments it ends at once, but the system had to open it, with its libraries.
    detail::ChildProgram program({program_});
    for (std::string ignored; program.follow(ignored);)
        poll();
    if (const auto end = program.end(); end.cause != End::Cause::Exited)
        return SeparationError{*problemOf(end), "The system did not open the separator"};

    std::string message;
    if (detail::inspectPathNoFollow(weights_, message) == detail::PathStatus::NotFound)
        return SeparationError{Code::ModelMissing, "There are no weights"};
    bool held = false;
    const auto hash = detail::hashFile<detail::Sha256>(weights_, [&](double) { poll(); }, message, &held);
    if (!hash)
    {
        // Another program may hold them for a moment, which does not make them wrong.
        if (held || !weightsUnreadable_)
            return SeparationError{Code::Unavailable, "Cannot read the weights: " + message};
        // They stay, because they may still be good. The download reads them again before it brings others.
        weightsUnreadable_();
        return SeparationError{Code::ModelMissing, "Cannot read the weights: " + message};
    }
    if (weightsSha256_.empty() || *hash == weightsSha256_)
        return {};
    // Of no use to anyone, and while they are there it looks as if there is nothing to download.
    if (const auto error =
            detail::retry([&](std::error_code &e) { fs::remove(detail::toNativeLongPath(weights_), e); }))
        return SeparationError{Code::Unavailable, "Cannot delete the wrong weights: " + error.message()};
    return SeparationError{Code::ModelMissing, "The weights were not those of the model"};
}

SeparationResult SeparatorProgram::separate(const SeparationRequest &request)
{
    const auto failed = [](Code code, std::string message) {
        return SeparationResult{SeparationStatus::Error, SeparationError{code, std::move(message)}};
    };
    const WorkFolder folder(request.outputs[0].parent_path() / "separator");
    // Ends before the folder goes away.
    detail::ChildProgram program({program_, "--weights", weights_, "--input", request.input, "--output", folder.path});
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
    if (const auto problem = problemOf(program.end()))
        return failed(*problem, last);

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
