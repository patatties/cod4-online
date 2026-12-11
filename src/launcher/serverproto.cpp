#include "serverproto.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace serverproto {

std::vector<std::pair<uint32_t, uint16_t>> ParseGetServers(const std::string& packet, bool* done) {
    std::vector<std::pair<uint32_t, uint16_t>> out;
    if (done) *done = false;
    static const char kHead[] = "\xff\xff\xff\xffgetserversResponse";
    const size_t headLen = sizeof(kHead) - 1;
    if (packet.size() < headLen || packet.compare(0, headLen, kHead) != 0) return out;
    size_t p = packet.find('\\', headLen);
    while (p != std::string::npos && p < packet.size()) {
        if (packet.compare(p + 1, 3, "EOT") == 0) {
            if (done) *done = true;
            break;
        }
        if (p + 7 > packet.size()) break;
        const auto* b = reinterpret_cast<const unsigned char*>(packet.data() + p + 1);
        uint32_t ip = (uint32_t(b[0]) << 24) | (uint32_t(b[1]) << 16) | (uint32_t(b[2]) << 8) | b[3];
        uint16_t port = static_cast<uint16_t>((b[4] << 8) | b[5]);
        if (ip != 0 && port != 0) out.emplace_back(ip, port);
        p += 7;
        if (p < packet.size() && packet[p] != '\\') break;  // malformed
    }
    return out;
}

bool ParseInfoResponse(const std::string& packet, std::map<std::string, std::string>* info) {
    static const char kHead[] = "\xff\xff\xff\xffinfoResponse";
    const size_t headLen = sizeof(kHead) - 1;
    if (packet.size() < headLen || packet.compare(0, headLen, kHead) != 0) return false;
    size_t pos = packet.find('\\', headLen);
    while (pos != std::string::npos && pos < packet.size()) {
        size_t k = packet.find('\\', pos + 1);
        if (k == std::string::npos) break;
        size_t v = packet.find('\\', k + 1);
        std::string key = packet.substr(pos + 1, k - pos - 1);
        std::string val = packet.substr(k + 1, v == std::string::npos ? std::string::npos : v - k - 1);
        while (!val.empty() && (val.back() == '\n' || val.back() == '\0')) val.pop_back();
        (*info)[key] = val;
        pos = v;
    }
    return true;
}

namespace {
std::string Get(const std::map<std::string, std::string>& m, const char* k) {
    auto it = m.find(k);
    return it == m.end() ? std::string() : it->second;
}
}  // namespace

void ApplyInfo(const std::map<std::string, std::string>& info, Server* s) {
    s->name = StripColors(Get(info, "hostname"));
    s->map = Get(info, "mapname");
    s->gametype = Get(info, "gametype");
    s->mod = Get(info, "fs_game");
    std::string cl = Get(info, "clients");
    s->clients = cl.empty() ? 0 : std::atoi(cl.c_str());
    s->maxClients = std::atoi(Get(info, "sv_maxclients").c_str());
    s->password = Get(info, "pswrd") == "1";
    s->hardcore = Get(info, "hc") == "1";
    s->responded = true;
}

std::string StripColors(const std::string& text) {
    std::string out;
    for (size_t i = 0; i < text.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(text[i]);
        if (c == '^' && i + 1 < text.size() && text[i + 1] >= '0' && text[i + 1] <= '9') {
            ++i;
            continue;
        }
        if (c < 32) continue;
        out.push_back(static_cast<char>(c));
    }
    size_t a = out.find_first_not_of(' ');
    if (a == std::string::npos) return {};
    return out.substr(a, out.find_last_not_of(' ') - a + 1);
}

bool ParseAddress(const std::string& textIn, std::string* host, uint16_t* port) {
    std::string t = textIn;
    auto trim = [](std::string& s) {
        size_t a = s.find_first_not_of(" \t\r\n");
        if (a == std::string::npos) {
            s.clear();
            return;
        }
        s = s.substr(a, s.find_last_not_of(" \t\r\n") - a + 1);
    };
    trim(t);
    if (!t.empty() && (t[0] == '/' || t[0] == '\\')) t.erase(0, 1);
    if (t.compare(0, 8, "connect ") == 0) t.erase(0, 8);
    trim(t);
    if (t.empty() || t.find_first_of(" \t\"") != std::string::npos) return false;
    *port = 28960;
    size_t colon = t.rfind(':');
    if (colon != std::string::npos) {
        std::string p = t.substr(colon + 1);
        if (p.empty() || p.size() > 5 || p.find_first_not_of("0123456789") != std::string::npos) return false;
        long v = std::atol(p.c_str());
        if (v <= 0 || v > 65535) return false;
        *port = static_cast<uint16_t>(v);
        t = t.substr(0, colon);
    }
    if (t.empty()) return false;
    for (char c : t)
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '-'))
            return false;
    *host = t;
    return true;
}

std::string FormatAddress(uint32_t ip, uint16_t port) {
    return std::to_string(ip >> 24) + "." + std::to_string((ip >> 16) & 0xFF) + "." + std::to_string((ip >> 8) & 0xFF) +
           "." + std::to_string(ip & 0xFF) + ":" + std::to_string(port);
}

bool IsPrivateAddress(const std::string& address) {
    unsigned a = 0, b = 0, c = 0, d = 0;
    char tail = 0;
    if (std::sscanf(address.c_str(), "%u.%u.%u.%u%c", &a, &b, &c, &d, &tail) < 4) return false;
    if (tail && tail != ':') return false;
    return a == 10 || a == 127 || (a == 172 && b >= 16 && b <= 31) || (a == 192 && b == 168) || (a == 169 && b == 254);
}

const std::vector<Choice>& Maps() {
    static const std::vector<Choice> maps = {
        {"mp_convoy", "Ambush"},       {"mp_backlot", "Backlot"},       {"mp_bloc", "Bloc"},
        {"mp_bog", "Bog"},             {"mp_broadcast", "Broadcast"},   {"mp_carentan", "Chinatown"},
        {"mp_countdown", "Countdown"}, {"mp_crash", "Crash"},           {"mp_creek", "Creek"},
        {"mp_crossfire", "Crossfire"}, {"mp_citystreets", "District"},  {"mp_farm", "Downpour"},
        {"mp_killhouse", "Killhouse"}, {"mp_overgrown", "Overgrown"},   {"mp_pipeline", "Pipeline"},
        {"mp_shipment", "Shipment"},   {"mp_showdown", "Showdown"},     {"mp_strike", "Strike"},
        {"mp_vacant", "Vacant"},       {"mp_cargoship", "Wet Work"},    {"mp_crash_snow", "Winter Crash"},
    };
    return maps;
}

const std::vector<Choice>& GameTypes() {
    static const std::vector<Choice> types = {
        {"war", "Team Deathmatch"}, {"dm", "Free-for-all"}, {"dom", "Domination"},
        {"sd", "Search and Destroy"}, {"sab", "Sabotage"},  {"koth", "Headquarters"},
    };
    return types;
}

std::string MapLabel(const std::string& id) {
    for (const Choice& c : Maps())
        if (id == c.id) return c.label;
    return id;
}

std::string GameTypeLabel(const std::string& id) {
    for (const Choice& c : GameTypes())
        if (id == c.id) return c.label;
    return id;
}

std::vector<Saved> ParseSaved(const std::string& text) {
    std::vector<Saved> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        Saved s;
        size_t t1 = line.find('\t');
        s.key = line.substr(0, t1);
        if (t1 != std::string::npos) {
            size_t t2 = line.find('\t', t1 + 1);
            s.name = line.substr(t1 + 1, t2 == std::string::npos ? std::string::npos : t2 - t1 - 1);
            if (t2 != std::string::npos) s.time = std::atoll(line.c_str() + t2 + 1);
        }
        if (!s.key.empty() && !Contains(out, s.key)) out.push_back(s);
    }
    return out;
}

std::string FormatSaved(const std::vector<Saved>& list) {
    std::string out = "# cod4-online: adres<TAB>naam<TAB>tijd\n";
    for (const Saved& s : list) {
        std::string name = s.name;
        for (char& c : name)
            if (c == '\t' || c == '\n' || c == '\r') c = ' ';
        out += s.key + "\t" + name + "\t" + std::to_string(s.time) + "\n";
    }
    return out;
}

void Touch(std::vector<Saved>* list, const Saved& entry, size_t max) {
    Saved e = entry;
    for (const Saved& s : *list)
        if (s.key == e.key && e.name.empty()) e.name = s.name;
    Remove(list, e.key);
    list->insert(list->begin(), e);
    if (list->size() > max) list->resize(max);
}

bool Contains(const std::vector<Saved>& list, const std::string& key) {
    for (const Saved& s : list)
        if (s.key == key) return true;
    return false;
}

void Remove(std::vector<Saved>* list, const std::string& key) {
    for (size_t i = 0; i < list->size();) {
        if ((*list)[i].key == key)
            list->erase(list->begin() + static_cast<long>(i));
        else
            ++i;
    }
}

}  // namespace serverproto
