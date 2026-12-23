#include "TimelineBenchmark.h"

#include <chrono>
#include <cmath>
#include <numeric>
#include <thread>

#if JUCE_WINDOWS
#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#endif

namespace deejai
{
namespace
{

constexpr double kPi = 3.14159265358979323846;

#if JUCE_WINDOWS
HWND getNativeHwnd(juce::Component *windowComponent)
{
    if (windowComponent == nullptr)
        return nullptr;
    if (auto *peer = windowComponent->getPeer())
        return static_cast<HWND>(peer->getNativeHandle());
    return nullptr;
}

juce::String readWebView2RuntimeVersion()
{
    constexpr const char *keys[] = {
        "HKEY_LOCAL_MACHINE\\SOFTWARE\\WOW6432Node\\Microsoft\\EdgeUpdate\\Clients\\"
        "{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}\\pv",
        "HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\"
        "{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}\\pv",
        "HKEY_CURRENT_USER\\SOFTWARE\\Microsoft\\EdgeUpdate\\Clients\\"
        "{F3017226-FE2A-4295-8BDF-00C3A9A7E4C5}\\pv",
    };
    for (const auto *key : keys)
    {
        const auto value = juce::WindowsRegistry::getValue(key);
        if (value.isNotEmpty())
            return value;
    }
    return "Desconhecida";
}

juce::String readPrimaryGpuName()
{
    DISPLAY_DEVICEW device{};
    device.cb = sizeof(device);
    for (DWORD index = 0; EnumDisplayDevicesW(nullptr, index, &device, 0); ++index)
    {
        if ((device.StateFlags & DISPLAY_DEVICE_PRIMARY_DEVICE) != 0)
            return juce::String(device.DeviceString);
    }
    return "Desconhecida";
}
#endif

double computePercentile(std::vector<double> sortedValues, double p)
{
    if (sortedValues.empty())
        return 0.0;
    if (sortedValues.size() == 1)
        return sortedValues.front();
    const double idx = (p / 100.0) * static_cast<double>(sortedValues.size() - 1);
    const auto lo = static_cast<size_t>(std::floor(idx));
    const auto hi = static_cast<size_t>(std::ceil(idx));
    if (lo == hi)
        return sortedValues[lo];
    const double frac = idx - static_cast<double>(lo);
    return sortedValues[lo] * (1.0 - frac) + sortedValues[hi] * frac;
}

double round3(double v)
{
    return std::round(v * 1000.0) / 1000.0;
}

double round2(double v)
{
    return std::round(v * 100.0) / 100.0;
}

} // namespace

BenchmarkOptions parseBenchmarkOptions(const juce::String &arguments)
{
    BenchmarkOptions options;
    juce::StringArray tokens;
    tokens.addTokens(arguments, " \t\r\n", "\"");
    tokens.removeEmptyStrings();

    for (auto raw : tokens)
    {
        const auto token = raw.unquoted();
        if (token == "--timeline-benchmark")
        {
            options.enabled = true;
        }
        else if (token.startsWith("--output="))
        {
            const auto path = token.fromFirstOccurrenceOf("--output=", false, false).unquoted();
            if (path.isNotEmpty())
                options.outputFile = juce::File::getCurrentWorkingDirectory().getChildFile(path);
        }
        else if (token.startsWith("--size="))
        {
            const auto value = token.fromFirstOccurrenceOf("--size=", false, false).unquoted().toLowerCase();
            if (value == "maximized" || value == "1280x720")
                options.sizeMode = value;
        }
        else if (token.startsWith("--label="))
        {
            const auto value = token.fromFirstOccurrenceOf("--label=", false, false).unquoted();
            if (value.isNotEmpty())
                options.label = value;
        }
        else if (token.startsWith("--runs="))
        {
            const int parsed = token.fromFirstOccurrenceOf("--runs=", false, false).getIntValue();
            if (parsed >= 1 && parsed <= 50)
                options.runs = parsed;
        }
    }

    if (options.enabled)
    {
        if (options.label.isEmpty() || (options.label == "1280x720" && options.sizeMode == "maximized"))
            options.label = options.sizeMode;
        if (options.outputFile == juce::File{})
            options.outputFile = juce::File::getCurrentWorkingDirectory().getChildFile("timeline-benchmark.json");
    }

    return options;
}

juce::var collectSystemInfo(juce::Component *windowComponent)
{
    auto *info = new juce::DynamicObject();
    info->setProperty("os", juce::SystemStats::getOperatingSystemName());
#if JUCE_DEBUG
    info->setProperty("buildConfig", "Debug");
#else
    info->setProperty("buildConfig", "Release");
#endif
    info->setProperty("cpu", juce::SystemStats::getCpuModel());
    info->setProperty("logicalCores", juce::SystemStats::getNumCpus());

    auto *display = new juce::DynamicObject();
    int physicalWidth = 0;
    int physicalHeight = 0;
    double refreshRateHz = 60.0;
    double scale = 1.0;
    int windowDpi = 96;
    double windowScale = 1.0;

    if (const auto *primary = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
    {
        scale = primary->scale;
        physicalWidth = static_cast<int>(std::round(primary->totalArea.getWidth() * scale));
        physicalHeight = static_cast<int>(std::round(primary->totalArea.getHeight() * scale));
    }

#if JUCE_WINDOWS
    info->setProperty("gpu", readPrimaryGpuName());
    info->setProperty("webView2RuntimeVersion", readWebView2RuntimeVersion());

    DEVMODEW mode{};
    mode.dmSize = sizeof(mode);
    if (EnumDisplaySettingsW(nullptr, ENUM_CURRENT_SETTINGS, &mode) != 0)
    {
        physicalWidth = static_cast<int>(mode.dmPelsWidth);
        physicalHeight = static_cast<int>(mode.dmPelsHeight);
        if (mode.dmDisplayFrequency > 0)
            refreshRateHz = static_cast<double>(mode.dmDisplayFrequency);
    }

    if (auto *hwnd = getNativeHwnd(windowComponent))
    {
        const UINT dpi = GetDpiForWindow(hwnd);
        if (dpi > 0)
        {
            windowDpi = static_cast<int>(dpi);
            windowScale = static_cast<double>(dpi) / 96.0;
        }
    }
#else
    info->setProperty("gpu", "Desconhecida");
    info->setProperty("webView2RuntimeVersion", "N/A");
    juce::ignoreUnused(windowComponent);
#endif

    display->setProperty("physicalWidth", physicalWidth);
    display->setProperty("physicalHeight", physicalHeight);
    display->setProperty("refreshRateHz", refreshRateHz);
    display->setProperty("scale", scale);
    display->setProperty("windowDpi", windowDpi);
    display->setProperty("windowScale", windowScale);
    info->setProperty("display", juce::var(display));

    return juce::var(info);
}

juce::var captureWindowState(juce::Component *windowComponent)
{
    auto *state = new juce::DynamicObject();
    bool visible = false;
    bool minimized = false;
    bool maximized = false;
    bool foreground = false;
    bool foregroundSameProcess = false;
    int clientWidth = 0;
    int clientHeight = 0;
    int windowWidth = 0;
    int windowHeight = 0;
    double dpiScale = 1.0;

    if (windowComponent != nullptr)
    {
        visible = windowComponent->isVisible();
        clientWidth = windowComponent->getWidth();
        clientHeight = windowComponent->getHeight();
        windowWidth = windowComponent->getWidth();
        windowHeight = windowComponent->getHeight();

#if JUCE_WINDOWS
        if (auto *hwnd = getNativeHwnd(windowComponent))
        {
            visible = IsWindowVisible(hwnd) != 0;
            minimized = IsIconic(hwnd) != 0;
            maximized = IsZoomed(hwnd) != 0;
            const HWND fg = GetForegroundWindow();
            foreground = (fg == hwnd) || (fg != nullptr && IsChild(hwnd, fg) != 0);
            DWORD fgPid = 0;
            if (fg != nullptr)
                GetWindowThreadProcessId(fg, &fgPid);
            foregroundSameProcess = fgPid == GetCurrentProcessId();

            RECT clientRect{};
            if (GetClientRect(hwnd, &clientRect) != 0)
            {
                clientWidth = static_cast<int>(clientRect.right - clientRect.left);
                clientHeight = static_cast<int>(clientRect.bottom - clientRect.top);
            }
            RECT windowRect{};
            if (GetWindowRect(hwnd, &windowRect) != 0)
            {
                windowWidth = static_cast<int>(windowRect.right - windowRect.left);
                windowHeight = static_cast<int>(windowRect.bottom - windowRect.top);
            }
            const UINT dpi = GetDpiForWindow(hwnd);
            if (dpi > 0)
                dpiScale = static_cast<double>(dpi) / 96.0;
        }
#endif
    }

    state->setProperty("visible", visible);
    state->setProperty("minimized", minimized);
    state->setProperty("maximized", maximized);
    state->setProperty("foreground", foreground);
    state->setProperty("foregroundSameProcess", foregroundSameProcess);
    state->setProperty("clientWidth", clientWidth);
    state->setProperty("clientHeight", clientHeight);
    state->setProperty("windowWidth", windowWidth);
    state->setProperty("windowHeight", windowHeight);
    state->setProperty("dpiScale", dpiScale);
    return juce::var(state);
}

void applyWindowModeAndFocus(juce::DocumentWindow *window, const BenchmarkOptions &options)
{
    if (window == nullptr)
        return;

    const bool maximize = options.sizeMode == "maximized";
    if (maximize)
    {
        if (const auto *primary = juce::Desktop::getInstance().getDisplays().getPrimaryDisplay())
            window->setBounds(primary->userArea);
    }
    else
    {
        window->setContentComponentSize(1280, 720);
        window->centreWithSize(window->getWidth(), window->getHeight());
    }

    window->setVisible(true);
    window->toFront(true);

#if JUCE_WINDOWS
    if (auto *hwnd = getNativeHwnd(window))
    {
        ShowWindow(hwnd, maximize ? SW_MAXIMIZE : SW_RESTORE);
        SetForegroundWindow(hwnd);
        BringWindowToTop(hwnd);
    }
#endif
}

juce::var buildBenchmarkConfigVar(const BenchmarkOptions &options, juce::Component *windowComponent)
{
    auto *cfg = new juce::DynamicObject();
    cfg->setProperty("enabled", options.enabled);
    cfg->setProperty("runs", options.runs);
    cfg->setProperty("sizeMode", options.sizeMode);
    cfg->setProperty("label", options.label);
    cfg->setProperty("outputPath", options.outputFile.getFullPathName());
    cfg->setProperty("systemInfo", collectSystemInfo(windowComponent));
    return juce::var(cfg);
}

bool writeBenchmarkOutput(const juce::File &outputFile, const juce::String &payloadJson)
{
    const auto parent = outputFile.getParentDirectory();
    if (!parent.exists())
        parent.createDirectory();
    return outputFile.replaceWithText(payloadJson, false, false, "\n");
}

AudioLoadSimulator::WorkerThread::WorkerThread(int workerIndex, std::atomic<bool> &activeFlag)
    : juce::Thread("deejAi Audio Load Worker " + juce::String(workerIndex)), index(workerIndex), active(activeFlag),
      phases(kTracks, 0.0f), phaseSteps(kTracks, 0.0f), filters(kTracks * kFiltersPerTrack),
      masterLeft(kBlockSize, 0.0f), masterRight(kBlockSize, 0.0f)
{
    blockWorkMsSamples.reserve(8192);
    for (int t = 0; t < kTracks; ++t)
    {
        const double freq = 55.0 * std::pow(1.055, static_cast<double>(t * 2 + workerIndex));
        phaseSteps[static_cast<size_t>(t)] = static_cast<float>((2.0 * kPi * freq) / kSampleRate);
    }
}

void AudioLoadSimulator::WorkerThread::resetStats()
{
    blockWorkMsSamples.clear();
    blocksProcessed = 0;
    overruns = 0;
    totalWorkMs = 0.0;
    maxWorkMs = 0.0;
}

float AudioLoadSimulator::WorkerThread::processBlock()
{
    float acc = 0.0f;
    for (int pass = 0; pass < kDspPasses; ++pass)
    {
        std::fill(masterLeft.begin(), masterLeft.end(), 0.0f);
        std::fill(masterRight.begin(), masterRight.end(), 0.0f);

        for (int t = 0; t < kTracks; ++t)
        {
            float phase = phases[static_cast<size_t>(t)];
            const float step = phaseSteps[static_cast<size_t>(t)];
            const float pan = (static_cast<float>(t) / static_cast<float>(kTracks - 1)) * 2.0f - 1.0f;
            const float gainL = std::sqrt(0.5f * (1.0f - pan)) * 0.06f;
            const float gainR = std::sqrt(0.5f * (1.0f + pan)) * 0.06f;
            const size_t filterOffset = static_cast<size_t>(t * kFiltersPerTrack);

            for (int s = 0; s < kBlockSize; ++s)
            {
                float sample = std::sin(phase) + 0.25f * std::sin(phase * 3.0f);
                phase += step;
                if (phase > static_cast<float>(2.0 * kPi))
                    phase -= static_cast<float>(2.0 * kPi);

                for (int f = 0; f < kFiltersPerTrack; ++f)
                {
                    auto &bq = filters[filterOffset + static_cast<size_t>(f)];
                    const float out = bq.b0 * sample + bq.z1;
                    bq.z1 = bq.b1 * sample - bq.a1 * out + bq.z2;
                    bq.z2 = bq.b2 * sample - bq.a2 * out;
                    sample = out;
                }

                masterLeft[static_cast<size_t>(s)] += sample * gainL;
                masterRight[static_cast<size_t>(s)] += sample * gainR;
            }

            phases[static_cast<size_t>(t)] = phase;
        }

        // Soft-clip master bus and accumulate a checksum so optimization cannot discard the DSP loop.
        for (int s = 0; s < kBlockSize; ++s)
        {
            const float l = std::tanh(masterLeft[static_cast<size_t>(s)]);
            const float r = std::tanh(masterRight[static_cast<size_t>(s)]);
            acc += l + r;
        }
    }
    return acc;
}

void AudioLoadSimulator::WorkerThread::run()
{
    auto nextWake = std::chrono::steady_clock::now();
    const auto blockPeriod = std::chrono::microseconds(2667);

    while (!threadShouldExit() && active.load(std::memory_order_acquire))
    {
        const int64_t workStart = juce::Time::getHighResolutionTicks();
        sink = processBlock();
        const int64_t workEnd = juce::Time::getHighResolutionTicks();

        const double workMs = juce::Time::highResolutionTicksToSeconds(workEnd - workStart) * 1000.0;
        ++blocksProcessed;
        totalWorkMs += workMs;
        if (workMs > maxWorkMs)
            maxWorkMs = workMs;
        if (workMs > kBudgetMs)
            ++overruns;
        if (blockWorkMsSamples.size() < blockWorkMsSamples.capacity())
            blockWorkMsSamples.push_back(workMs);

        nextWake += blockPeriod;
        const auto now = std::chrono::steady_clock::now();
        if (nextWake > now)
            std::this_thread::sleep_until(nextWake);
        else
            nextWake = now;
    }
}

AudioLoadSimulator::AudioLoadSimulator()
{
    workers.reserve(kWorkerThreads);
    for (int i = 0; i < kWorkerThreads; ++i)
        workers.push_back(std::make_unique<WorkerThread>(i, active));
}

AudioLoadSimulator::~AudioLoadSimulator()
{
    active.store(false, std::memory_order_release);
    for (auto &worker : workers)
        worker->stopThread(2000);
}

bool AudioLoadSimulator::startSimulation()
{
    active.store(false, std::memory_order_release);
    for (auto &worker : workers)
    {
        worker->stopThread(2000);
        worker->resetStats();
    }
    startTicks = juce::Time::getHighResolutionTicks();
    active.store(true, std::memory_order_release);
    for (auto &worker : workers)
        if (!worker->startThread(juce::Thread::Priority::high))
        {
            stopAndCollectStats();
            return false;
        }
    return true;
}

juce::var AudioLoadSimulator::stopAndCollectStats()
{
    const bool wasStarted = startTicks != 0;
    active.store(false, std::memory_order_release);
    for (auto &worker : workers)
        worker->stopThread(2000);
    if (!wasStarted)
        return juce::var();

    const int64_t endTicks = juce::Time::getHighResolutionTicks();
    const double enabledDurationMs = juce::Time::highResolutionTicksToSeconds(endTicks - startTicks) * 1000.0;
    startTicks = 0;

    std::vector<double> allSamples;
    int64_t totalBlocks = 0;
    int64_t totalOverruns = 0;
    double totalWorkMs = 0.0;
    double maxWorkMs = 0.0;
    for (const auto &worker : workers)
    {
        totalBlocks += worker->blocksProcessed;
        totalOverruns += worker->overruns;
        totalWorkMs += worker->totalWorkMs;
        if (worker->maxWorkMs > maxWorkMs)
            maxWorkMs = worker->maxWorkMs;
        allSamples.insert(allSamples.end(), worker->blockWorkMsSamples.begin(), worker->blockWorkMsSamples.end());
    }

    std::sort(allSamples.begin(), allSamples.end());
    const double avgMs = totalBlocks > 0 ? totalWorkMs / static_cast<double>(totalBlocks) : 0.0;
    const double p95Ms = computePercentile(allSamples, 95.0);
    const double dutyCycle = kBudgetMs > 0.0 ? (avgMs / kBudgetMs) * 100.0 : 0.0;

    auto *stats = new juce::DynamicObject();
    stats->setProperty("enabledDurationMs", round2(enabledDurationMs));
    stats->setProperty("blocksProcessed", static_cast<int>(totalBlocks));
    stats->setProperty("overruns", static_cast<int>(totalOverruns));
    stats->setProperty("avgBlockWorkMs", round3(avgMs));
    stats->setProperty("p95BlockWorkMs", round3(p95Ms));
    stats->setProperty("maxBlockWorkMs", round3(maxWorkMs));
    stats->setProperty("budgetMs", round3(kBudgetMs));
    stats->setProperty("dutyCyclePercent", round2(dutyCycle));
    stats->setProperty("threads", kWorkerThreads);
    stats->setProperty("tracksSimulated", kTracks);
    stats->setProperty("filtersPerTrack", kFiltersPerTrack);
    stats->setProperty("dspPasses", kDspPasses);
    return juce::var(stats);
}

} // namespace deejai
