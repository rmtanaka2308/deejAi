#pragma once
#include <functional>
#include <optional>
#include <string>

namespace deejai
{
// The project as something that the person keeps: its name, and saving it. Message thread only.
class ProjectControl
{
  public:
    struct State
    {
        // The name of the folder that the person chose. Absent while the project was never saved.
        std::optional<std::string> name;
        // Closing now would lose something. False in a project that was never saved and where nobody did anything yet.
        bool unsaved = false;
        // The files are on their way to the disk.
        bool saving = false;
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

    virtual ~ProjectControl() = default;
    virtual State state() const = 0;
    // Both answer exactly once. The project goes on playing and changing meanwhile, and what changes counts as unsaved.
    // The first save of a project asks for a name and a place, as saveAs() always does.
    virtual void save(Answer done) = 0;
    virtual void saveAs(Answer done) = 0;
};
} // namespace deejai
