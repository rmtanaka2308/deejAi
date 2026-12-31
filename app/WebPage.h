#pragma once

#include <functional>
#include <juce_gui_extra/juce_gui_extra.h>
#include <optional>

// How a program of the project shows its embedded page. The test programs use it too, so they open the page the way
// the app does.
namespace deejai
{
using Browser = juce::WebBrowserComponent;

// Finds a file of the embedded page. Each program embeds its own page and passes BinaryData::getNamedResource.
using PageFiles = const char *(*)(const char *name, int &size);

// Resolves `/cover/<id>` requests from the embedded page into cover art bytes and MIME type.
using CoverLookup = std::function<std::optional<Browser::Resource>(const juce::String &id)>;

// Handles `/audio/*` requests from the embedded page.
using AudioRoute = std::function<std::optional<Browser::Resource>(const juce::String &path)>;

Browser::Options pageOptions(PageFiles files, CoverLookup cover = {}, AudioRoute audio = {});

// Keeps the WebView2 profile in the folder. Returns false when WebView2 is not installed.
// Other systems have neither, so there it always returns true.
bool useProfile(Browser::Options &options, const juce::File &folder);
juce::String missingWebViewMessage();

// Only the official help pages of the setup guide may open in the system browser from a link in the page.
bool isAllowedHelpUrl(const juce::String &url);
} // namespace deejai
