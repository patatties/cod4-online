#include "steamlobby.h"

#include <atomic>
#include <cstdlib>
#include <cstring>
#include <map>
#include <thread>

#include "../common/util.h"
#include "serverproto.h"

namespace steamlobby {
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
struct FriendGameInfo {
    u64 gameId;
    unsigned gameIp;
    unsigned short gamePort, queryPort;
    u64 lobby;
};
#pragma pack(pop)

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
    STEAM_FN(void*, Matchmaking)
    STEAM_FN(void*, Friends)
    STEAM_FN(void*, User)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_RequestLobbyList, void*)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter, void*, const char*, const char*, int)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter, void*, int)
    STEAM_FN(void, SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter, void*, int)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_GetLobbyByIndex, void*, int)
    STEAM_FN(const char*, SteamAPI_ISteamMatchmaking_GetLobbyData, void*, u64, const char*)
    STEAM_FN(u64, SteamAPI_ISteamMatchmaking_GetLobbyOwner, void*, u64)
    STEAM_FN(bool, SteamAPI_ISteamMatchmaking_RequestLobbyData, void*, u64)
    STEAM_FN(int, SteamAPI_ISteamFriends_GetFriendCount, void*, int)
    STEAM_FN(u64, SteamAPI_ISteamFriends_GetFriendByIndex, void*, int, int)
    STEAM_FN(bool, SteamAPI_ISteamFriends_GetFriendGamePlayed, void*, u64, FriendGameInfo*)
    STEAM_FN(const char*, SteamAPI_ISteamFriends_GetFriendPersonaName, void*, u64)
    STEAM_FN(bool, SteamAPI_ISteamFriends_HasFriend, void*, u64, int)
    STEAM_FN(u64, SteamAPI_ISteamUser_GetSteamID, void*)
};
#undef STEAM_FN

constexpr int kLobbyDataUpdate = 505;
constexpr int kLobbyMatchList = 510;
constexpr int kApiCallCompleted = 703;
constexpr int kFriendFlagImmediate = 4;
constexpr int kDistanceWorldwide = 3;
const char kGameTag[] = "cod4online";
const char kProto[] = "1";

Api a;
HMODULE g_dll = nullptr;
void *g_mm = nullptr, *g_friends = nullptr, *g_user = nullptr;
HSteamPipe g_pipe = 0;
u64 g_self = 0;
HWND g_target = nullptr;
UINT g_serverMsg = 0, g_statusMsg = 0;
std::atomic<bool> g_ready{false}, g_stop{false}, g_refresh{true}, g_started{false};
std::thread g_thread;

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

void Status(const std::string& text) {
    auto* s = new std::string(text);
    if (!PostMessageW(g_target, g_statusMsg, 0, reinterpret_cast<LPARAM>(s))) delete s;
}

bool Load(const std::wstring& path) {
    g_dll = LoadLibraryW(path.c_str());
    if (!g_dll) return false;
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
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_RequestLobbyList, "SteamAPI_ISteamMatchmaking_RequestLobbyList");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter,
                  "SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyByIndex, "SteamAPI_ISteamMatchmaking_GetLobbyByIndex");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyData, "SteamAPI_ISteamMatchmaking_GetLobbyData");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_GetLobbyOwner, "SteamAPI_ISteamMatchmaking_GetLobbyOwner");
    ok &= Resolve(&a.SteamAPI_ISteamMatchmaking_RequestLobbyData, "SteamAPI_ISteamMatchmaking_RequestLobbyData");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_GetFriendCount, "SteamAPI_ISteamFriends_GetFriendCount");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_GetFriendByIndex, "SteamAPI_ISteamFriends_GetFriendByIndex");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_GetFriendGamePlayed, "SteamAPI_ISteamFriends_GetFriendGamePlayed");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_GetFriendPersonaName, "SteamAPI_ISteamFriends_GetFriendPersonaName");
    ok &= Resolve(&a.SteamAPI_ISteamFriends_HasFriend, "SteamAPI_ISteamFriends_HasFriend");
    ok &= Resolve(&a.SteamAPI_ISteamUser_GetSteamID, "SteamAPI_ISteamUser_GetSteamID");
    return ok && (a.SteamAPI_InitFlat || a.SteamAPI_InitSafe || a.SteamAPI_Init);
}

bool Init() {
    SetEnvironmentVariableW(L"SteamAppId", L"480");
    SetEnvironmentVariableW(L"SteamGameId", L"480");
    bool ok;
    if (a.SteamAPI_InitFlat) {
        char err[1024] = {};
        ok = a.SteamAPI_InitFlat(err) == 0;
        if (!ok) util::Log(L"launcher", std::string("steam: init mislukt: ") + err);
    } else {
        ok = a.SteamAPI_InitSafe ? a.SteamAPI_InitSafe() : a.SteamAPI_Init();
    }
    if (!ok) return false;
    a.SteamAPI_ManualDispatch_Init();
    g_pipe = a.SteamAPI_GetHSteamPipe();
    g_mm = a.Matchmaking();
    g_friends = a.Friends();
    g_user = a.User();
    if (!g_mm || !g_friends || !g_user) return false;
    g_self = a.SteamAPI_ISteamUser_GetSteamID(g_user);
    return true;
}

std::string Data(u64 lobby, const char* key) {
    const char* v = a.SteamAPI_ISteamMatchmaking_GetLobbyData(g_mm, lobby, key);
    return v ? v : "";
}

// Posts the lobby as a row; false when it is not a cod4-online lobby (or our own).
bool PostLobby(u64 lobby, const std::string& friendName) {
    if (Data(lobby, "game") != kGameTag) return false;
    u64 owner = std::strtoull(Data(lobby, "owner").c_str(), nullptr, 10);
    if (!owner) owner = a.SteamAPI_ISteamMatchmaking_GetLobbyOwner(g_mm, lobby);
    int port = std::atoi(Data(lobby, "port").c_str());
    if (!owner || owner == g_self || port <= 0 || port > 65535) return false;
    auto* s = new serverproto::Server;
    s->key = "steam:" + std::to_string(owner);
    s->lobby = lobby;
    s->owner = owner;
    s->name = serverproto::StripColors(Data(lobby, "host"));
    s->map = Data(lobby, "map");
    s->gametype = Data(lobby, "gt");
    s->clients = std::atoi(Data(lobby, "cl").c_str());
    s->maxClients = std::atoi(Data(lobby, "max").c_str());
    s->password = Data(lobby, "pw") == "1";
    s->sources = serverproto::kSteam;
    s->responded = true;
    s->steamPort = static_cast<uint16_t>(port);
    s->friendName = friendName;
    if (s->friendName.empty() && a.SteamAPI_ISteamFriends_HasFriend(g_friends, owner, kFriendFlagImmediate)) {
        const char* n = a.SteamAPI_ISteamFriends_GetFriendPersonaName(g_friends, owner);
        s->friendName = n ? n : "";
    }
    if (s->name.empty()) {
        const char* n = a.SteamAPI_ISteamFriends_GetFriendPersonaName(g_friends, owner);
        s->name = std::string(n ? n : "Steam") + "'s game";
    }
    if (!PostMessageW(g_target, g_serverMsg, 0, reinterpret_cast<LPARAM>(s))) delete s;
    return true;
}

void Worker(std::wstring dllPath) {
    if (!Load(dllPath)) {
        Status("Steam: steam_api.dll is missing or too old");
        return;
    }
    if (!Init()) {
        Status("Steam is not running or you are not logged in: start Steam to see Steam games");
        return;
    }
    g_ready = true;
    util::Log(L"launcher", "steam: verbonden voor de serverlijst");
    u64 pendingList = 0;
    std::map<u64, std::string> friendLobbies;  // lobby -> friend name, waiting for lobby data
    int friendHits = 0;
    while (!g_stop) {
        if (g_refresh.exchange(false)) {
            a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter(g_mm, "game", kGameTag, 0);
            a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListStringFilter(g_mm, "proto", kProto, 0);
            a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListDistanceFilter(g_mm, kDistanceWorldwide);
            a.SteamAPI_ISteamMatchmaking_AddRequestLobbyListResultCountFilter(g_mm, 200);
            pendingList = a.SteamAPI_ISteamMatchmaking_RequestLobbyList(g_mm);
            // Friends in a Spacewar lobby: also lobbies that are only open to friends.
            friendLobbies.clear();
            friendHits = 0;
            int n = a.SteamAPI_ISteamFriends_GetFriendCount(g_friends, kFriendFlagImmediate);
            for (int i = 0; i < n; ++i) {
                u64 f = a.SteamAPI_ISteamFriends_GetFriendByIndex(g_friends, i, kFriendFlagImmediate);
                FriendGameInfo gi{};
                if (!a.SteamAPI_ISteamFriends_GetFriendGamePlayed(g_friends, f, &gi)) continue;
                if ((gi.gameId & 0xFFFFFF) != 480 || !gi.lobby) continue;
                const char* name = a.SteamAPI_ISteamFriends_GetFriendPersonaName(g_friends, f);
                friendLobbies[gi.lobby] = name ? name : "";
                a.SteamAPI_ISteamMatchmaking_RequestLobbyData(g_mm, gi.lobby);
            }
        }
        a.SteamAPI_ManualDispatch_RunFrame(g_pipe);
        CallbackMsg m;
        while (a.SteamAPI_ManualDispatch_GetNextCallback(g_pipe, &m)) {
            if (m.callback == kApiCallCompleted) {
                u64 call;
                std::memcpy(&call, m.param, 8);
                unsigned char buf[16] = {};
                bool failed = false;
                if (call == pendingList && a.SteamAPI_ManualDispatch_GetAPICallResult(
                                               g_pipe, call, buf, sizeof(buf), kLobbyMatchList, &failed)) {
                    pendingList = 0;
                    unsigned count;
                    std::memcpy(&count, buf, 4);
                    int shown = 0;
                    for (unsigned i = 0; i < count && !failed; ++i)
                        shown += PostLobby(a.SteamAPI_ISteamMatchmaking_GetLobbyByIndex(g_mm, static_cast<int>(i)), "");
                    Status(std::to_string(shown) + (shown == 1 ? " Steam game" : " Steam games") +
                           (friendHits ? ", " + std::to_string(friendHits) + " via friends" : std::string()));
                }
            } else if (m.callback == kLobbyDataUpdate) {
                u64 lobby, member;
                std::memcpy(&lobby, m.param, 8);
                std::memcpy(&member, m.param + 8, 8);
                auto it = friendLobbies.find(lobby);
                if (lobby == member && it != friendLobbies.end()) {
                    if (PostLobby(lobby, it->second)) ++friendHits;
                    friendLobbies.erase(it);
                }
            }
            a.SteamAPI_ManualDispatch_FreeLastCallback(g_pipe);
        }
        Sleep(30);
    }
    a.SteamAPI_Shutdown();
    g_ready = false;
}

}  // namespace

void Start(const std::wstring& dllPath, HWND target, UINT serverMsg, UINT statusMsg) {
    if (g_started.exchange(true)) return;
    g_target = target;
    g_serverMsg = serverMsg;
    g_statusMsg = statusMsg;
    g_thread = std::thread(Worker, dllPath);
}

void Refresh() { g_refresh = true; }

void Stop() {
    g_stop = true;
    if (g_thread.joinable()) g_thread.join();
}

bool Ready() { return g_ready; }

bool Lookup(const std::wstring& dllPath, u64 lobby, int timeoutMs, LobbyInfo* out, std::string* why) {
    if (g_started) {
        *why = "Steam worker already running";
        return false;
    }
    if (!lobby) {
        *why = "no lobby id";
        return false;
    }
    if (dllPath.empty() || !Load(dllPath)) {
        *why = "steam_api.dll is missing or too old";
        return false;
    }
    if (!Init()) {
        *why = "Steam is not running or not logged in";
        return false;
    }
    // Lobby data may already be known; otherwise wait for LobbyDataUpdate_t (lobby == member).
    bool known = !Data(lobby, "game").empty();
    bool gone = false;
    if (!known && !a.SteamAPI_ISteamMatchmaking_RequestLobbyData(g_mm, lobby)) gone = true;
    const ULONGLONG until = GetTickCount64() + static_cast<ULONGLONG>(timeoutMs);
    while (!known && !gone && GetTickCount64() < until) {
        a.SteamAPI_ManualDispatch_RunFrame(g_pipe);
        CallbackMsg m;
        while (a.SteamAPI_ManualDispatch_GetNextCallback(g_pipe, &m)) {
            if (m.callback == kLobbyDataUpdate && m.paramSize >= 17) {
                u64 l, member;
                std::memcpy(&l, m.param, 8);
                std::memcpy(&member, m.param + 8, 8);
                if (l == lobby && member == lobby) {
                    if (m.param[16]) known = true;
                    else gone = true;
                }
            }
            a.SteamAPI_ManualDispatch_FreeLastCallback(g_pipe);
        }
        if (!known && !gone) Sleep(30);
    }
    bool ok = false;
    if (!known) {
        *why = gone ? "lobby no longer exists" : "no answer from Steam in time";
    } else if (Data(lobby, "game") != kGameTag) {
        *why = "not a cod4-online lobby";
    } else {
        u64 owner = std::strtoull(Data(lobby, "owner").c_str(), nullptr, 10);
        if (!owner) owner = a.SteamAPI_ISteamMatchmaking_GetLobbyOwner(g_mm, lobby);
        const int port = std::atoi(Data(lobby, "port").c_str());
        if (!owner || port <= 0 || port > 65535) {
            *why = "lobby has no host or port (not hosting right now)";
        } else if (owner == g_self) {
            *why = "this is your own lobby";
        } else {
            out->owner = owner;
            out->port = static_cast<unsigned short>(port);
            out->password = Data(lobby, "pw") == "1";
            out->name = serverproto::StripColors(Data(lobby, "host"));
            ok = true;
        }
    }
    a.SteamAPI_Shutdown();
    return ok;
}

}  // namespace steamlobby
