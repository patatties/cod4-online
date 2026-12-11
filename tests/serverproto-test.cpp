// Tests for the server browser's packet parsing and saved lists. Native build:
//   g++ -std=c++17 -I src tests/serverproto-test.cpp src/launcher/serverproto.cpp -o /tmp/t && /tmp/t
#include <cstdio>
#include <string>

#include "launcher/serverproto.h"

using namespace serverproto;

static int failures = 0;
#define CHECK(c)                                                    \
    do {                                                            \
        if (!(c)) {                                                 \
            std::printf("FOUT regel %d: %s\n", __LINE__, #c);       \
            ++failures;                                             \
        }                                                           \
    } while (0)

int main() {
    // Master list with a '\\' (0x5C) byte inside an address, then EOT.
    std::string pkt("\xff\xff\xff\xffgetserversResponse\n", 24);
    pkt += std::string("\\\x01\x02\x03\x04\x70\xe0", 7);
    pkt += std::string("\\\x5c\x5c\x10\x01\x70\xe1", 7);
    pkt += std::string("\\EOT\0\0\0", 7);
    bool done = false;
    auto list = ParseGetServers(pkt, &done);
    CHECK(done);
    CHECK(list.size() == 2);
    CHECK(FormatAddress(list[0].first, list[0].second) == "1.2.3.4:28896");
    CHECK(FormatAddress(list[1].first, list[1].second) == "92.92.16.1:28897");
    CHECK(ParseGetServers("\xff\xff\xff\xffinfoResponse\n", &done).empty());

    std::map<std::string, std::string> info;
    CHECK(ParseInfoResponse(std::string("\xff\xff\xff\xffinfoResponse\n\\hostname\\^1Red ^7Server \\mapname\\mp_crash"
                                        "\\clients\\5\\sv_maxclients\\18\\gametype\\war\\pswrd\\1\\hc\\0\n"),
                            &info));
    Server s;
    ApplyInfo(info, &s);
    CHECK(s.name == "Red Server");
    CHECK(s.map == "mp_crash" && s.clients == 5 && s.maxClients == 18 && s.password && !s.hardcore);
    CHECK(MapLabel("mp_crash") == "Crash" && GameTypeLabel("sd") == "Search and Destroy" && MapLabel("x") == "x");

    std::string host;
    uint16_t port = 0;
    CHECK(ParseAddress(" /connect 1.2.3.4:28961 ", &host, &port) && host == "1.2.3.4" && port == 28961);
    CHECK(ParseAddress("play.example.org", &host, &port) && host == "play.example.org" && port == 28960);
    CHECK(!ParseAddress("1.2.3.4:99999", &host, &port));
    CHECK(!ParseAddress("a b", &host, &port));

    CHECK(IsPrivateAddress("192.168.1.5:28960") && IsPrivateAddress("172.20.0.1") && !IsPrivateAddress("8.8.8.8:1"));
    CHECK(!IsPrivateAddress("172.32.0.1") && !IsPrivateAddress("steam:123"));

    std::vector<Saved> fav = ParseSaved("# x\n1.2.3.4:28960\tEen\t100\r\nsteam:76561\tTwee\t200\n1.2.3.4:28960\tdubbel\t1\n");
    CHECK(fav.size() == 2 && fav[0].name == "Een" && fav[1].time == 200);
    Touch(&fav, {"steam:76561", "", 300}, 10);
    CHECK(fav[0].key == "steam:76561" && fav[0].name == "Twee" && fav[0].time == 300 && fav.size() == 2);
    Touch(&fav, {"9.9.9.9:1", "Tab\there", 1}, 2);
    CHECK(fav.size() == 2 && fav[0].key == "9.9.9.9:1");
    auto again = ParseSaved(FormatSaved(fav));
    CHECK(again.size() == 2 && again[0].name == "Tab here");
    Remove(&again, "9.9.9.9:1");
    CHECK(again.size() == 1 && !Contains(again, "9.9.9.9:1"));

    std::printf(failures ? "%d test(s) mislukt\n" : "alle tests geslaagd\n", failures);
    return failures ? 1 : 0;
}
