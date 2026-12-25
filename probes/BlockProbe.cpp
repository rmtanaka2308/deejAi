#include "BlockProbe.h"
#include <ostream>

// Stubs: the acceptance tests of #167 come before the code.
std::optional<Variant> parseVariant(std::string_view) noexcept
{
    return std::nullopt;
}

ProbeResult runProbe(const ProbeOptions &)
{
    return {};
}

int runProbeCommand(const std::vector<std::string> &, std::ostream &out)
{
    out << "{}\n";
    return 3;
}
