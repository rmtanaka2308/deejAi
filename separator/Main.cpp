#include "HtdemucsModel.h"
#include "Program.h"

#include <iostream>

int main(int argc, char **argv)
{
    using namespace deejai::separator;
    ProgramOptions options;
    options.openModel = openHtdemucs;
    return static_cast<int>(runSeparator(programArguments(argc, argv), options, std::cout));
}
