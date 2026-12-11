#include "browser.h"

#include <winsock2.h>
#include <ws2tcpip.h>

#include <algorithm>
#include <deque>
#include <map>
#include <thread>

#include "../common/util.h"
#include "serverproto.h"

namespace browser {
namespace {

using serverproto::Server;

struct Job {
    Kind kind;
    std::vector<std::string> list;
    unsigned id;
    HWND target;
    UINT serverMsg, statusMsg;
    std::shared_ptr<std::atomic<bool>> cancel, running;
};

// Milliseconds with sub-tick precision (GetTickCount steps in 15.6 ms, which shows near servers as 0).
double NowMs() {
    static LARGE_INTEGER freq = [] {
        LARGE_INTEGER f;
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER c;
    QueryPerformanceCounter(&c);
    return static_cast<double>(c.QuadPart) * 1000.0 / static_cast<double>(freq.QuadPart);
}

uint64_t AddrKey(uint32_t ip, uint16_t port) { return (static_cast<uint64_t>(ip) << 16) | port; }

bool Resolve(const std::string& host, uint32_t* ip) {
    addrinfo hints{}, *res = nullptr;
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_DGRAM;
    if (getaddrinfo(host.c_str(), nullptr, &hints, &res) != 0 || !res) return false;
    *ip = ntohl(reinterpret_cast<sockaddr_in*>(res->ai_addr)->sin_addr.s_addr);
    freeaddrinfo(res);
    return true;
}

void SendTo(SOCKET s, uint32_t ip, uint16_t port, const std::string& data) {
    sockaddr_in to{};
    to.sin_family = AF_INET;
    to.sin_addr.s_addr = htonl(ip);
    to.sin_port = htons(port);
    sendto(s, data.data(), static_cast<int>(data.size()), 0, reinterpret_cast<sockaddr*>(&to), sizeof(to));
}

// Waits up to ms for one packet. false on timeout.
bool Receive(SOCKET s, int ms, std::string* data, uint32_t* ip, uint16_t* port) {
    fd_set fds;
    FD_ZERO(&fds);
    FD_SET(s, &fds);
    timeval tv{ms / 1000, (ms % 1000) * 1000};
    if (select(0, &fds, nullptr, nullptr, &tv) != 1) return false;
    char buf[16384];
    sockaddr_in from{};
    int fl = sizeof(from);
    int n = recvfrom(s, buf, sizeof(buf), 0, reinterpret_cast<sockaddr*>(&from), &fl);
    if (n <= 0) return n == SOCKET_ERROR && WSAGetLastError() == WSAECONNRESET;  // ICMP: just go on
    data->assign(buf, static_cast<size_t>(n));
    *ip = ntohl(from.sin_addr.s_addr);
    *port = ntohs(from.sin_port);
    return true;
}

void Post(const Job& job, UINT msg, LPARAM payload, bool isServer) {
    if (!PostMessageW(job.target, msg, job.id, payload)) {
        if (isServer)
            delete reinterpret_cast<Server*>(payload);
        else
            delete reinterpret_cast<std::string*>(payload);
    }
}

const std::string kGetInfo = std::string("\xff\xff\xff\xffgetinfo cod4online");

void RunJob(Job job) {
    SOCKET s = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (s == INVALID_SOCKET) {
        Post(job, job.statusMsg, reinterpret_cast<LPARAM>(new std::string("network not available")), false);
        *job.running = false;
        return;
    }
    sockaddr_in any{};
    any.sin_family = AF_INET;
    bind(s, reinterpret_cast<sockaddr*>(&any), sizeof(any));
    BOOL on = TRUE;
    if (job.kind == Kind::Lan) setsockopt(s, SOL_SOCKET, SO_BROADCAST, reinterpret_cast<char*>(&on), sizeof(on));
    int big = 1 << 20;
    setsockopt(s, SOL_SOCKET, SO_RCVBUF, reinterpret_cast<char*>(&big), sizeof(big));

    struct Target {
        uint32_t ip;
        uint16_t port;
        unsigned sources;
        std::string key;
    };
    std::deque<Target> queue;
    std::map<uint64_t, Target> known;   // every address we will ask (dedupe)
    std::map<uint64_t, double> sentAt;   // waiting for an answer
    std::string status;
    int masterFailures = 0;

    if (job.kind == Kind::Internet) {
        std::map<uint64_t, unsigned> masters;  // address -> source tag
        for (const std::string& m : job.list) {
            std::string host;
            uint16_t port;
            uint32_t ip;
            if (!serverproto::ParseAddress(m, &host, &port) || !Resolve(host, &ip)) {
                util::Log(L"launcher", "masterserver onbereikbaar: " + m);
                ++masterFailures;
                continue;
            }
            masters[AddrKey(ip, port)] =
                serverproto::kInternet | (m.find("cod4x") != std::string::npos ? unsigned(serverproto::kCod4xMaster) : 0u);
            SendTo(s, ip, port, std::string("\xff\xff\xff\xffgetservers 6 full empty"));
        }
        std::map<uint64_t, bool> finished;
        DWORD start = GetTickCount();
        while (!*job.cancel && GetTickCount() - start < 4000 && finished.size() < masters.size()) {
            std::string data;
            uint32_t ip;
            uint16_t port;
            if (!Receive(s, 100, &data, &ip, &port) || data.empty()) continue;
            auto m = masters.find(AddrKey(ip, port));
            if (m == masters.end()) continue;
            bool done = false;
            for (const auto& a : serverproto::ParseGetServers(data, &done)) {
                uint64_t k = AddrKey(a.first, a.second);
                auto it = known.find(k);
                if (it != known.end()) {
                    it->second.sources |= m->second;
                    continue;
                }
                Target t{a.first, a.second, m->second, serverproto::FormatAddress(a.first, a.second)};
                known[k] = t;
            }
            if (done) finished[m->first] = true;
        }
        for (const auto& kv : known) queue.push_back(kv.second);
        if (masters.empty()) status = "master servers unreachable (no internet?)";
        util::Log(L"launcher", "serverlijst: " + std::to_string(known.size()) + " adressen van " +
                                   std::to_string(masters.size()) + " masterserver(s)");
    } else if (job.kind == Kind::Query) {
        for (const std::string& a : job.list) {
            std::string host;
            uint16_t port;
            uint32_t ip;
            if (!serverproto::ParseAddress(a, &host, &port) || !Resolve(host, &ip)) continue;
            uint64_t k = AddrKey(ip, port);
            if (known.count(k)) continue;
            Target t{ip, port, 0, a};
            known[k] = t;
            queue.push_back(t);
        }
    }

    // Ask every server for its info, about 800 per second, and time the answers.
    int answers = 0;
    DWORD lastSend = 0, lastBroadcast = 0, idleSince = GetTickCount();
    int broadcasts = 0;
    for (;;) {
        if (*job.cancel) break;
        DWORD now = GetTickCount();
        if (job.kind == Kind::Lan && broadcasts < 3 && now - lastBroadcast > 400) {
            lastBroadcast = now;
            ++broadcasts;
            for (uint16_t p = 28960; p <= 28963; ++p) SendTo(s, INADDR_BROADCAST, p, kGetInfo);
            idleSince = now;
        }
        if (!queue.empty() && now - lastSend >= 25) {
            lastSend = now;
            for (int i = 0; i < 20 && !queue.empty(); ++i) {
                const Target& t = queue.front();
                sentAt[AddrKey(t.ip, t.port)] = NowMs();
                SendTo(s, t.ip, t.port, kGetInfo);
                queue.pop_front();
            }
            idleSince = now;
        }
        if (queue.empty() && now - idleSince > (job.kind == Kind::Lan ? 1200u : 2000u)) break;
        std::string data;
        uint32_t ip;
        uint16_t port;
        if (!Receive(s, 10, &data, &ip, &port) || data.empty()) continue;
        std::map<std::string, std::string> info;
        if (!serverproto::ParseInfoResponse(data, &info)) continue;
        uint64_t k = AddrKey(ip, port);
        auto* row = new Server;
        auto sent = sentAt.find(k);
        if (job.kind == Kind::Lan) {
            row->ping = static_cast<int>(GetTickCount() - lastBroadcast);
            row->sources = serverproto::kLan;
            row->key = serverproto::FormatAddress(ip, port);
        } else {
            if (sent == sentAt.end()) {
                delete row;
                continue;
            }
            row->ping = std::max(1, static_cast<int>(NowMs() - sent->second + 0.5));
            sentAt.erase(sent);
            auto t = known.find(k);
            row->sources = t != known.end() ? t->second.sources : 0;
            row->key = t != known.end() ? t->second.key : serverproto::FormatAddress(ip, port);
        }
        row->address = serverproto::FormatAddress(ip, port);
        serverproto::ApplyInfo(info, row);
        ++answers;
        Post(job, job.serverMsg, reinterpret_cast<LPARAM>(row), true);
    }
    closesocket(s);
    if (!*job.cancel) {
        if (status.empty()) {
            status = std::to_string(answers) + (answers == 1 ? " server" : " servers");
            if (job.kind == Kind::Internet) status += " (of " + std::to_string(known.size()) + " listed)";
            if (masterFailures) status += ", " + std::to_string(masterFailures) + " master server(s) unreachable";
        }
        Post(job, job.statusMsg, reinterpret_cast<LPARAM>(new std::string(status)), false);
    }
    *job.running = false;
}

}  // namespace

Engine::Engine(HWND target, UINT serverMsg, UINT statusMsg) : target_(target), serverMsg_(serverMsg), statusMsg_(statusMsg) {
    WSADATA wsa;
    WSAStartup(MAKEWORD(2, 2), &wsa);
}

Engine::~Engine() {
    for (auto& c : cancel_)
        if (c) *c = true;
}

unsigned Engine::Start(Kind kind, const std::vector<std::string>& list) {
    int i = static_cast<int>(kind);
    if (cancel_[i]) *cancel_[i] = true;
    cancel_[i] = std::make_shared<std::atomic<bool>>(false);
    running_[i] = std::make_shared<std::atomic<bool>>(true);
    Job job{kind, list, nextId_++, target_, serverMsg_, statusMsg_, cancel_[i], running_[i]};
    std::thread(RunJob, job).detach();
    return job.id;
}

unsigned Engine::Internet(const std::vector<std::string>& masters) { return Start(Kind::Internet, masters); }
unsigned Engine::Lan() { return Start(Kind::Lan, {}); }
unsigned Engine::Query(const std::vector<std::string>& addresses) { return Start(Kind::Query, addresses); }

bool Engine::Busy(Kind kind) const {
    int i = static_cast<int>(kind);
    return running_[i] && *running_[i];
}

}  // namespace browser
