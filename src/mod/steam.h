#pragma once

#include <windows.h>

#include <cstddef>
#include <cstdint>
#include <string>

namespace steam {

// Loads steam_api.dll (Spacewar, AppID 480) and starts the Steam worker thread.
// Without a running Steam client everything here is a no-op and the game plays as usual.
void Start();
void Stop();
bool Ready();
void SetWindow(HWND wnd);

// Settings from cod4online.ini written by the launcher's server tab:
//   lobby_type=public|friends|private|none   who may see the Steam lobby when hosting (default public)
//   join_lobby=<id> join_steam=<host steam id> join_ip=127.77.x.y
//       join that host's lobby at start; join_ip is the address the game was told to connect to.
// Call before Start() (and before the game's first packet).
void Configure(const std::string& ini);

// Sends one game packet to a Steam user over Steam Networking (relayed, unreliable).
void SendPacket(uint64_t steamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size);

// Ask for a fresh lobby list soon (called when the game refreshes its LAN browser).
void RefreshLobbies();

// A short status line for the overlay (empty when there is nothing to say).
std::wstring Notice();

}  // namespace steam
