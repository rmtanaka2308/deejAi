#pragma once

#include <atomic>
#include <cstddef>
#include <functional>
#include <juce_gui_basics/juce_gui_basics.h>
#include <memory>
#include <optional>
#include <string>
#include <vector>

// How songs get into the app: chosen one by one, a whole folder, or dropped on the page.
namespace deejai
{
// Common audio and video formats, for the pickers and the search in folders. The import accepts whatever FFmpeg opens.
inline constexpr auto songFormats =
    "*.mp3;*.wav;*.flac;*.ogg;*.opus;*.m4a;*.aac;*.aif;*.aiff;*.wma;*.mp4;*.m4v;*.mov;*.mkv;*.webm;*.avi";

struct FoundSongs
{
    // Absolute and in UTF-8, in natural order: "2" before "10". With `more` false, empty means there was no song.
    std::vector<std::string> paths;
    // Songs were left out, because they did not fit in the limit.
    bool more = false;
};

// Replaces each folder with the songs in it and in its subfolders. Keeps every other path, whatever it is, because the
// person chose it. Reads the disk, so never call it on the message thread. Returns early, with an incomplete list, once
// `stopped` returns true.
FoundSongs findSongs(std::vector<juce::File> chosen, std::size_t limit, const std::function<bool()> &stopped);

// Lives on the message thread. Each request gets exactly one answer, on that thread and never from inside the request.
// The exception is destroying this object: it stops the search and drops the answers still due, because whoever
// waits for them may be closing too.
class SongFiles final : private juce::Timer
{
  public:
    // Nothing when the person gave up, so there is nothing to say to them. Searches answer in the order of the
    // requests.
    using Answer = std::function<void(std::optional<FoundSongs>)>;

    struct Picker
    {
        juce::String title, formats;
        int flags = 0; // juce::FileBrowserComponent::FileChooserFlags
    };

    // What tests replace, because they may not open a dialog or use the mouse of whoever is at the computer.
    struct System
    {
        // Calls back with what the person chose, or with nothing. Empty means the system's own dialog.
        std::function<void(const Picker &, std::function<void(std::vector<juce::File>)>)> openPicker;
        std::function<FoundSongs(std::vector<juce::File>, std::size_t, const std::function<bool()> &)> search =
            findSongs;
        // Files are only dragged with a button down, whichever it is. Empty means the real mouse.
        std::function<bool()> mouseIsDown;
        // How long the window over the page waits for a sign of the drag before it goes away.
        int patienceMs = 1000;
    };

    // The page is what the files are dropped on. It may be destroyed first.
    explicit SongFiles(juce::Component &page);
    SongFiles(juce::Component &page, System system);
    ~SongFiles() override;

    // Only one picker opens at a time. Asking for another meanwhile answers with nothing.
    void chooseFiles(std::size_t limit, Answer answer);
    void chooseFolder(std::size_t limit, Answer answer);

    // Call when files dragged from outside enter the page, which cannot see their paths. A nearly transparent window
    // covers the page to receive them. It leaves, and the answer comes, however the drag ends. Calling again while the
    // window is up answers with nothing. Outside Windows it always answers with nothing.
    void dragEntered(std::size_t limit, Answer answer);

  private:
    class Cover;

    void choose(const Picker &picker, std::size_t limit, Answer answer);
    void openSystemPicker(const Picker &picker, std::function<void(std::vector<juce::File>)> done);
    void search(std::vector<juce::File> chosen, std::size_t limit, Answer answer);
    void reply(Answer answer, std::optional<FoundSongs> found) const;
    void endDrag(std::vector<juce::File> dropped);
    void timerCallback() override;

    const juce::Component::SafePointer<juce::Component> page;
    System system;

    // Dies with this object. Whatever arrives later checks it before touching anything.
    const std::shared_ptr<bool> alive = std::make_shared<bool>(true);
    std::unique_ptr<juce::FileChooser> chooser;
    bool pickerOpen = false;

    std::unique_ptr<Cover> cover;
    juce::Rectangle<int> coveredArea;
    std::size_t dragLimit = 0;
    // Empty when no drag waits for an answer.
    Answer dragAnswer;

    std::atomic<bool> closing{false};
    // One thread, so the songs reach the queue in the order the person brought them.
    juce::ThreadPool searches{juce::ThreadPoolOptions{}.withThreadName("Song search").withNumberOfThreads(1)};

    JUCE_DECLARE_NON_COPYABLE_WITH_LEAK_DETECTOR(SongFiles)
};
} // namespace deejai
