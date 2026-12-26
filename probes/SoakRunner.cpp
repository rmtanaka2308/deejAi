#include "SoakRunner.h"
#include <ostream>

// Stub only for the acceptance-tests-first stage (AGENTS.md step 3).
// Behavior will be implemented after the acceptance tests are approved.
SoakResult runSoak(const SoakOptions &)
{
    return {};
}

void writeSoakJson(std::ostream &out, const SoakOptions &, const SoakResult &)
{
    out << "{}\n";
}

int runSoakCommand(const std::vector<std::string> &, std::ostream &out)
{
    out << "{}\n";
    return 3;
}
