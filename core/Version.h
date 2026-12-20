#pragma once
#include <string>

namespace deejai
{
struct Version
{
    unsigned major, minor, patch;
    std::string toString() const;
};
Version appVersion();
} // namespace deejai
