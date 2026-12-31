#pragma once

#include "AgentLink.h"
#include "ChatHost.h"
#include "CommandBridge.h"
#include "PlaybackSession.h"
#include "Preferences.h"
#include "ProjectAnalyses.h"
#include "ProjectSaver.h"
#include "ProjectSession.h"
#include "ProjectStems.h"
#include "ProjectStretches.h"
#include "Room.h"
#include "SessionFolder.h"
#include "SongFiles.h"
#include "StemModel.h"
#include "StemSeparator.h"
#include "WebPage.h"
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace deejai
{
class AppBrowser final : public Browser
{
  public:
    AppBrowser(const Browser::Options &options, ProjectSession &project, BridgeServices &offered);

    // While the browser is hidden, these wait and go out when it shows again.
    void publish(const juce::String &text);
    void publishJob(const std::string &id, const juce::String &text);
    void publishRoom();
    // Lost while the browser is hidden, because the page reads the state when it shows again, and it tells this too.
    void publishRoomReading();

    // JUCE restarts its promise ids on every page, so an answer must not outlive its page.
    int pageLoads = 0;
    std::function<void(const juce::String &url)> onOpenLyricsWindow;

  private:
    void visibilityChanged() override;
    bool pageAboutToLoad(const juce::String &url) override;
    // A link that asks for a window of its own.
    void newWindowAttemptingToLoad(const juce::String &url) override;

    ProjectSession &session;
    BridgeServices &services;
    juce::String pendingChange;
    std::vector<std::pair<std::string, juce::String>> pendingJobs;
    bool roomPending = false;
};

// The whole program, except for the page it embeds.
class App : public juce::JUCEApplication, private juce::AsyncUpdater
{
  public:
    explicit App(PageFiles files) : pageFiles(files)
    {
    }
    const juce::String getApplicationName() override;
    const juce::String getApplicationVersion() override;
    void initialise(const juce::String &arguments) override;
    void shutdown() override;

  protected:
    static constexpr auto readyMessage = "Motor conectado.";
    // Installed beside the program, wherever that is.
    static std::filesystem::path beatModelPath();
    AppBrowser *browser() const;

    // The self-test (tests/SelfTest.cpp) runs this same class and changes only what is virtual here.
    virtual Browser::Options browserOptions();
    virtual juce::File profileFolder() const;
    // What the person chose for the app itself, such as the volume.
    virtual juce::File preferencesFile() const;
    virtual void reportMissingWebView();
    // Who the chat with the AI talks to. Without one, the page shows no chat.
    virtual std::unique_ptr<agent::AgentLink> createAgentLink();
    // What splits the songs of every project in voice and instruments (RF-21), asked for once. Without one,
    // `separate_stems` is refused.
    virtual std::shared_ptr<media::StemSeparator> createStemSeparator();
    // Where the model of the separator goes. Of this computer, and never installed with the app (ADR 0015).
    virtual std::filesystem::path stemModelFolder() const;
    // Answers one request of the page. The answer may arrive later, while the file picker is open.
    virtual void answer(const std::string &request, std::function<void(const juce::String &)> done);
    virtual void publishChange(AppBrowser &target, std::uint64_t revision, const juce::String &text);
    virtual void publishJob(AppBrowser &target, const std::string &id, const juce::String &text);
    virtual void publishRoom(AppBrowser &target);
    // Where the songs are while the project was never saved.
    virtual std::filesystem::path projectDirectory() const;
    // Legacy Roaming folder on Windows, scanned for recovery and safe cleanup until empty (#236).
    virtual std::filesystem::path legacyProjectsRoot() const;
    virtual void chooseSongs(BridgeServices::SongSource source,
                             std::function<void(std::optional<std::vector<std::string>>)> done);
    // Asks for the name and the place of the project. Answers with the new folder, or nullopt when the person gives up.
    virtual void chooseProjectFolder(const std::string &suggestedName,
                                     std::function<void(std::optional<std::filesystem::path>)> done);
    // Asks for the folder of a saved project. Nullopt when the person gives up.
    virtual void chooseProjectToOpen(std::function<void(std::optional<std::filesystem::path>)> done);
    virtual JobManager::Preparation prepareSelfTestJob(const SelfTestJob &job);
    // The question of the page before closing, in a window of the system, for when the page does not show it.
    virtual void askOutsideThePage(std::function<void(ProjectControl::Choice)> done);
    // Still finding out if the page shows the question.
    bool lookingForQuestion() const
    {
        return questionLooks > 0;
    }

    // Of the open project, until shutdown().
    CommandBus &bus() const;

  private:
    static std::unique_ptr<ProjectSession> createSession();
    void chooseMediaFile(std::function<void(std::optional<std::string>)> done);
    void chooseFolder(const char *title, const juce::File &start, const char *filter, int flags,
                      std::function<void(std::optional<std::filesystem::path>)> done);
    // Where the open project was saved, or the music of the person.
    juce::File projectsFolder() const;
    // Everything that uses the open project. The jobs, the window and the page stay from one project to the next.
    void startProject();
    void stopProject();
    void replaceProject(std::function<void()> change, std::function<void()> then);
    void startPlayback();
    void startStretches();
    void startStems();
    void startStemModel();
    void startJobManager();
    void startRoom();
    void startChat();
    void updateRoom();
    // The X of the window, Alt+F4 and the taskbar. When Windows shuts down, JUCE calls systemRequestedQuit() instead,
    // which closes without asking, because Windows does not wait for an answer.
    void closePressed();
    void lookForQuestion();
    void warn(const char *title, const juce::String &message, std::function<void(int)> closed);
    void openLyricsWindow(const juce::String &url);
    std::optional<Browser::Resource> handleAudioRoute(const juce::String &path);
    Browser::Resource audioStateResource() const;
    void projectChanged(const ChangeEvent &event);
    void jobChanged(const JobStatus &status);
    void handleAsyncUpdate() override;

    const PageFiles pageFiles;
    juce::ScopedMessageBox messageBox, questionBox;
    ObserverToken observer = 0;
    // Dies with the open project, and with it the news about it that did not reach the page yet.
    std::shared_ptr<bool> projectAlive;
    // Outlives everything that reads or writes in it.
    std::unique_ptr<storage::SessionFolder> sessionFolder;
    // The open project. When it goes, it waits for a save that is still running.
    std::unique_ptr<ProjectSession> session = createSession();
    std::unique_ptr<ProjectSaver> saver;
    // Of the app, because the model serves every project. Outlives the jobs that bring it.
    std::unique_ptr<media::StemModel> stemModel;
    std::unique_ptr<JobManager> jobs;
    // Goes away after the engine, which has their files open, and before the jobs. Missing without the engine.
    std::unique_ptr<media::ProjectStretches> stretches;
    // Of the app. ProjectStems and the separations that are stopping share it.
    std::shared_ptr<media::StemSeparator> separator;
    std::unique_ptr<media::ProjectStems> stems;
    std::unique_ptr<PlaybackSession> playback;
    // Of the app, so it stays from one project to the next.
    std::unique_ptr<Preferences> preferences;
    juce::TimedCallback preparationClock{[this] {
        const auto sample = playback->status().sample;
        analyses->update(sample);
        stretches->update(sample);
    }};
    std::unique_ptr<media::ProjectAnalyses> analyses;
    // Chooses the order of the queue (room::Ordering). Of the app, so changing projects does not wait for it. It does
    // not go through the jobs, which are of the person to follow, and an analysis there could hold it for long.
    std::unique_ptr<juce::ThreadPool> ordering;
    // Missing when the sound engine did not start.
    std::unique_ptr<deejai::room::Room> room;
    // The page has something new to show, in the Sala or in the project.
    bool roomChanged = false;
    // Only how much of the file being read is done.
    bool roomProgressed = false;
    juce::TimedCallback roomClock{[this] { updateRoom(); }};
    // The person has a question to answer, in the page or in `questionBox`.
    bool questionOpen = false;
    int questionLooks = 0;
    juce::TimedCallback questionClock{[this] { lookForQuestion(); }};
    // Destroyed before the bus, so a late picker answer is dropped.
    BridgeServices services;
    // Of the app, so what was said stays from one project to the next. It leaves each project before the Sala does.
    std::unique_ptr<ChatHost> chat;
    std::unique_ptr<juce::FileChooser> chooser, folderChooser;
    std::unique_ptr<juce::DocumentWindow> window;
    std::unique_ptr<juce::DocumentWindow> lyricsWindow;
    std::unique_ptr<SongFiles> songFiles;
};
} // namespace deejai
