#pragma once
// The plain-data side of the server browser: Quake 3-style packets of CoD4 1.7 (master list,
// infoResponse), server rows, and the favorites/recent files in My Games. No Windows code,
// so it is tested on its own (tools/serverproto-test.cpp).

#include <cstdint>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace serverproto {

// Where a row was seen. A server can be seen in several places.
enum Source : unsigned { kInternet = 1, kLan = 2, kSteam = 4, kCod4xMaster = 8 };

struct Server {
    std::string key;      // "1.2.3.4:28960" or "steam:<owner steam id>"
    std::string address;  // ip:port to connect to (empty for Steam lobbies)
    uint64_t lobby = 0, owner = 0;
    uint16_t steamPort = 0;  // the Steam host's game port (joining goes over the Steam relay)
    std::string friendName;  // set when the Steam host is a friend
    std::string name, map, gametype, mod;
    int clients = -1, maxClients = 0, ping = -1;
    bool password = false, hardcore = false, responded = false;
    unsigned sources = 0;
};

// "\xff\xff\xff\xffgetserversResponse\\<6 bytes>\\<6 bytes>...\\EOT\0\0\0" -> (ip host order, port).
// done is set when the packet carries the EOT marker (last packet of the list).
std::vector<std::pair<uint32_t, uint16_t>> ParseGetServers(const std::string& packet, bool* done);

// "\xff\xff\xff\xffinfoResponse\n\\key\\value..." -> key/value pairs. false if not an infoResponse.
bool ParseInfoResponse(const std::string& packet, std::map<std::string, std::string>* info);

// Fills a row from infoResponse key/values.
void ApplyInfo(const std::map<std::string, std::string>& info, Server* s);

// Removes ^0-^9 colour codes and control characters.
std::string StripColors(const std::string& text);

// Accepts "1.2.3.4", "1.2.3.4:28961", "host.name:28960", "connect 1.2.3.4:28960", "/connect ...".
// Port defaults to 28960. false when nothing usable is left.
bool ParseAddress(const std::string& text, std::string* host, uint16_t* port);

std::string FormatAddress(uint32_t ipHostOrder, uint16_t port);

// True for 10/8, 172.16/12, 192.168/16, 127/8 and 169.254/16 (no CD-key needed there).
bool IsPrivateAddress(const std::string& address);

// Stock maps and game types, with the names the game's menus use.
struct Choice {
    const char* id;
    const char* label;
};
const std::vector<Choice>& Maps();
const std::vector<Choice>& GameTypes();
std::string MapLabel(const std::string& id);       // falls back to the id
std::string GameTypeLabel(const std::string& id);  // falls back to the id

// Favorites and recent servers: one per line, "key<TAB>name<TAB>unix time".
struct Saved {
    std::string key, name;
    long long time = 0;
};
std::vector<Saved> ParseSaved(const std::string& text);
std::string FormatSaved(const std::vector<Saved>& list);
// Puts key at the front (updating its name and time) and keeps at most max entries.
void Touch(std::vector<Saved>* list, const Saved& entry, size_t max);
bool Contains(const std::vector<Saved>& list, const std::string& key);
void Remove(std::vector<Saved>* list, const std::string& key);

}  // namespace serverproto
