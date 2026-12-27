#include "Program.h"

#include <iostream>

int main(int argc, char **argv)
{
    using namespace deejai::separator;
    ProgramOptions options;
    options.openModel = [](const std::filesystem::path &) -> std::unique_ptr<SegmentModel> {
        throw ModelUnavailable("Not written yet");
    };
    return static_cast<int>(runSeparator(programArguments(argc, argv), options, std::cout));
}
