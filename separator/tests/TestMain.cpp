#include "Program.h"
#include "TestSupport.h"

#include <catch2/catch_session.hpp>

#include <chrono>
#include <iostream>
#include <limits>
#include <thread>
#include <vector>

#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <sys/resource.h>
#endif

using namespace deejai::separator;

namespace
{
bool hasLowPriority()
{
#if defined(_WIN32)
    const auto priority = ::GetPriorityClass(::GetCurrentProcess());
    return priority == BELOW_NORMAL_PRIORITY_CLASS || priority == IDLE_PRIORITY_CLASS;
#else
    return ::getpriority(PRIO_PROCESS, 0) >= 5;
#endif
}

class FalseModel final : public SegmentModel
{
  public:
    explicit FalseModel(std::string kind) : kind_(std::move(kind))
    {
    }

    void run(std::span<const float> mix, std::span<float> stems) override
    {
        if (kind_ == "priority" && !hasLowPriority())
            throw std::runtime_error("The priority is not low");
        if (kind_ == "memory")
            std::vector<float>(std::numeric_limits<std::ptrdiff_t>::max() / sizeof(float)).swap(tooMuch_);
        // The first segment is quick, so that the test sees the program already at work.
        if (kind_ == "slow" || (kind_ == "endless" && segments_ > 0))
            std::this_thread::sleep_for(kind_ == "slow" ? std::chrono::milliseconds(300) : std::chrono::seconds(60));
        for (std::size_t i = 0; i < stems.size(); ++i)
            stems[i] = test::kGains[i / mix.size()] * mix[i % mix.size()];
        // Like the real model, it hears the whole segment at once. Here each sample also depends on the one as far from
        // the other end, so it changes when the segment starts elsewhere or misses some of the song.
        if (kind_ == "mirror")
            for (std::size_t i = 0; i < stems.size(); ++i)
            {
                const auto sample = i % mix.size(), side = mix.size() / 2;
                stems[i] += mix[sample / side * side + (side - 1 - sample % side)] / 2;
            }
        if (kind_ == "broken" && segments_ == 1)
            stems[stems.size() / 2] = std::numeric_limits<float>::quiet_NaN();
        ++segments_;
    }

  private:
    std::string kind_;
    int segments_ = 0;
    std::vector<float> tooMuch_;
};
} // namespace

int main(int argc, char **argv)
{
    if (argc > 3 && std::string(argv[1]) == "--as-program")
    {
        auto arguments = programArguments(argc, argv);
        ProgramOptions options;
        options.openModel = [kind = arguments[1]](const std::filesystem::path &) {
            return std::make_unique<FalseModel>(kind);
        };
        if (arguments[2] != "-")
            options.failWriteAfterBytes = std::stoull(arguments[2]);
        arguments.erase(arguments.begin(), arguments.begin() + 3);
        return static_cast<int>(runSeparator(arguments, options, std::cout));
    }
    return Catch::Session().run(argc, argv);
}
