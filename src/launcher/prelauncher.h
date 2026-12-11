#pragma once

#include <functional>
#include <string>
#include <vector>

namespace prelauncher {

struct Callbacks {
    // Runs on a worker thread. false = a new launcher was started, close this one.
    std::function<bool(std::string* status)> updates;
    // Starts the game. 0 = started (the pre-launcher closes).
    std::function<int()> play;
    // Starts the game with extra arguments and extra cod4online.ini lines (server tab). 0 = started.
    std::function<int(const std::vector<std::wstring>& args, const std::string& ini)> playWith;
    // A steam_api.dll the launcher may load for the server tab (empty when there is none).
    std::function<std::wstring()> steamDll;
};

// The small window before the game: play, CD-key, update status, logs, and the SERVERS tab.
int Run(const Callbacks& cb, const char* launcherVersion);

// The user ticked "skip this window" (stored in My Games\launcher.ini).
bool SkipRequested();

// Borderless window instead of exclusive fullscreen (default on; My Games\launcher.ini).
bool BorderlessEnabled();

// Load the CoD4x client so CoD4x servers can be joined (default on).
bool Cod4xEnabled();

}  // namespace prelauncher
