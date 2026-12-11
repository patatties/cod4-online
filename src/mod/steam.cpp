// Steam integration through the flat Steamworks API (steam_api.dll, AppID 480 "Spacewar").
//
//  * Hosting: when the local game runs a server, a public lobby tagged game=cod4online is
//    created and kept up to date (host name, map, players). Friends see "Join game".
//  * Finding: lobbies are listed and their hosts are fed to the LAN browser (net.cpp), so
//    Steam games appear under "Local" in the normal server browser.
//  * Transport: ISteamNetworkingMessages (Valve relay, no port forwarding).
//
// Everything is resolved at run time; when Steam or a function is missing the mod logs it
// and the game keeps working without Steam.
#include "steam.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <vector>

#include "../common/util.h"
#include "net.h"
#include "version.h"

namespace steam {
namespace {

using u64 = unsigned long long;
using HSteamPipe = int;

#pragma pack(push, 8)
struct CallbackMsg {
    int user;
    int callback;
    unsigned char* param;
    int paramSize;
};
struct NetIdentity {
    int type;  // 16 = SteamID
    int size;
    union {
        u64 steamId64;
        char raw[128];
    };
};
#pragma pack(pop)

// Flat API (all __cdecl).
#define STEAM_FN(ret, name, ...) using name##_t = ret(__cdecl*)(__VA_ARGS__); name##_t name = nullptr;
struct Api {
    STEAM_FN(int, SteamAPI_InitFlat, char*)
    STEAM_FN(bool, SteamAPI_InitSafe)
    STEAM_FN(bool, SteamAPI_Init)
    STEAM_FN(void, SteamAPI_Shutdown)
    STEAM_FN(void, SteamAPI_ManualDispatch_Init)
    STEAM_FN(HSteamPipe, SteamAPI_GetHSteamPipe)
    STEAM_FN(void, SteamAPI_ManualDispatch_RunFrame, HSteamPipe)
    STEAM_FN(bool, SteamAPI_ManualDispatch_GetNextCallback, HSteamPipe, CallbackMsg*)
    STEAM_FN(void, SteamAPI_ManualDispatch_FreeLastCallback, HSteamPipe)
    STEAM_FN(bool, SteamAPI_ManualDispatch_GetAPICallResult, HSteamPipe, u64, void*, int, int, bool*)
    // Interfaces
    STEAM_FN(void*, Matchmaking)
    STEAM_FN(void*, Friends)
    STEAM_FN(void*, User)
    STEAM_FN(void*, NetMessages)
    // ISteamMatchmaking
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_CreateLobby, void*, int, int)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_JoinLobby, void*, u64)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_LeaveLobby, void*, u64)
    STEAM_FN(bool, SteamAPI_ISteamMatchmaking_SetLobbyData, void*, u64, const char*, const char*)
    STEAM_FN(const char*, SteamAPI_ISteamMatchmaking_GetLobbyData, void*, u64, const char*)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_GetLobbyOwner, void*, u64)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_RequestLobbyList, void*)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter, void*, const char*, const char*, int)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter, void*, int)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter, void*, int)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_GetLobbyByIndex, void*, int)
    STEAM_FN(bool, SteamAPI_ISteamMatchmaking_SetLobbyMemberLimit, void*, u64, int)
    // ISteamFriends / ISteamUser
    STEAM_FN(bool, SteamAPI_ISteamFriends_SetRichPresence, void*, const char*, const char*)
    STEAM_FN(void, SteamAPI_ISteamFriends_ClearRichPresence, void*)
    STEAM_FN(const char*, SteamAPI_ISteamFriends_GetFriendPersonaName, void*, u64)
    STEAM_FN(u64, SteamAPI_ISteamUser_GetSteamID, void*)
    // ISteamNetworkingMessages
    STEAM_FN(int, SteamAPI_ISteamNetworkingMessages_SendMessageToUser, void*, const NetIdentity*, const void*,
             unsigned, int, int)
    STEAM_FN(int, SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel, void*, int, void**, int)
    STEAM_FN(bool, SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser, void*, const NetIdentity*)
    STEAM_FN(void, SteamAPI_SteamNetworkingMessage_t_Release, void*)
};
#undef STEAM_FN

// Callback ids.
constexpr int kGameLobbyJoinRequested = 333;
constexpr int kGameRichPresenceJoinRequested = 337;
constexpr int kLobbyEnter = 504;
constexpr int kLobbyMatchList = 510;
constexpr int kLobbyCreated = 513;
constexpr int kApiCallCompleted = 703;
constexpr int kNetSessionRequest = 1251;
constexpr int kNetSessionFailed = 1252;

constexpr int kLobbyPublic = 2;
constexpr int kDistanceWorldwide = 3;
constexpr int kSendUnreliableNoNagle = 1;
constexpr int kSendAutoRestart = 32;
constexpr int kChannel = 0;
const char kGameTag[] = "cod4online";
const char kProto[] = "1";

HMODULE g_dll = nullptr;
Api g_api;
void* g_mm = nullptr;
void* g_friends = nullptr;
void* g_user = nullptr;
void* g_nm = nullptr;
HSteamPipe g_pipe = 0;
u64 g_self = 0;
std::atomic<bool> g_ready{false};
std::atomic<bool> g_stop{false};
std::atomic<bool> g_refreshWanted{true};
HANDLE g_thread = nullptr;

// Lobby state (worker thread only).
u64 g_hostLobby = 0;        // lobby we own while hosting
u64 g_joinedLobby = 0;      // lobby we are a member of as a player
u64 g_pendingCreate = 0, g_pendingList = 0, g_pendingJoin = 0;
std::string g_lastLobbyData;
int g_notHostingStreak = 0;
int g_lobbyType = kLobbyPublic;  // 1 friends only, 0 private (invites), -1 no lobby
u64 g_joinOnStart = 0;   // lobby to join at start (from the launcher's server tab)
DWORD g_lastHostCheck = 0, g_lastList = 0, g_lastInGame = 0;

std::mutex g_noticeLock;
std::wstring g_notice;
DWORD g_noticeAt = 0;

void SetNotice(const std::wstring& text) {
    std::lock_guard<std::mutex> lock(g_noticeLock);
    g_notice = text;
    g_noticeAt = GetTickCount();
}

template <typename T>
bool Resolve(T* fn, const char* name) {
    *fn = reinterpret_cast<T>(GetProcAddress(g_dll, name));
    return *fn != nullptr;
}

template <typename T>
bool ResolveAny(T* fn, std::initializer_list<const char*> names) {
    for (const char* n : names)
        if (Resolve(fn, n)) return true;
    return false;
}

bool LoadApi() {
    std::wstring dir = util::ModuleDir(nullptr);
    g_dll = LoadLibraryW((dir + L"\\steam_api.dll").c_str());
    if (!g_dll) {
        util::Log(L"mod", "steam: steam_api.dll niet gevonden, Steam-functies uit");
        return false;
    }
    Api& a = g_api;
    Resolve(&a.SteamAPI_InitFlat, "SteamAPI_InitFlat");
    Resolve(&a.SteamAPI_InitSafe, "SteamAPI_InitSafe");
    Resolve(&a.SteamAPI_Init, "SteamAPI_Init");
    bool ok = Resolve(&a.SteamAPI_Shutdown, "SteamAPI_Shutdown");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_Init, "SteamAPI_ManualDispatch_Init");
    ok &= Resolve(&a.SteamAPI_GetHSteamPipe, "SteamAPI_GetHSteamPipe");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_RunFrame, "SteamAPI_ManualDispatch_RunFrame");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_GetNextCallback, "SteamAPI_ManualDispatch_GetNextCallback");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_FreeLastCallback, "SteamAPI_ManualDispatch_FreeLastCallback");
    ok &= Resolve(&a.SteamAPI_ManualDispatch_GetAPICallResult, "SteamAPI_ManualDispatch_GetAPICallResult");
    ok &= ResolveAny(&a.Matchmaking, {"SteamAPI_SteamMatchmaking_v009"});
    ok &= ResolveAny(&a.Friends, {"SteamAPI_SteamFriends_v018", "SteamAPI_SteamFriends_v017"});
    ok &= ResolveAny(&a.User, {"SteamAPI_SteamUser_v023", "SteamAPI_SteamUser_v022", "SteamAPI_SteamUser_v021",
                               "SteamAPI_SteamUser_v020"});
    ok &= ResolveAny(&a.NetMessages, {"SteamAPI_SteamNetworkingMessages_SteamAPI_v002"});
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_CreateLobby, "SteamAPI_ISteamMatchmaking_CreateLobby");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_JoinLobby, "SteamAPI_ISteamMatchmaking_JoinLobby");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_LeaveLobby, "SteamAPI_ISteamMatchmaking_LeaveLobby");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_SetLobbyData, "SteamAPI_ISteamMatchmaking_SetLobbyData");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyData, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyOwner, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_RequestLobbyList, "SteamAPI_ISteamMatchmaking_RequestLobbyList");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyByIndex, "SteamAPI_ISteamMatchmaking_GetLobbyByIndex");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_SetLobbyMemberLimit, "SteamAPI_ISteamMatchmaking_SetLobbyMemberLimit");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_SetRichPresence, "SteamAPI_ISteamFriends_SetRichPresence");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_ClearRichPresence, "SteamAPI_ISteamFriends_ClearRichPresence");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_GetFriendPersonaName, "SteamAPI_ISteamFriends_GetFriendPersonaName");
    ok &= Resolve(&a.SteamAPI_ISteamUser_GetSteamID, "SteamAPI_ISteamUser_GetSteamID");
    ok &= Resolve(&a.SteamAPI_ISteamNetworkingMessages_SendMessageToUser,
                  "SteamAPI_ISteamNetworkingMessages_SendMessageToUser");
    ok &= Resolve(&a.SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel,
                  "SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel");
    ok &= Resolve(&a.SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser,
                  "SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser");
    ok &= Resolve(&a.SteamAPI_SteamNetworkingMessage_t_Release, "SteamAPI_SteamNetworkingMessage_t_Release");
    if (!ok || (!a.SteamAPI_InitFlat && !a.SteamAPI_InitSafe && !a.SteamAPI_Init)) {
        util::Log(L"mod", "steam: steam_api.dll is te oud (SDK 1.51 of nieuwer nodig), Steam-functies uit");
        return false;
    }
    return true;
}

bool InitSteam() {
    bool ok = false;
    if (g_api.SteamAPI_InitFlat) {
        char err[1024] = {};
        int r = g_api.SteamAPI_InitFlat(err);
        ok = r == 0;
        if (!ok) util::Log(L"mod", std::string("steam: init mislukt: ") + err);
    } else if (g_api.SteamAPI_InitSafe) {
        ok = g_api.SteamAPI_InitSafe();
    } else {
        ok = g_api.SteamAPI_Init();
    }
    if (!ok) {
        util::Log(L"mod", "steam: Steam draait niet of is niet ingelogd, Steam-functies uit");
        return false;
    }
    g_api.SteamAPI_ManualDispatch_Init();
    g_pipe = g_api.SteamAPI_GetHSteamPipe();
    g_mm = g_api.Matchmaking();
    g_friends = g_api.Friends();
    g_user = g_api.User();
    g_nm = g_api.NetMessages();
    if (!g_mm || !g_friends || !g_user || !g_nm) {
        util::Log(L"mod", "steam: interfaces niet beschikbaar");
        return false;
    }
    g_self = g_api.SteamAPI_ISteamUser_GetSteamID(g_user);
    return true;
}

NetIdentity Identity(u64 steamId) {
    NetIdentity id{};
    id.type = 16;
    id.size = 8;
    id.steamId64 = steamId;
    return id;
}

std::string LobbyData(u64 lobby, const char* key) {
    const char* v = g_api.SteamAPI_ISteamMatchmaking_GetLobbyData(g_mm, lobby, key);
    return v ? v : "";
}

std::string InfoValue(const std::vector<std::pair<std::string, std::string>>& info, const char* key) {
    for (const auto& kv : info)
        if (_stricmp(kv.first.c_str(), key) == 0) return kv.second;
    return {};
}

void PublishHostData(const std::vector<std::pair<std::string, std::string>>& info) {
    char port[8], owner[24];
    std::snprintf(port, sizeof(port), "%u", net::GamePort());
    std::snprintf(owner, sizeof(owner), "%llu", g_self);
    std::vector<std::pair<std::string, std::string>> data = {
        {"game", kGameTag},
        {"proto", kProto},
        {"ver", COD4ONLINE_VERSION},
        {"owner", owner},
        {"port", port},
        {"host", InfoValue(info, "hostname")},
        {"map", InfoValue(info, "mapname")},
        {"gt", InfoValue(info, "gametype")},
        {"cl", InfoValue(info, "clients")},
        {"max", InfoValue(info, "sv_maxclients")},
        {"pw", InfoValue(info, "pswrd")},
    };
    std::string joined;
    for (const auto& kv : data) joined += kv.first + "=" + kv.second + ";";
    if (joined == g_lastLobbyData) return;
    g_lastLobbyData = joined;
    for (const auto& kv : data)
        g_api.SteamAPI_ISteamMatchmaking_SetLobbyData(g_mm, g_hostLobby, kv.first.c_str(), kv.second.c_str());
    char connect[64];
    std::snprintf(connect, sizeof(connect), "+connect_lobby %llu", g_hostLobby);
    g_api.SteamAPI_ISteamFriends_SetRichPresence(g_friends, "connect", connect);
    std::string status = "CoD4: " + InfoValue(info, "mapname") + " (" + InfoValue(info, "clients") + "/" +
                         InfoValue(info, "sv_maxclients") + ")";
    g_api.SteamAPI_ISteamFriends_SetRichPresence(g_friends, "status", status.c_str());
}

void CheckHosting() {
    std::vector<std::pair<std::string, std::string>> info;
    bool hosting = net::QueryLocalServer(&info);
    if (hosting) {
        g_notHostingStreak = 0;
        if (!g_hostLobby && !g_pendingCreate) {
            int max = std::atoi(InfoValue(info, "sv_maxclients").c_str());
            if (g_lobbyType < 0) return;
            g_pendingCreate = g_api.SteamAPI_ISteamMatchmaking_CreateLobby(g_mm, g_lobbyType, max > 0 ? max : 18);
            util::Log(L"mod", "steam: server gedetecteerd, lobby wordt aangemaakt (type " +
                                  std::to_string(g_lobbyType) + ")");
        } else if (g_hostLobby) {
            PublishHostData(info);
        }
    } else if (g_hostLobby && ++g_notHostingStreak >= 2) {
        g_api.SteamAPI_ISteamMatchmaking_LeaveLobby(g_mm, g_hostLobby);
        g_api.SteamAPI_ISteamFriends_ClearRichPresence(g_friends);
        util::Log(L"mod", "steam: server gestopt, lobby gesloten");
        g_hostLobby = 0;
        g_lastLobbyData.clear();
    }
}

void RequestList() {
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter(g_mm, "game", kGameTag, 0);
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter(g_mm, "proto", kProto, 0);
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter(g_mm, kDistanceWorldwide);
    g_api.SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter(g_mm, 100);
    g_pendingList = g_api.SteamAPI_ISteamMatchmaking_RequestLobbyList(g_mm);
}

void OnLobbyList(unsigned count) {
    std::vector<net::Host> hosts;
    for (unsigned i = 0; i < count; ++i) {
        u64 lobby = g_api.SteamAPI_ISteamMatchmaking_GetLobbyByIndex(g_mm, static_cast<int>(i));
        u64 owner = std::strtoull(LobbyData(lobby, "owner").c_str(), nullptr, 10);
        int port = std::atoi(LobbyData(lobby, "port").c_str());
        if (!owner || owner == g_self || port <= 0 || port > 65535) continue;
        hosts.push_back({owner, static_cast<uint16_t>(port)});
        net::VirtualIpFor(owner);
    }
    if (g_joinedLobby) {
        u64 owner = g_api.SteamAPI_ISteamMatchmaking_GetLobbyOwner(g_mm, g_joinedLobby);
        int port = std::atoi(LobbyData(g_joinedLobby, "port").c_str());
        bool present = false;
        for (const auto& h : hosts) present |= h.steamId == owner;
        if (owner && owner != g_self && port > 0 && !present) hosts.push_back({owner, static_cast<uint16_t>(port)});
    }
    net::SetSteamHosts(hosts);
}

void OnLobbyEntered(u64 lobby) {
    if (lobby == g_hostLobby) return;
    g_joinedLobby = lobby;
    g_lastInGame = GetTickCount();  // give the connection time before the lobby is left again
    u64 owner = g_api.SteamAPI_ISteamMatchmaking_GetLobbyOwner(g_mm, lobby);
    int port = std::atoi(LobbyData(lobby, "port").c_str());
    if (!owner || port <= 0) return;
    std::string addr = net::VirtualAddress(owner, static_cast<uint16_t>(port));
    const char* name = g_api.SteamAPI_ISteamFriends_GetFriendPersonaName(g_friends, owner);
    util::Log(L"mod", "steam: lobby binnen, host bereikbaar op " + addr);
    if (lobby == g_joinOnStart) {  // started from the launcher: the game is already connecting
        g_joinOnStart = 0;
        SetNotice(L"Verbinden met " + util::Widen(name ? name : "host") + L" via Steam...");
        return;
    }
    SetNotice(L"Uitnodiging van " + util::Widen(name ? name : "vriend") +
              L": open Join Game → Local en kies de server, of typ in de console: connect " + util::Widen(addr));
    g_refreshWanted = true;
}

void HandleCallResult(u64 call, int callbackId) {
    unsigned char buf[64] = {};
    bool failed = false;
    if (call == g_pendingCreate) {
        g_pendingCreate = 0;
        if (g_api.SteamAPI_ManualDispatch_GetAPICallResult(g_pipe, call, buf, sizeof(buf), kLobbyCreated, &failed) &&
            !failed) {
            int result;
            u64 lobby;
            std::memcpy(&result, buf, 4);
            std::memcpy(&lobby, buf + 8, 8);
            if (result == 1) {
                g_hostLobby = lobby;
                g_lastLobbyData.clear();
                util::Log(L"mod", "steam: lobby aangemaakt");
                CheckHosting();
            } else {
                util::Log(L"mod", "steam: lobby aanmaken mislukt, code " + std::to_string(result));
            }
        }
    } else if (call == g_pendingList) {
        g_pendingList = 0;
        if (g_api.SteamAPI_ManualDispatch_GetAPICallResult(g_pipe, call, buf, sizeof(buf), kLobbyMatchList, &failed) &&
            !failed) {
            unsigned count;
            std::memcpy(&count, buf, 4);
            OnLobbyList(count);
        }
    } else if (call == g_pendingJoin) {
        g_pendingJoin = 0;
    }
    (void)callbackId;
}

void HandleCallback(const CallbackMsg& m) {
    switch (m.callback) {
        case kApiCallCompleted: {
            u64 call;
            int id;
            std::memcpy(&call, m.param, 8);
            std::memcpy(&id, m.param + 8, 4);
            HandleCallResult(call, id);
            break;
        }
        case kLobbyEnter: {
            u64 lobby;
            std::memcpy(&lobby, m.param, 8);
            OnLobbyEntered(lobby);
            break;
        }
        case kGameLobbyJoinRequested: {
            u64 lobby;
            std::memcpy(&lobby, m.param, 8);
            if (g_joinedLobby && g_joinedLobby != lobby) g_api.SteamAPI_ISteamMatchmaking_LeaveLobby(g_mm, g_joinedLobby);
            g_pendingJoin = g_api.SteamAPI_ISteamMatchmaking_JoinLobby(g_mm, lobby);
            break;
        }
        case kGameRichPresenceJoinRequested: {
            const char* connect = reinterpret_cast<const char*>(m.param + 8);
            const char* p = std::strstr(connect, "+connect_lobby ");
            if (p) {
                u64 lobby = std::strtoull(p + 15, nullptr, 10);
                if (lobby) g_pendingJoin = g_api.SteamAPI_ISteamMatchmaking_JoinLobby(g_mm, lobby);
            }
            break;
        }
        case kNetSessionRequest: {
            NetIdentity id;
            std::memcpy(&id, m.param, sizeof(id));
            g_api.SteamAPI_ISteamNetworkingMessages_AcceptSessionWithUser(g_nm, &id);
            break;
        }
        case kNetSessionFailed:
            util::Log(L"mod", "steam: verbinding met een speler mislukt");
            break;
        default:
            break;
    }
}

void PumpMessages() {
    void* msgs[64];
    for (;;) {
        int n = g_api.SteamAPI_ISteamNetworkingMessages_ReceiveMessagesOnChannel(g_nm, kChannel, msgs, 64);
        if (n <= 0) break;
        for (int i = 0; i < n; ++i) {
            auto* raw = static_cast<unsigned char*>(msgs[i]);
            const unsigned char* data;
            int size;
            u64 from;
            std::memcpy(&data, raw + 0, 4);
            std::memcpy(&size, raw + 4, 4);
            std::memcpy(&from, raw + 16 + 8, 8);  // m_identityPeer.m_steamID64
            if (size >= 4) {
                uint16_t src = static_cast<uint16_t>((data[0] << 8) | data[1]);
                uint16_t dst = static_cast<uint16_t>((data[2] << 8) | data[3]);
                net::Deliver(from, src, dst, data + 4, static_cast<size_t>(size - 4));
            }
            g_api.SteamAPI_SteamNetworkingMessage_t_Release(msgs[i]);
        }
        if (n < 64) break;
    }
}

DWORD WINAPI Worker(LPVOID) {
    if (g_joinOnStart) {
        util::Log(L"mod", "steam: lobby uit de serverlijst joinen");
        g_pendingJoin = g_api.SteamAPI_ISteamMatchmaking_JoinLobby(g_mm, g_joinOnStart);
    }
    while (!g_stop) {
        g_api.SteamAPI_ManualDispatch_RunFrame(g_pipe);
        CallbackMsg m;
        while (g_api.SteamAPI_ManualDispatch_GetNextCallback(g_pipe, &m)) {
            HandleCallback(m);
            g_api.SteamAPI_ManualDispatch_FreeLastCallback(g_pipe);
        }
        PumpMessages();

        DWORD now = GetTickCount();
        if (now - g_lastHostCheck > 5000) {
            g_lastHostCheck = now;
            CheckHosting();
        }
        bool inGame = net::InGame();
        if (inGame) g_lastInGame = now;
        if (!g_pendingList && ((g_refreshWanted && now - g_lastList > 2000) || now - g_lastList > 30000)) {
            g_refreshWanted = false;
            g_lastList = now;
            RequestList();
        }
        if (g_joinedLobby && !inGame && now - g_lastInGame > 120000) {
            g_api.SteamAPI_ISteamMatchmaking_LeaveLobby(g_mm, g_joinedLobby);
            g_joinedLobby = 0;
        }
        Sleep(5);
    }
    if (g_hostLobby) g_api.SteamAPI_ISteamMatchmaking_LeaveLobby(g_mm, g_hostLobby);
    if (g_joinedLobby) g_api.SteamAPI_ISteamMatchmaking_LeaveLobby(g_mm, g_joinedLobby);
    return 0;
}

}  // namespace

void Start() {
    if (g_thread) return;
    // Initialise synchronously, before the game creates its Direct3D device, so the
    // Steam overlay (Shift+Tab, invites) can attach to it.
    if (!LoadApi() || !InitSteam()) return;
    g_ready = true;
    util::Log(L"mod", "steam: verbonden (AppID 480)");
    g_thread = CreateThread(nullptr, 0, Worker, nullptr, 0, nullptr);
}

void Stop() { g_stop = true; }

void Configure(const std::string& ini) {
    const std::string type = util::IniGet(ini, "lobby_type");
    if (type == "friends") g_lobbyType = 1;
    else if (type == "private") g_lobbyType = 0;
    else if (type == "none") g_lobbyType = -1;
    g_joinOnStart = std::strtoull(util::IniGet(ini, "join_lobby").c_str(), nullptr, 10);
    const u64 host = std::strtoull(util::IniGet(ini, "join_steam").c_str(), nullptr, 10);
    unsigned a = 0, b = 0, c = 0, d = 0;
    if (host && std::sscanf(util::IniGet(ini, "join_ip").c_str(), "%u.%u.%u.%u", &a, &b, &c, &d) == 4) {
        net::Pin((a << 24) | (b << 16) | (c << 8) | d, host);
        util::Log(L"mod", "steam: host uit de serverlijst op " + util::IniGet(ini, "join_ip"));
    }
}

bool Ready() { return g_ready; }

void SetWindow(HWND) {}

void SendPacket(uint64_t steamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size) {
    if (!g_ready || size > 1200 * 1024) return;
    std::vector<uint8_t> buf(size + 4);
    buf[0] = static_cast<uint8_t>(srcPort >> 8);
    buf[1] = static_cast<uint8_t>(srcPort);
    buf[2] = static_cast<uint8_t>(dstPort >> 8);
    buf[3] = static_cast<uint8_t>(dstPort);
    std::memcpy(buf.data() + 4, data, size);
    NetIdentity id = Identity(steamId);
    g_api.SteamAPI_ISteamNetworkingMessages_SendMessageToUser(g_nm, &id, buf.data(), static_cast<unsigned>(buf.size()),
                                                              kSendUnreliableNoNagle | kSendAutoRestart, kChannel);
}

void RefreshLobbies() { g_refreshWanted = true; }

std::wstring Notice() {
    std::lock_guard<std::mutex> lock(g_noticeLock);
    if (g_notice.empty() || GetTickCount() - g_noticeAt > 30000) return {};
    return g_notice;
}

}  // namespace steam
