// Winsock hooks: game traffic to virtual addresses (127.77.x.y) goes over Steam Networking
// (relayed by Valve, no port forwarding). Everything else is untouched, so LAN and
// internet servers work as they always did.
//
// Steam message format: u16 srcPort, u16 dstPort (network order), then the UDP payload.
#include "net.h"

#include <winsock2.h>
#include <ws2tcpip.h>
#include <windows.h>

#include <atomic>
#include <cstring>
#include <deque>
#include <mutex>
#include <unordered_map>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"
#include "steam.h"

namespace net {
namespace {

constexpr uint32_t kVirtualNet = (127u << 24) | (77u << 16);  // 127.77.0.0/16
constexpr uint32_t kVirtualMask = 0xFFFF0000u;

decltype(&::sendto) oSendto;
decltype(&::recvfrom) oRecvfrom;
decltype(&::recvfrom) oRecvfrom1;  // wsock32 version, when it is not a forwarder
decltype(&::select) oSelect;
decltype(&::bind) oBind;
decltype(&::WSAAsyncSelect) oWSAAsyncSelect;

// Window notification the game asked for on its socket (if it uses WSAAsyncSelect).
std::atomic<HWND> g_notifyWnd{nullptr};
std::atomic<UINT> g_notifyMsg{0};
std::atomic<SOCKET> g_notifySocket{INVALID_SOCKET};

std::atomic<SOCKET> g_gameSocket{INVALID_SOCKET};
std::atomic<uint16_t> g_gamePort{0};

struct Packet {
    uint32_t fromIp;  // host order
    uint16_t fromPort;
    std::vector<uint8_t> data;
};
std::mutex g_queueLock;
std::deque<Packet> g_queue;

std::mutex g_mapLock;
std::unordered_map<uint64_t, uint32_t> g_ipBySteam;
std::unordered_map<uint32_t, uint64_t> g_steamByIp;
uint32_t g_nextHostPart = 2;

std::mutex g_hostLock;
std::vector<Host> g_hosts;

// In-game detection: packets per destination in the last second.
std::atomic<DWORD> g_lastRemoteTraffic{0};
std::atomic<DWORD> g_lastHostingSeen{0};
std::atomic<DWORD> g_remoteCount{0};
std::atomic<DWORD> g_windowStart{0};

bool IsVirtual(uint32_t ipHost) { return (ipHost & kVirtualMask) == kVirtualNet; }

bool StartsWith(const char* buf, int len, const char* prefix) {
    int n = static_cast<int>(std::strlen(prefix));
    return len >= n && std::memcmp(buf, prefix, n) == 0;
}

void NoteRemoteTraffic(uint32_t ipHost, uint16_t port) {
    if ((ipHost >> 24) == 127 && !IsVirtual(ipHost)) return;  // local loopback queries
    // A match is a steady stream to one server; a browser refresh hits many servers once.
    static std::atomic<uint64_t> lastDest{0};
    uint64_t dest = (static_cast<uint64_t>(ipHost) << 16) | port;
    DWORD now = GetTickCount();
    if (lastDest.exchange(dest) != dest || now - g_windowStart > 1000) {
        g_windowStart = now;
        g_remoteCount = 0;
    }
    if (++g_remoteCount > 15) g_lastRemoteTraffic = now;  // a client sends ~20-30 packets/s in a match
}

int WSAAPI hkSendto(SOCKET s, const char* buf, int len, int flags, const sockaddr* to, int tolen) {
    if (to && tolen >= static_cast<int>(sizeof(sockaddr_in)) && to->sa_family == AF_INET) {
        const auto* in = reinterpret_cast<const sockaddr_in*>(to);
        uint32_t ip = ntohl(in->sin_addr.s_addr);
        uint16_t port = ntohs(in->sin_port);
        if (s == g_gameSocket) NoteRemoteTraffic(ip, port);
        if (IsVirtual(ip)) {
            uint64_t sid = 0;
            {
                std::lock_guard<std::mutex> lock(g_mapLock);
                auto it = g_steamByIp.find(ip);
                if (it != g_steamByIp.end()) sid = it->second;
            }
            if (!sid) {
                WSASetLastError(WSAEHOSTUNREACH);
                return SOCKET_ERROR;
            }
            steam::SendPacket(sid, g_gamePort, port, reinterpret_cast<const uint8_t*>(buf), static_cast<size_t>(len));
            return len;
        }
        // LAN-browser broadcast: also ask every Steam host, so their games show up under "Local".
        bool broadcast = ip == 0xFFFFFFFFu || (ip & 0xFF) == 0xFF;
        if (broadcast && s == g_gameSocket && port == 28960 &&
            (StartsWith(buf, len, "\xff\xff\xff\xffgetinfo") || StartsWith(buf, len, "\xff\xff\xff\xffgetstatus"))) {
            std::vector<Host> hosts;
            {
                std::lock_guard<std::mutex> lock(g_hostLock);
                hosts = g_hosts;
            }
            for (const Host& h : hosts) {
                VirtualIpFor(h.steamId);
                steam::SendPacket(h.steamId, g_gamePort, h.port, reinterpret_cast<const uint8_t*>(buf),
                                  static_cast<size_t>(len));
            }
            steam::RefreshLobbies();
        }
    }
    return oSendto(s, buf, len, flags, to, tolen);
}

bool PopFor(SOCKET s, Packet* out) {
    if (s != g_gameSocket) return false;
    std::lock_guard<std::mutex> lock(g_queueLock);
    if (g_queue.empty()) return false;
    *out = std::move(g_queue.front());
    g_queue.pop_front();
    return true;
}

int WSAAPI hkRecvfrom(SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) {
    Packet p;
    if (!(flags & MSG_PEEK) && PopFor(s, &p)) {
        int n = static_cast<int>(p.data.size());
        if (n > len) n = len;
        std::memcpy(buf, p.data.data(), n);
        if (from && fromlen && *fromlen >= static_cast<int>(sizeof(sockaddr_in))) {
            auto* in = reinterpret_cast<sockaddr_in*>(from);
            std::memset(in, 0, sizeof(*in));
            in->sin_family = AF_INET;
            in->sin_addr.s_addr = htonl(p.fromIp);
            in->sin_port = htons(p.fromPort);
            *fromlen = sizeof(sockaddr_in);
        }
        return n;
    }
    return oRecvfrom(s, buf, len, flags, from, fromlen);
}

int WSAAPI hkRecvfrom1(SOCKET s, char* buf, int len, int flags, sockaddr* from, int* fromlen) {
    Packet p;
    if (!(flags & MSG_PEEK) && PopFor(s, &p)) {
        int n = static_cast<int>(p.data.size());
        if (n > len) n = len;
        std::memcpy(buf, p.data.data(), n);
        if (from && fromlen && *fromlen >= static_cast<int>(sizeof(sockaddr_in))) {
            auto* in = reinterpret_cast<sockaddr_in*>(from);
            std::memset(in, 0, sizeof(*in));
            in->sin_family = AF_INET;
            in->sin_addr.s_addr = htonl(p.fromIp);
            in->sin_port = htons(p.fromPort);
            *fromlen = sizeof(sockaddr_in);
        }
        return n;
    }
    return oRecvfrom1(s, buf, len, flags, from, fromlen);
}

int WSAAPI hkSelect(int nfds, fd_set* readfds, fd_set* writefds, fd_set* exceptfds, const timeval* timeout) {
    SOCKET gs = g_gameSocket;
    if (readfds && gs != INVALID_SOCKET && FD_ISSET(gs, readfds)) {
        bool pending;
        {
            std::lock_guard<std::mutex> lock(g_queueLock);
            pending = !g_queue.empty();
        }
        if (pending) {
            FD_ZERO(readfds);
            FD_SET(gs, readfds);
            if (writefds) FD_ZERO(writefds);
            if (exceptfds) FD_ZERO(exceptfds);
            return 1;
        }
        if (steam::Ready() && timeout && (timeout->tv_sec > 0 || timeout->tv_usec > 2000)) {
            // Keep waits short so Steam packets are picked up quickly.
            timeval shortWait{0, 2000};
            return oSelect(nfds, readfds, writefds, exceptfds, &shortWait);
        }
    }
    return oSelect(nfds, readfds, writefds, exceptfds, timeout);
}

int WSAAPI hkBind(SOCKET s, const sockaddr* addr, int namelen) {
    int r = oBind(s, addr, namelen);
    if (r != 0 || !addr || addr->sa_family != AF_INET) return r;
    int type = 0, tl = sizeof(type);
    if (getsockopt(s, SOL_SOCKET, SO_TYPE, reinterpret_cast<char*>(&type), &tl) != 0 || type != SOCK_DGRAM) return r;
    sockaddr_in local{};
    int ll = sizeof(local);
    if (getsockname(s, reinterpret_cast<sockaddr*>(&local), &ll) != 0) return r;
    // The game's network socket is bound to an explicit port (net_port, 28960 and up);
    // helper sockets bind to port 0. Prefer the explicit one.
    bool explicitPort = reinterpret_cast<const sockaddr_in*>(addr)->sin_port != 0;
    if (explicitPort || g_gameSocket == INVALID_SOCKET) {
        g_gameSocket = s;
        g_gamePort = ntohs(local.sin_port);
        util::Log(L"mod", "net: spelsocket op poort " + std::to_string(g_gamePort.load()) +
                              (explicitPort ? " (net_port)" : " (tijdelijk)"));
    }
    return r;
}

int WSAAPI hkWSAAsyncSelect(SOCKET s, HWND wnd, u_int msg, long events) {
    if (events & FD_READ) {
        g_notifySocket = s;
        g_notifyWnd = wnd;
        g_notifyMsg = msg;
    }
    return oWSAAsyncSelect(s, wnd, msg, events);
}

}  // namespace

bool Install() {
    bool ok = MH_CreateHookApi(L"ws2_32", "sendto", reinterpret_cast<LPVOID>(&hkSendto),
                               reinterpret_cast<LPVOID*>(&oSendto)) == MH_OK;
    ok &= MH_CreateHookApi(L"ws2_32", "recvfrom", reinterpret_cast<LPVOID>(&hkRecvfrom),
                           reinterpret_cast<LPVOID*>(&oRecvfrom)) == MH_OK;
    ok &= MH_CreateHookApi(L"ws2_32", "select", reinterpret_cast<LPVOID>(&hkSelect),
                           reinterpret_cast<LPVOID*>(&oSelect)) == MH_OK;
    ok &= MH_CreateHookApi(L"ws2_32", "bind", reinterpret_cast<LPVOID>(&hkBind), reinterpret_cast<LPVOID*>(&oBind)) ==
          MH_OK;
    ok &= MH_CreateHookApi(L"ws2_32", "WSAAsyncSelect", reinterpret_cast<LPVOID>(&hkWSAAsyncSelect),
                           reinterpret_cast<LPVOID*>(&oWSAAsyncSelect)) == MH_OK;
    if (!ok) util::Log(L"mod", "net: winsock-hooks deels mislukt");
    // iw3mp.exe imports WSOCK32. Most of its functions forward to WS2_32 (and so hit the hooks
    // above); recvfrom is its own function on current Windows, so it gets a hook of its own.
    HMODULE ws1 = LoadLibraryW(L"wsock32.dll");
    HMODULE ws2 = GetModuleHandleW(L"ws2_32.dll");
    const char* names[] = {"sendto", "recvfrom", "select", "bind", "WSAAsyncSelect"};
    for (const char* n : names) {
        FARPROC a = ws1 ? GetProcAddress(ws1, n) : nullptr;
        if (!a || a == GetProcAddress(ws2, n)) continue;
        if (std::strcmp(n, "recvfrom") == 0) {
            bool h = MH_CreateHook(reinterpret_cast<LPVOID>(a), reinterpret_cast<LPVOID>(&hkRecvfrom1),
                                   reinterpret_cast<LPVOID*>(&oRecvfrom1)) == MH_OK;
            util::Log(L"mod", std::string("net: eigen hook op wsock32!recvfrom ") + (h ? "ok" : "MISLUKT"));
        } else {
            util::Log(L"mod", std::string("net: wsock32!") + n + " wordt niet doorgestuurd en is niet gehookt");
        }
    }
    return ok;
}

bool InGame() {
    DWORD now = GetTickCount();
    return now - g_lastRemoteTraffic < 2000 || now - g_lastHostingSeen < 7000;
}

uint16_t GamePort() { return g_gamePort; }

uint32_t VirtualIpFor(uint64_t steamId) {
    std::lock_guard<std::mutex> lock(g_mapLock);
    auto it = g_ipBySteam.find(steamId);
    if (it != g_ipBySteam.end()) return it->second;
    uint32_t ip;
    do {
        ip = kVirtualNet | (g_nextHostPart++ & 0xFFFF);
    } while ((ip & 0xFF) == 0xFF || (ip & 0xFF) == 0 || g_steamByIp.count(ip));
    g_ipBySteam[steamId] = ip;
    g_steamByIp[ip] = steamId;
    return ip;
}

std::string VirtualAddress(uint64_t steamId, uint16_t port) {
    uint32_t ip = VirtualIpFor(steamId);
    return std::to_string(ip >> 24) + "." + std::to_string((ip >> 16) & 0xFF) + "." + std::to_string((ip >> 8) & 0xFF) +
           "." + std::to_string(ip & 0xFF) + ":" + std::to_string(port);
}

void Pin(uint32_t ip, uint64_t steamId) {
    if (!IsVirtual(ip) || !steamId) return;
    std::lock_guard<std::mutex> lock(g_mapLock);
    auto old = g_steamByIp.find(ip);
    if (old != g_steamByIp.end()) g_ipBySteam.erase(old->second);
    auto prev = g_ipBySteam.find(steamId);
    if (prev != g_ipBySteam.end()) g_steamByIp.erase(prev->second);
    g_ipBySteam[steamId] = ip;
    g_steamByIp[ip] = steamId;
}

void Deliver(uint64_t fromSteamId, uint16_t srcPort, uint16_t dstPort, const uint8_t* data, size_t size) {
    if (g_gameSocket == INVALID_SOCKET || dstPort != g_gamePort) return;
    Packet p{VirtualIpFor(fromSteamId), srcPort, std::vector<uint8_t>(data, data + size)};
    std::lock_guard<std::mutex> lock(g_queueLock);
    if (g_queue.size() < 4096) g_queue.push_back(std::move(p));
    // Games that wait for FD_READ window messages need a nudge for packets they did not get from the OS.
    if (g_notifyWnd && g_notifySocket == g_gameSocket)
        PostMessageW(g_notifyWnd, g_notifyMsg, static_cast<WPARAM>(g_notifySocket.load()), FD_READ);
}

void SetSteamHosts(const std::vector<Host>& hosts) {
    std::lock_guard<std::mutex> lock(g_hostLock);
    g_hosts = hosts;
}

bool QueryLocalServer(std::vector<std::pair<std::string, std::string>>* info) {
    uint16_t port = g_gamePort;
    if (!port || !oSendto) return false;
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) return false;
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_port = htons(port);
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    static const char kQuery[] = "\xff\xff\xff\xffgetinfo cod4online";
    oSendto(s, kQuery, sizeof(kQuery) - 1, 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv{0, 300000};
    bool ok = false;
    if (oSelect(0, &fds, nullptr, nullptr, &tv) == 1) {
        char buf[2048];
        int n = oRecvfrom(s, buf, sizeof(buf) - 1, 0, nullptr, nullptr);
        const char kHead[] = "\xff\xff\xff\xffinfoResponse\n";
        if (n > static_cast<int>(sizeof(kHead) - 1) && std::memcmp(buf, kHead, sizeof(kHead) - 1) == 0) {
            buf[n] = 0;
            std::string body(buf + sizeof(kHead) - 1);
            // "\key\value\key\value..."
            size_t pos = 0;
            while (pos < body.size() && body[pos] == '\\') {
                size_t k = body.find('\\', pos + 1);
                if (k == std::string::npos) break;
                size_t v = body.find('\\', k + 1);
                std::string key = body.substr(pos + 1, k - pos - 1);
                std::string val = body.substr(k + 1, v == std::string::npos ? std::string::npos : v - k - 1);
                info->emplace_back(key, val);
                if (v == std::string::npos) break;
                pos = v;
            }
            ok = true;
            g_lastHostingSeen = GetTickCount();
        }
    }
    closesocket(s);
    return ok;
}

}  // namespace net
