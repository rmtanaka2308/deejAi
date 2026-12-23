#pragma once

#include <algorithm>
#include <atomic>
#include <juce_gui_extra/juce_gui_extra.h>
#include <vector>

namespace deejai
{

struct BenchmarkOptions
{
    int runs = 5;
    juce::String sizeMode = "1280x720";
    juce::String label = "1280x720";
    juce::File outputFile;
};

// Ignores words it does not know, such as the --timeline-benchmark that used to turn this mode on inside the app.
BenchmarkOptions parseBenchmarkOptions(const juce::String &arguments);
juce::var collectSystemInfo(juce::Component *windowComponent);
juce::var captureWindowState(juce::Component *windowComponent);
void applyWindowModeAndFocus(juce::DocumentWindow *window, const BenchmarkOptions &options);
juce::var buildBenchmarkConfigVar(const BenchmarkOptions &options, juce::Component *windowComponent);
bool writeBenchmarkOutput(const juce::File &outputFile, const juce::String &payloadJson);

// Simulates a real-time audio engine (32 tracks x 4 biquad filters, 128 samples @ 48 kHz)
// across 1 main audio thread and 3 parallel DSP workers without heap allocations inside the loop.
class AudioLoadSimulator final
{
  public:
    static constexpr int kTracks = 32;
    static constexpr int kFiltersPerTrack = 4;
    static constexpr int kDspPasses = 10;
    static constexpr int kWorkerThreads = 4;
    static constexpr int kBlockSize = 128;
    static constexpr double kSampleRate = 48000.0;
    static constexpr double kBudgetMs = (static_cast<double>(kBlockSize) / kSampleRate) * 1000.0;

    AudioLoadSimulator();
    ~AudioLoadSimulator();

    bool startSimulation();
    juce::var stopAndCollectStats();

  private:
    struct BiquadState
    {
        float z1 = 0.0f;
        float z2 = 0.0f;
        float b0 = 0.00208057f;
        float b1 = 0.00416113f;
        float b2 = 0.00208057f;
        float a1 = -1.86689228f;
        float a2 = 0.87521455f;
    };

    class WorkerThread final : public juce::Thread
    {
      public:
        WorkerThread(int workerIndex, std::atomic<bool> &activeFlag);
        void resetStats();
        void run() override;

        int64_t blocksProcessed = 0;
        int64_t overruns = 0;
        double totalWorkMs = 0.0;
        double maxWorkMs = 0.0;
        std::vector<double> blockWorkMsSamples;

      private:
        float processBlock();

        int index = 0;
        std::atomic<bool> &active;
        std::vector<float> phases;
        std::vector<float> phaseSteps;
        std::vector<BiquadState> filters;
        std::vector<float> masterLeft;
        std::vector<float> masterRight;
        volatile float sink = 0.0f;
    };

    std::atomic<bool> active{false};
    int64_t startTicks = 0;
    std::vector<std::unique_ptr<WorkerThread>> workers;
};

} // namespace deejai
