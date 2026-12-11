#pragma once
// The launcher's own view of Steam (Spacewar, AppID 480): the public cod4-online lobbies and
// the lobbies friends are in, shown in the server tab. Joining and hosting happen in the game
// (the mod), so the launcher only reads. Results are posted to a window:
//   serverMsg: LPARAM = serverproto::Server* (key "steam:<owner>"), WPARAM = 0; the receiver deletes it
//   statusMsg: LPARAM = std::string*; the receiver deletes it
#include <windows.h>

#include <string>

namespace steamlobby {

// The mod gives the Steam host this virtual address (cod4online.ini join_ip), see src/mod/net.cpp.
inline constexpr char kJoinIp[] = "127.77.0.2";

// What a join needs from a cod4-online lobby.
struct LobbyInfo {
    unsigned long long owner = 0;
    unsigned short port = 0;
    bool password = false;
    std::string name;
};

// Command-line join (--join-lobby): loads steam_api.dll, asks Steam for the data of one lobby,
// waits at most timeoutMs and shuts Steam down again. Never while the worker (Start) runs.
// false with a reason in *why when Steam is not there or the lobby is gone or not ours.
bool Lookup(const std::wstring& dllPath, unsigned long long lobby, int timeoutMs, LobbyInfo* out, std::string* why);

// Loads steam_api.dll from dllPath and starts the Steam worker. Safe to call once.
void Start(const std::wstring& dllPath, HWND target, UINT serverMsg, UINT statusMsg);
// Asks for a fresh list of lobbies (public ones and friends').
void Refresh();
// Stops the worker and shuts Steam down (before the game starts, and at exit).
void Stop();
bool Ready();

}  // namespace steamlobby
