#pragma once

#include "Separation.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <memory>
#include <optional>
#include <span>
#include <stdexcept>
#include <string>
#include <vector>

namespace deejai::separator
{
enum class ExitCode
{
    Ok = 0,
    BadUsage = 2,
    // Something it needs is not on this computer, such as the weights. Trying again does not help until it is.
    Unavailable = 3,
    // A stem could not be written, most likely because the disk is full.
    WriteFailed = 4,
    Failed = 5,
    NoMemory = 6,
    // The disk of the output cannot hold an unfinished file. Making room in it does not help, only another disk.
    UnsupportedDisk = 7,
};

class ModelUnavailable : public std::runtime_error
{
  public:
    using std::runtime_error::runtime_error;
};

struct ProgramOptions
{
    // Throws ModelUnavailable.
    std::function<std::unique_ptr<SegmentModel>(const std::filesystem::path &weights)> openModel;
    // Tests use it to run out of disk. Counted over the four stems.
    std::optional<std::uint64_t> failWriteAfterBytes;
};

// The arguments in UTF-8 on every system, without the name of the program.
std::vector<std::string> programArguments(int argc, char **argv);

// deejai_separator --weights <file.th> --input <song.wav> --output <folder> [--from <frame> --to <frame>]
//
// Writes vocals.wav, drums.wav, bass.wav and other.wav in a folder that exists, in 32-bit float and with the rate,
// channels and length of the song, which must be a 32-bit float WAV at 44.1 kHz. Never replaces a file. The names
// appear only when all four are whole, and an unfinished file disappears with the process, even if it is killed.
//
// With --from and --to, the files only have the frames of the song from the first one up to the second one, which is
// not included. They are the same as in the stems of the whole song, and take less time. See separate().
//
// Lowers the priority of the whole process. Writes one JSON object per line and flushes each one:
//   {"type":"progress","value":0.25}
//   {"type":"done","seconds":104.2,"peakBytes":2535456768}
//   {"type":"error","code":"unavailable","message":"..."}
// The codes are usage, unavailable, writeFailed, failed, noMemory and unsupportedDisk. The message is for the log.
// The last line is always "done" or "error", unless it was killed, which Linux may do when the memory runs out.
ExitCode runSeparator(std::span<const std::string> arguments, const ProgramOptions &options, std::ostream &output);
} // namespace deejai::separator
