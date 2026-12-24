#include "SongFiles.h"

#include <algorithm>
#include <exception>
#include <filesystem>
#include <set>
#include <utility>
#if JUCE_WINDOWS
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

namespace deejai
{
namespace
{
#if JUCE_WINDOWS
constexpr bool receivesDrags = true;
#else
constexpr bool receivesDrags = false; // Never tried there. The pickers still work.
#endif

bool nameBefore(const juce::String &a, const juce::String &b)
{
    const auto order = a.compareNatural(b);
    return (order != 0 ? order : a.compare(b)) < 0;
}

// Folder by folder, so "Disco/1" comes before "Disco 2/1" as it does inside a folder.
bool pathBefore(const juce::File &a, const juce::File &b)
{
    const auto parts = [](const juce::File &file) {
        return juce::StringArray::fromTokens(file.getFullPathName(), juce::File::getSeparatorString(), {});
    };
    const auto first = parts(a), second = parts(b);
    return std::lexicographical_compare(first.begin(), first.end(), second.begin(), second.end(), nameBefore);
}

// Windows marks folders with a custom icon as system ones too, so this only asks about files.
bool isSystemFile(const juce::File &file)
{
#if JUCE_WINDOWS
    const auto attributes = GetFileAttributesW(file.getFullPathName().toWideCharPointer());
    return attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_SYSTEM) != 0;
#else
    juce::ignoreUnused(file);
    return false;
#endif
}

// Without going through UTF-8 on Windows, which accepts names that are not text.
std::filesystem::path nativePath(const juce::File &file)
{
#if JUCE_WINDOWS
    return file.getFullPathName().toWideCharPointer();
#else
    return file.getFullPathName().toRawUTF8();
#endif
}

class Search
{
  public:
    Search(std::size_t most, const std::function<bool()> &ended) : limit(most), stopped(ended)
    {
    }

    void add(const juce::File &file)
    {
        if (found.paths.size() < limit)
            found.paths.push_back(file.getFullPathName().toStdString());
        else
            found.more = true;
    }

    // In natural order, so the songs left out by the limit are the last ones.
    void addFolder(const juce::File &folder)
    {
        if (!isNew(folder))
            return;
        std::vector<std::pair<juce::File, bool>> entries;
        // A folder that cannot be read has no entries.
        for (const auto &entry : juce::RangedDirectoryIterator(folder, false, "*", juce::File::findFilesAndDirectories))
        {
            if (stopped())
                return;
            const auto file = entry.getFile();
            // macOS leaves "._song.mp3" files behind, which only it hides.
            if (!entry.isHidden() && !file.getFileName().startsWithChar('.') &&
                (entry.isDirectory() || (songs.isFileSuitable(file) && !isSystemFile(file))))
                entries.emplace_back(file, entry.isDirectory());
        }
        std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
            return nameBefore(a.first.getFileName(), b.first.getFileName());
        });
        for (const auto &[file, isFolder] : entries)
        {
            if (done())
                return;
            isFolder ? addFolder(file) : add(file);
        }
    }

    bool done() const
    {
        return found.more || stopped();
    }

    FoundSongs found;

  private:
    // Links can lead back to a folder already seen, so what counts is where they lead.
    bool isNew(const juce::File &folder)
    {
        const auto path = nativePath(folder);
        std::error_code error;
        const auto real = std::filesystem::canonical(path, error);
        if (!error)
            return seen.insert(real).second;
        // Some virtual drives cannot tell. Without links there is no way back.
        return !folder.isSymbolicLink() && seen.insert(path).second;
    }

    const std::size_t limit;
    const std::function<bool()> &stopped;
    const juce::WildcardFileFilter songs{songFormats, {}, {}};
    std::set<std::filesystem::path> seen;
};
} // namespace

FoundSongs findSongs(std::vector<juce::File> chosen, std::size_t limit, const std::function<bool()> &stopped)
{
    // The system starts with the item clicked last, which would look like a mistake in the queue.
    std::sort(chosen.begin(), chosen.end(), pathBefore);
    Search search(limit, stopped);
    for (const auto &file : chosen)
    {
        if (search.done())
            break;
        file.isDirectory() ? search.addFolder(file) : search.add(file);
    }
    return std::move(search.found);
}

// Windows gives the paths to the window under the pointer, and the page would keep them to itself.
class SongFiles::Cover final : public juce::Component, public juce::FileDragAndDropTarget
{
  public:
    Cover(SongFiles &songFiles, juce::Component &page) : owner(songFiles)
    {
        setMouseClickGrabsKeyboardFocus(false);
        addToDesktop(juce::ComponentPeer::windowIsTemporary | juce::ComponentPeer::windowIgnoresKeyPresses);
        setBounds(page.getScreenBounds()); // After becoming a window, which rounds the position once more.
        setVisible(true);
        stayBehindOtherPrograms(page);
    }

    bool entered = false;
    // Counted in turns of the timer, so a busy message thread does not end the drag.
    int quietMs = 0;

  private:
    // A new window opens above all others. It would take the files that the person drops back on a program in front of
    // the app. Associating it with the page does not help, because Windows then brings the whole app to the front.
    void stayBehindOtherPrograms(juce::Component &page)
    {
#if JUCE_WINDOWS
        const auto self = static_cast<HWND>(getWindowHandle()), app = static_cast<HWND>(page.getWindowHandle());
        const auto order = [self](HWND after) {
            SetWindowPos(self, after, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        };
        const auto justAbove = [app] { return GetWindow(app, GW_HWNDPREV); };
        // Another program may change the order between asking and moving, so this checks the result.
        for (int attempt = 0; attempt < 10 && justAbove() != self; ++attempt)
            order(justAbove());
        // Below the page this window would receive nothing. In front of everything is better.
        if (justAbove() != self)
            order(HWND_TOP);
#else
        juce::ignoreUnused(page);
#endif
    }

    void paint(juce::Graphics &g) override
    {
        // Windows looks through a window that is fully transparent.
        g.fillAll(juce::Colours::black.withAlpha(0.01f));
    }

    bool isInterestedInFileDrag(const juce::StringArray &) override
    {
        return true;
    }

    void fileDragEnter(const juce::StringArray &, int, int) override
    {
        entered = true;
        quietMs = 0;
    }

    void fileDragMove(const juce::StringArray &, int, int) override
    {
        quietMs = 0;
    }

    void fileDragExit(const juce::StringArray &) override
    {
        owner.endDrag({});
    }

    void filesDropped(const juce::StringArray &paths, int, int) override
    {
        std::vector<juce::File> files;
        for (const auto &path : paths)
            files.emplace_back(path);
        owner.endDrag(std::move(files));
    }

    SongFiles &owner;
};

SongFiles::SongFiles(juce::Component &target) : SongFiles(target, System{})
{
}

SongFiles::SongFiles(juce::Component &target, System replaced) : page(&target), system(std::move(replaced))
{
    if (!system.openPicker)
        system.openPicker = [this](const Picker &picker, auto done) { openSystemPicker(picker, std::move(done)); };
    if (!system.mouseIsDown)
        system.mouseIsDown = [] { return juce::ModifierKeys::getCurrentModifiersRealtime().isAnyMouseButtonDown(); };
}

SongFiles::~SongFiles()
{
    closing = true;
    // The pool would kill a thread that takes long, and the search still uses this object.
    searches.removeAllJobs(true, -1);
}

void SongFiles::chooseFiles(std::size_t limit, Answer answer)
{
    using Flags = juce::FileBrowserComponent;
    choose({juce::String::fromUTF8("Escolha as músicas"), songFormats,
            Flags::openMode | Flags::canSelectFiles | Flags::canSelectMultipleItems},
           limit, std::move(answer));
}

void SongFiles::chooseFolder(std::size_t limit, Answer answer)
{
    using Flags = juce::FileBrowserComponent;
    choose({juce::String::fromUTF8("Escolha uma pasta com músicas"), {}, Flags::openMode | Flags::canSelectDirectories},
           limit, std::move(answer));
}

void SongFiles::choose(const Picker &picker, std::size_t limit, Answer answer)
{
    if (std::exchange(pickerOpen, true))
        return reply(std::move(answer), std::nullopt);
    system.openPicker(picker, [this, guard = std::weak_ptr(alive), limit, answer](std::vector<juce::File> chosen) {
        if (guard.expired())
            return;
        pickerOpen = false;
        search(std::move(chosen), limit, answer);
    });
}

void SongFiles::openSystemPicker(const Picker &picker, std::function<void(std::vector<juce::File>)> done)
{
    chooser = std::make_unique<juce::FileChooser>(
        picker.title, juce::File::getSpecialLocation(juce::File::userMusicDirectory), picker.formats, true, false,
        page != nullptr ? page->getTopLevelComponent() : nullptr);
    chooser->launchAsync(picker.flags, [done = std::move(done)](const juce::FileChooser &closed) {
        const auto chosen = closed.getResults();
        done({chosen.begin(), chosen.end()});
    });
}

void SongFiles::search(std::vector<juce::File> chosen, std::size_t limit, Answer answer)
{
    if (chosen.empty())
        return reply(std::move(answer), std::nullopt);
    searches.addJob([this, chosen = std::move(chosen), limit, answer = std::move(answer)] {
        FoundSongs found;
        try
        {
            found = system.search(chosen, limit, [this] { return closing.load(); });
        }
        catch (const std::exception &)
        {
            // The pool would swallow it, and the page would wait forever.
        }
        reply(answer, std::move(found));
    });
}

void SongFiles::reply(Answer answer, std::optional<FoundSongs> found) const
{
    juce::MessageManager::callAsync(
        [guard = std::weak_ptr(alive), answer = std::move(answer), found = std::move(found)] {
            if (!guard.expired())
                answer(found);
        });
}

void SongFiles::dragEntered(std::size_t limit, Answer answer)
{
    if (!receivesDrags || dragAnswer || page == nullptr || !page->isShowing())
        return reply(std::move(answer), std::nullopt);
    dragLimit = limit;
    dragAnswer = std::move(answer);
    coveredArea = page->getScreenBounds();
    cover = std::make_unique<Cover>(*this, *page);
    startTimer(50);
}

void SongFiles::endDrag(std::vector<juce::File> dropped)
{
    if (!dragAnswer)
        return;
    // The page gets the next click. The window is only destroyed later, because JUCE may be in the middle of calling
    // it.
    cover->setVisible(false);
    search(std::move(dropped), dragLimit, std::exchange(dragAnswer, nullptr));
}

// Whatever Windows says or forgets to say about the drag, the window over the page never outlives it for long.
void SongFiles::timerCallback()
{
    if (dragAnswer)
    {
        cover->quietMs += getTimerInterval();
        const bool inPlace = page != nullptr && page->isShowing() && page->getScreenBounds() == coveredArea;
        // Someone holding the files still over the page is not giving up.
        const bool held = cover->entered && system.mouseIsDown();
        if (!inPlace || (cover->quietMs > system.patienceMs && !held))
            endDrag({});
        return;
    }
    stopTimer();
    cover.reset();
}
} // namespace deejai
