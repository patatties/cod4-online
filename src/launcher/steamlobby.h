#pragma once
// The launcher's own view of Steam (Spacewar, AppID 480): the public cod4-online lobbies and
// the lobbies friends are in, shown in the server tab. Joining and hosting happen in the game
// (the mod), so the launcher only reads. Results are posted to a window:
//   serverMsg: LPARAM = serverproto::Server* (key "steam:<owner>"), WPARAM = 0; the receiver deletes it
//   statusMsg: LPARAM = std::string*; the receiver deletes it
#include <windows.h>

#include <string>

namespace steamlobby {

// Loads steam_api.dll from dllPath and starts the Steam worker. Safe to call once.
void Start(const std::wstring& dllPath, HWND target, UINT serverMsg, UINT statusMsg);
// Asks for a fresh list of lobbies (public ones and friends').
void Refresh();
// Stops the worker and shuts Steam down (before the game starts, and at exit).
void Stop();
bool Ready();

}  // namespace steamlobby
