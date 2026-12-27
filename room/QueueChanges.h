#pragma once

#include "ChatControl.h"
#include "Commands.h"
#include "ProjectModel.h"
#include "QueueEdits.h"

#include <string>
#include <vector>

// What a request to the AI does to the queue of the Sala, in words for the person (RF-12). Pure functions. The texts
// have the names of the songs and their places, and never an id or where a file is.
namespace deejai::room
{
// The title that the file says, or else its name without the extension, as on the screen. `media` is null for a song
// that was not read.
std::string shownName(const MediaItem *media, const std::string &fileName);

// One line for each song that `commands` moved, took out or added, in the order in which they first touched it. Nothing
// for a song that ended where it was, that was drawn or that only gave way to another. Shuffle has one line of its own.
// `before` and `after` are the project without and with the commands. `playing` has what plays in `before`: a choice
// equal to it only is kept, and its line says so. The places are the ones of the screen: the first is the next song to
// play.
std::vector<chat::Change> queueChanges(const ProjectSnapshot &before, const ProjectSnapshot &after,
                                       const std::vector<Command> &commands, const Held &held,
                                       const PlannedTransitions &playing = {});

// When the person hears the first difference, as "Você vai ouvir na próxima troca.". Empty when it sounds the same.
std::string whenHeard(const ProjectSnapshot &before, const ProjectSnapshot &after, const Held &held,
                      const PlannedTransitions &playing = {});
} // namespace deejai::room
