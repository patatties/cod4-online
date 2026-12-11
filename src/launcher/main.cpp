// "CoD4 MW 1.7.exe": starts Call of Duty 4 1.7 multiplayer from the .dat next to it.
//
//   CoD4 MW 1.7.exe [game arguments]          play
//   CoD4 MW 1.7.exe --pack <install> [<mod>]  build "<exe name>.dat" from an install
#include <windows.h>
#include <shellapi.h>

#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "../common/dat.h"
#include "../common/util.h"
#include "pack.h"
#include "update.h"

#ifndef COD4ONLINE_VERSION
#define COD4ONLINE_VERSION "0.0.0-dev"
#endif

namespace {

const wchar_t kTitle[] = L"Call of Duty 4 - Modern Warfare 1.7";

void Fail(const std::wstring& msg) {
    util::Log(L"launcher", "FOUT: " + util::Narrow(msg));
    MessageBoxW(nullptr, msg.c_str(), kTitle, MB_ICONERROR | MB_OK);
}

void AttachOutput() {
    if (!AttachConsole(ATTACH_PARENT_PROCESS)) AllocConsole();
    std::freopen("CONOUT$", "w", stdout);
    std::freopen("CONOUT$", "w", stderr);
}

// Files that stay inside the .dat and are served by the mod's virtual file system.
bool StaysVirtual(const std::string& path) {
    auto ends = [&](const char* suf) {
        size_t n = std::strlen(suf);
        return path.size() >= n && path.compare(path.size() - n, n, suf) == 0;
    };
    return ends(".iwd") || ends(".ff") || ends(".bik");
}

std::wstring CacheTarget(const std::wstring& cacheDir, const std::string& path) {
    const std::string modPrefix = "__mod__\\";
    if (path.rfind(modPrefix, 0) == 0) return cacheDir + L"\\" + util::Widen(path.substr(modPrefix.size()));
    return cacheDir + L"\\" + util::Widen(path);
}

bool ExtractEntry(HANDLE datFile, const dat::Entry& e, const std::wstring& target) {
    util::CreateDirs(util::Parent(target));
    std::wstring tmp = target + L".new";
    HANDLE out = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (out == INVALID_HANDLE_VALUE) return false;
    std::vector<char> buf(1024 * 1024);
    uint64_t left = e.size, off = e.offset;
    bool ok = true;
    while (left > 0 && ok) {
        DWORD chunk = static_cast<DWORD>(left < buf.size() ? left : buf.size());
        OVERLAPPED ov{};
        ov.Offset = static_cast<DWORD>(off);
        ov.OffsetHigh = static_cast<DWORD>(off >> 32);
        DWORD got = 0, written = 0;
        ok = ReadFile(datFile, buf.data(), chunk, &got, &ov) && got == chunk &&
             WriteFile(out, buf.data(), chunk, &written, nullptr) && written == chunk;
        left -= chunk;
        off += chunk;
    }
    CloseHandle(out);
    if (!ok) {
        DeleteFileW(tmp.c_str());
        return false;
    }
    return MoveFileExW(tmp.c_str(), target.c_str(), MOVEFILE_REPLACE_EXISTING) != 0;
}

// Writes executables, DLLs and small files to MyGames\cache, only when they changed.
bool SyncCache(const std::wstring& datPath, const dat::Index& index, const std::wstring& cacheDir) {
    util::CreateDirs(cacheDir);
    const std::wstring stampPath = cacheDir + L"\\.cod4online-cache";
    std::string oldStamp = util::ReadTextFile(stampPath);
    std::string newStamp;

    HANDLE datFile = CreateFileW(datPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
                                 FILE_ATTRIBUTE_NORMAL, nullptr);
    if (datFile == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    for (const dat::Entry& e : index.Entries()) {
        if (StaysVirtual(e.path)) continue;
        char line[64];
        std::snprintf(line, sizeof(line), "|%llu|%llu\n", static_cast<unsigned long long>(e.offset),
                      static_cast<unsigned long long>(e.size));
        std::string key = e.path + line;
        newStamp += key;
        std::wstring target = CacheTarget(cacheDir, e.path);
        if (oldStamp.find(key) != std::string::npos && util::FileExists(target)) continue;
        if (!ExtractEntry(datFile, e, target)) {
            util::Log(L"launcher", "kan niet uitpakken: " + e.path);
            ok = false;
        }
    }
    CloseHandle(datFile);
    if (ok) util::WriteTextFile(stampPath, newStamp);
    return ok;
}

std::wstring QuoteArg(const std::wstring& a) {
    if (!a.empty() && a.find_first_of(L" \t\"") == std::wstring::npos) return a;
    std::wstring out = L"\"";
    for (wchar_t c : a) {
        if (c == L'"') out += L'\\';
        out += c;
    }
    return out + L"\"";
}

int Play(const std::vector<std::wstring>& passArgs) {
    const std::wstring exePath = util::ModulePath(nullptr);
    std::wstring datPath = exePath.substr(0, exePath.find_last_of(L'.')) + L".dat";
    const std::wstring myGames = util::MyGamesDir();
    const std::wstring cacheDir = myGames + L"\\cache";
    util::Log(L"launcher", std::string("start, versie ") + COD4ONLINE_VERSION);

    if (!util::FileExists(datPath)) {
        Fail(L"Het databestand ontbreekt:\n" + datPath +
             L"\n\nZet het .dat-bestand met dezelfde naam naast de .exe.");
        return 1;
    }

    // Mod updates from GitHub land in the .dat before anything is extracted.
    update::CheckAndApply(datPath, myGames);

    dat::Index index;
    std::string err;
    if (!index.Load(datPath, &err)) {
        Fail(L"Het databestand kan niet gelezen worden (" + util::Widen(err) + L"):\n" + datPath);
        return 1;
    }
    if (!index.Find("iw3mp.exe")) {
        Fail(L"In het databestand staat geen iw3mp.exe.");
        return 1;
    }
    if (!SyncCache(datPath, index, cacheDir)) {
        // A running game keeps its files locked; only fail if the game is not there at all.
        if (!util::FileExists(cacheDir + L"\\iw3mp.exe")) {
            Fail(L"Kan de spelbestanden niet klaarzetten in:\n" + cacheDir);
            return 1;
        }
    }

    // The mod DLL (loaded by the game as d3d9.dll) reads this to find the .dat.
    std::string ini = "dat=" + util::Narrow(datPath) + "\nhome=" + util::Narrow(myGames) +
                      "\nlauncher_version=" + COD4ONLINE_VERSION + "\n";
    util::WriteTextFile(cacheDir + L"\\cod4online.ini", ini);

    SetEnvironmentVariableW(L"SteamAppId", L"480");
    SetEnvironmentVariableW(L"SteamGameId", L"480");

    std::wstring gameExe = cacheDir + L"\\iw3mp.exe";
    std::wstring cmd = QuoteArg(gameExe);
    for (const std::wstring& a : passArgs) cmd += L" " + QuoteArg(a);

    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(gameExe.c_str(), cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, cacheDir.c_str(), &si,
                        &pi)) {
        Fail(L"Het spel kan niet gestart worden (fout " + std::to_wstring(GetLastError()) + L").");
        return 1;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    util::Log(L"launcher", "spel gestart");
    return 0;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, PWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    std::vector<std::wstring> args(argv + 1, argv + argc);
    LocalFree(argv);

    if (!args.empty() && args[0] == L"--pack") {
        AttachOutput();
        if (args.size() < 2) {
            std::fprintf(stderr, "Gebruik: --pack <installatiemap> [<modmap>]\n");
            return 2;
        }
        const std::wstring exePath = util::ModulePath(nullptr);
        std::wstring out = exePath.substr(0, exePath.find_last_of(L'.')) + L".dat";
        return PackDat(args[1], args.size() > 2 ? args[2] : L"", out);
    }
    if (!args.empty() && args[0] == L"--version") {
        AttachOutput();
        std::printf("%s\n", COD4ONLINE_VERSION);
        return 0;
    }
    return Play(args);
}
