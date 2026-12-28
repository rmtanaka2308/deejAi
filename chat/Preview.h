#pragma once

#include "ChatControl.h"
#include "Commands.h"
#include "DraftSession.h"
#include "ProjectModel.h"
#include "QueueEdits.h"
#include "Transport.h"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

// What the chat says about a request before it enters the project (RF-12, ADR 0012). Pure functions, which work on
// copies: unlike Room::assemble(), nothing here is remembered by the Sala.
namespace deejai::chat
{
struct Preview
{
    std::vector<Change> changes{};
    std::string heard{};
    bool operator==(const Preview &) const = default;
};

// What these commands would do to `project`, where `playing` plays now. Nothing when they do not fit in it.
std::optional<Preview> previewOf(const ProjectSnapshot &project, const std::vector<Command> &commands,
                                 const room::Held &held, const room::PlannedTransitions &playing);

// The songs with these places in the queue, by the names on the screen.
std::vector<StartedSong> startedSongs(const ProjectSnapshot &project, const std::vector<Id> &songs);

// Why a request without started songs did not enter. `projects` are where to look for the names, the best one first.
std::string conflictText(const std::vector<DraftConflict> &conflicts,
                         const std::vector<const ProjectSnapshot *> &projects);

// The text that the agent gets. What is mentioned goes with its id, because two songs can have the same name.
std::string promptOf(const std::vector<Piece> &request);
// Goes before the next text for the agent, which only knows what it did, so that it does not count on these changes.
// They are of requests that did not enter the project or left it. Empty without any.
std::string noteAbout(const std::vector<const Turn *> &gone);

// How long the person has to answer a proposal that appears now, by how far the next change of songs is.
std::chrono::milliseconds timeToAnswer(const ProjectSnapshot &project, const Transport::Status &playback);
} // namespace deejai::chat
