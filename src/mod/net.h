#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace net {

// Hooks Winsock so that addresses in 127.77.0.0/16 are carried over Steam.
bool Install();

// True while the local player is in a match (hosting, or streaming traffic to a server).
bool InGame();

// Port of the game's UDP socket (0 until the game has bound it).
uint16_t GamePort();

// Virtual IPv4 address (host byte order) for a Steam user, assigned on first use.
uint32_t VirtualIpFor(uint64_t steamId);
std::string VirtualAddress(uint64_t steamId, uint16_t port);
// Fixes the virtual address of a Steam user before the game uses it (joining from the launcher).
void Pin(uint32_t ipHostOrder, uint64_t steamId);

// A packet that arrived over Steam: queue it for the game's socket.
void Deliver(uint64_t fromSteamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size);

// Hosts that LAN-browser queries are forwarded to (lobby owners with their game port).
struct Host {
    uint64_t steamId;
    uint16_t port;
};
void SetSteamHosts(const std::vector<Host>& hosts);

// Ask the local game whether it is hosting; returns the parsed infoResponse key/values.
bool QueryLocalServer(std::vector<std::pair<std::string, std::string>>* info);

}  // namespace net
