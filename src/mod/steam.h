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

// Sends one game packet to a Steam user over Steam Networking (relayed, unreliable).
void SendPacket(uint64_t steamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size);

// Ask for a fresh lobby list soon (called when the game refreshes its LAN browser).
void RefreshLobbies();

// A short status line for the overlay (empty when there is nothing to say).
std::wstring Notice();

}  // namespace steam
