#pragma once
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace deejai
{
// The project as something that the person keeps: its name, and saving it. Message thread only.
class ProjectControl
{
  public:
    // A question about a project to open (#241) or an unsaved mix to recover (#236).
    struct Offer
    {
        enum class Kind
        {
            Version,
            Recovery,
        };
        // Another one for each question, so a late answer never decides about the next project or mix.
        std::string id;
        Kind kind = Kind::Version;
        // For Version: the name of the folder of that project. The open one is still in State::name.
        std::string name;
        // For Recovery: how many songs are in the recoverable mix.
        std::size_t songCount = 0;
        // When each version was written, in ISO 8601 and UTC, down to the second: 2026-12-26T00:40:00Z.
        std::string copiedAt, savedAt;
        bool operator==(const Offer &) const = default;
    };
    struct State
    {
        // The name of the folder that the person chose. Absent while the project was never saved.
        std::optional<std::string> name;
        // Closing now would lose something. False in a project that was never saved and that has no song.
        bool unsaved = false;
        // The files are on their way to the disk.
        bool saving = false;
        // The project is about to go away, and the person has to say what to do with what is not saved.
        bool asking = false;
        // Why the person is not protected by the automatic copies now, and what to do, in Portuguese and ready to show.
        // From the first copy that fails until the project is safe on the disk again. Absent while all goes well.
        std::optional<std::string> copyProblem = std::nullopt;
        // The songs whose file was not there, or could not be read, when the project opened: the title, or the name of
        // the file when there is no title. Empty when all were fine, and after dismissMissing().
        std::vector<std::string> missing{};
        // `missing` has every song of the project, so there is nothing to hear.
        bool allMissing = false;
        // openProject() waits for the person to choose a version. Never together with `asking`, which comes first.
        std::optional<Offer> offer = std::nullopt;
        bool operator==(const State &) const = default;
    };
    struct Saved
    {
        enum class Outcome
        {
            Done,
            // The person did not choose a place. Nothing changed.
            GaveUp,
            // Nothing changed, and `message` says why and what to do, in Portuguese and ready to show.
            Failed,
        };
        Outcome outcome = Outcome::Done;
        std::string message;
        bool operator==(const Saved &) const = default;
    };
    using Answer = std::function<void(const Saved &)>;
    // What the person answers while State::asking. The project only stays with Cancel, or when it was not saved.
    enum class Choice
    {
        Save,
        Discard,
        Cancel,
    };

    // What the person answers while State::offer is there.
    // Version offers take Copy, Saved, or Cancel; recovery offers take Recover, Delete, or Later.
    enum class Version
    {
        Copy,
        Saved,
        Cancel,
        Recover,
        Delete,
        Later,
    };

    virtual ~ProjectControl() = default;
    virtual State state() const = 0;
    // Both answer exactly once. The project goes on playing and changing meanwhile, and what changes counts as unsaved.
    // The first save of a project asks for a name and a place, as saveAs() always does.
    virtual void save(Answer done) = 0;
    virtual void saveAs(Answer done) = 0;
    // Also answers exactly once, with how the save ended. Cancel is the same as giving up, and so is an answer to a
    // question that is no longer there.
    virtual void answerQuestion(Choice choice, Answer done) = 0;
    // Another project takes the place of this one: an empty one, or a saved one that the person chooses. What is not
    // saved is asked about first (State::asking), and only once the other project was read and is fine. Until then
    // nothing of this one stops. Both answer exactly once. After Done the new project is there, stopped at its start.
    // After GaveUp, which is also how staying ends, and after Failed, this one goes on as if nobody had asked.
    virtual void newProject(Answer done) = 0;
    virtual void openProject(Answer done) = 0;
    // Answers State::offer. For Version, openProject() tells how it ended and no file is deleted. For Recovery, `done`
    // (when provided) tells how it ended. False when the offer with this id is no longer there or the answer does not
    // match its kind, and then nothing changed.
    virtual bool answerOffer(const std::string &id, Version version, Answer done = {}) = 0;
    // The person read about State::missing. Nothing in the project changes.
    virtual void dismissMissing() = 0;
};
} // namespace deejai
