#pragma once

#include "PlatformFile.h"

#include <algorithm>
#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>
#include <vector>

namespace deejai::separator::test
{
// With a space and accents in the name, like the folders of many people.
class TempFolder
{
  public:
    TempFolder()
        : path_(std::filesystem::temp_directory_path() /
                media::detail::utf8ToPath("deejai separação " + std::to_string(++count()) + " " +
                                          std::to_string(std::chrono::system_clock::now().time_since_epoch().count())))
    {
        std::filesystem::create_directories(path_);
    }

    ~TempFolder()
    {
        std::error_code ignored;
        std::filesystem::remove_all(path_, ignored);
    }

    TempFolder(const TempFolder &) = delete;
    TempFolder &operator=(const TempFolder &) = delete;

    const std::filesystem::path &path() const
    {
        return path_;
    }

    // The names of what is inside, in alphabetical order.
    std::vector<std::string> names() const
    {
        std::vector<std::string> names;
        for (const auto &entry : std::filesystem::directory_iterator(path_))
            names.push_back(media::detail::pathToUtf8(entry.path().filename()));
        std::ranges::sort(names);
        return names;
    }

  private:
    static int &count()
    {
        static int value = 0;
        return value;
    }

    std::filesystem::path path_;
};
} // namespace deejai::separator::test
