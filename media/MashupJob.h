#pragma once

#include "JobManager.h"
#include "Mashup.h"
#include "ProjectFolder.h"

#include <filesystem>
#include <functional>
#include <string>

namespace deejai::media
{
// Of an error that the person can do nothing about.
inline constexpr auto kMashupFailed = "Algo deu errado ao montar o mashup. Tente de novo.";

// The job that makes a mashup and brings it into the project like any imported song (ADR 0016): an ImportMediaCommand
// with its ImportResult. `mashup` comes without an output and without callbacks, because the sound is first made in a
// folder of the project cache. The job deletes it on every way out. `recipe` goes to the project with the media, with
// the volumes that the sound ended up with.
//
// An error with InvalidTarget says that these two songs would always end the same way. The messages are for the person,
// but not the one of an InternalError, which may come from inside the app.
JobManager::Preparation prepareMashupJob(MashupOptions mashup, MashupRecipe recipe,
                                         std::function<MashupResult(const MashupOptions &)> render,
                                         const CommandBus &bus, const std::filesystem::path &projectDirectory);

// Nobody sings in the parts of this song that would do.
JobError nobodySings(const std::string &songTitle);

// Deletes the file of a mashup that was made and that the project does not get.
void discardMashup(const ImportMediaCommand &made, const ProjectFolder &files);
// Where these jobs work, and whoever else needs to put something of a mashup on the disk for a moment.
std::filesystem::path mashupFolder(const std::filesystem::path &projectDirectory);
// Deletes what these jobs left when the app died. For when the project opens, before any of them starts.
void removeUnfinishedMashups(const std::filesystem::path &projectDirectory);
} // namespace deejai::media
