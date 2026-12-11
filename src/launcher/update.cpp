// Incremental mod updates from the GitHub releases of patatties/cod4-online.
//
// Each release carries "mod-manifest.txt" plus the mod files as assets. Only mod files
// are ever published; game files never leave the user's own .dat.
//
// mod-manifest.txt:
//   version <x.y.z>
//   file <sha256-hex> <size> <path-in-dat> <asset-name>
#include "update.h"

#include <windows.h>
#include <bcrypt.h>
#include <winhttp.h>

#include <cstdio>
#include <sstream>
#include <vector>

#include "../common/dat.h"
#include "../common/util.h"
#include "pack.h"

namespace update {
namespace {

const wchar_t kHost[] = L"github.com";
const wchar_t kManifestPath[] = L"/patatties/cod4-online/releases/latest/download/mod-manifest.txt";
const wchar_t kAssetPrefix[] = L"/patatties/cod4-online/releases/latest/download/";
constexpr DWORD kTimeoutMs = 3000;

bool HttpGet(const std::wstring& path, std::string* body, size_t maxBytes) {
    HINTERNET session = WinHttpOpen(L"cod4-online-updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        session = WinHttpOpen(L"cod4-online-updater", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
        if (!session) return false;
    }
    WinHttpSetTimeouts(session, kTimeoutMs, kTimeoutMs, kTimeoutMs, kTimeoutMs * 10);
    bool ok = false;
    HINTERNET conn = WinHttpConnect(session, kHost, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER,
                                              WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                         : nullptr;
    if (req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD status = 0, len = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &len, WINHTTP_NO_HEADER_INDEX);
        if (status == 200) {
            ok = true;
            for (;;) {
                DWORD avail = 0;
                if (!WinHttpQueryDataAvailable(req, &avail)) { ok = false; break; }
                if (avail == 0) break;
                size_t old = body->size();
                if (old + avail > maxBytes) { ok = false; break; }
                body->resize(old + avail);
                DWORD got = 0;
                if (!WinHttpReadData(req, body->data() + old, avail, &got)) { ok = false; break; }
                body->resize(old + got);
            }
        }
    }
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return ok;
}

std::string Sha256Hex(const void* data, size_t size) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    unsigned char digest[32] = {};
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0) return {};
    if (BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0) {
        BCryptHashData(hash, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size), 0);
        BCryptFinishHash(hash, digest, sizeof(digest), 0);
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    char hex[65];
    for (int i = 0; i < 32; ++i) std::snprintf(hex + i * 2, 3, "%02x", digest[i]);
    return std::string(hex, 64);
}

std::string DatEntryHash(const std::wstring& datPath, const dat::Entry& e) {
    if (e.size > 256ull * 1024 * 1024) return {};
    HANDLE h = CreateFileW(datPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    std::vector<char> buf(static_cast<size_t>(e.size));
    OVERLAPPED ov{};
    ov.Offset = static_cast<DWORD>(e.offset);
    ov.OffsetHigh = static_cast<DWORD>(e.offset >> 32);
    DWORD got = 0;
    bool ok = buf.empty() || (ReadFile(h, buf.data(), static_cast<DWORD>(buf.size()), &got, &ov) && got == buf.size());
    CloseHandle(h);
    return ok ? Sha256Hex(buf.data(), buf.size()) : std::string();
}

struct ManifestFile {
    std::string sha256;
    uint64_t size = 0;
    std::string path;
    std::string asset;
};

bool SafeAssetName(const std::string& s) {
    if (s.empty() || s.size() > 128) return false;
    for (char c : s)
        if (!(isalnum(static_cast<unsigned char>(c)) || c == '.' || c == '-' || c == '_')) return false;
    return true;
}

}  // namespace

void CheckAndApply(const std::wstring& datPath, const std::wstring& myGames) {
    std::string manifest;
    if (!HttpGet(kManifestPath, &manifest, 64 * 1024)) {
        util::Log(L"update", "geen update-informatie (offline of geen release)");
        return;
    }
    std::istringstream in(manifest);
    std::string line, version;
    std::vector<ManifestFile> files;
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        std::istringstream ls(line);
        std::string kind;
        ls >> kind;
        if (kind == "version") {
            ls >> version;
        } else if (kind == "file") {
            ManifestFile f;
            ls >> f.sha256 >> f.size >> f.path >> f.asset;
            f.path = dat::NormalisePath(f.path);
            // Updates may only touch mod files, never game files.
            if (f.sha256.size() == 64 && f.path.rfind("__mod__\\", 0) == 0 && f.path.find("..") == std::string::npos &&
                SafeAssetName(f.asset))
                files.push_back(f);
        }
    }
    dat::Index index;
    if (!index.Load(datPath, nullptr)) return;

    const std::wstring staging = myGames + L"\\update-staging";
    util::CreateDirs(staging);
    std::vector<std::pair<std::string, std::wstring>> toAppend;
    for (const ManifestFile& f : files) {
        const dat::Entry* e = index.Find(f.path);
        if (e && e->size == f.size && DatEntryHash(datPath, *e) == f.sha256) continue;
        std::string body;
        if (!HttpGet(kAssetPrefix + util::Widen(f.asset), &body, 64 * 1024 * 1024) || body.size() != f.size ||
            Sha256Hex(body.data(), body.size()) != f.sha256) {
            util::Log(L"update", "download mislukt of hash klopt niet: " + f.asset + ", update overgeslagen");
            return;  // all or nothing
        }
        std::wstring local = staging + L"\\" + util::Widen(f.asset);
        util::WriteTextFile(local, body);
        toAppend.emplace_back(f.path, local);
    }
    if (toAppend.empty()) {
        util::Log(L"update", "mod is up-to-date (" + version + ")");
        return;
    }
    int rc = AppendToDat(datPath, toAppend);
    util::Log(L"update", rc == 0 ? "bijgewerkt naar " + version : "bijwerken mislukt, code " + std::to_string(rc));
    for (const auto& f : toAppend) DeleteFileW(f.second.c_str());
}

}  // namespace update
