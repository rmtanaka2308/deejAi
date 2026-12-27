#pragma once

#include "PlatformFile.h"

#include <chrono>
#include <filesystem>
#include <string>
#include <system_error>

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

  private:
    static int &count()
    {
        static int value = 0;
        return value;
    }

    std::filesystem::path path_;
};
} // namespace deejai::separator::test
