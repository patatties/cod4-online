#pragma once
// The "SERVERS" tab of the pre-launcher: one list for internet servers (master servers),
// LAN, Steam games (public lobbies and friends'), favorites and recent servers. Join and host
// from here; the game then starts straight into the match.
//
// Saved in My Games: favorites.txt, recent-servers.txt and servers.ini (last view, host settings).
#include <windows.h>

#include <functional>
#include <string>
#include <vector>

namespace serverstab {

struct Theme {
    int dpi = 96;
    HFONT text = nullptr, button = nullptr, smallFont = nullptr;  // not "small": a macro in rpcndr.h (MSVC)
    HBRUSH bg = nullptr, edit = nullptr;
};

struct Hooks {
    // True once the update check is done (the game may start).
    std::function<bool()> ready;
    // Starts the game with extra arguments and extra lines for cod4online.ini; true when started.
    std::function<bool(const std::vector<std::wstring>& args, const std::string& ini)> launch;
    // Path of a steam_api.dll the launcher may load (empty when there is none).
    std::function<std::wstring()> steamDll;
};

// Creates the tab as a child window of parent at x, y (in pixels), hidden.
HWND Create(HWND parent, const Theme& theme, const Hooks& hooks, int x, int y, int w, int h);
// Size of the tab in 96-dpi units, for the window around it.
SIZE PreferredSize();
// The window around the tab changed size (pixels).
void Resize(int w, int h);
// Size of the window on the SERVERS tab (96-dpi client size) from servers.ini; false when none was saved.
bool SavedWindow(int* w, int* h, bool* maximized);
void SaveWindow(int w, int h, bool maximized);
// The update check is done: start Steam and the first refresh.
void OnReady();
// The tab was shown (refreshes a view that was never loaded).
void OnShown();
// Stops background work (Steam) before the game starts or the launcher exits.
void Shutdown();

}  // namespace serverstab
