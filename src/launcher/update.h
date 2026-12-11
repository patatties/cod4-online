#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace update {

struct ManifestFile {
    std::string sha256;
    uint64_t size = 0;
    std::string path;
    std::string asset;
};

struct LauncherAsset {
    std::string version;
    std::string sha256;
    uint64_t size = 0;
    std::string asset;
};

// The official CoD4x client DLL, pinned by version and SHA-256 in our manifest and downloaded
// from the CoD4x project's own GitHub releases (never redistributed by us).
struct Cod4xAsset {
    std::string version;
    std::string sha256;
    uint64_t size = 0;
    std::string name;  // e.g. cod4x_021.dll
    std::string path;  // /callofduty4x/CoD4x_Client_pub/releases/download/...
};

struct Manifest {
    bool ok = false;
    std::string version;
    std::vector<ManifestFile> files;
    LauncherAsset launcher;
    std::string feedbackUrl;
    Cod4xAsset cod4x;
};

// Reads mod-manifest.txt of the latest GitHub release. Every network step times out after a
// few seconds; false means offline or no release.
bool FetchManifest(Manifest* m);

enum class SelfResult { NotNeeded, Restarting, Failed };

// Replaces this exe with the release's launcher when its version differs, gives it the icon of
// iconSource and starts it with the same command line. Restarting means: exit now.
SelfResult SelfUpdate(const Manifest& m, const std::wstring& iconSource, const std::string& currentVersion);

// Removes "<exe>.old" left by a self-update.
void CleanupOldLauncher();

// Makes sure My Games\cod4x holds the pinned CoD4x DLL. Returns a short status line.
std::string ApplyCod4x(const Manifest& m, const std::wstring& myGames);

// The CoD4x DLL to load, only when its SHA-256 still matches the pinned one; empty otherwise.
std::wstring VerifiedCod4x(const std::wstring& myGames, std::string* version);

// Appends changed mod files to the .dat (all or nothing). Returns a short status line.
std::string ApplyMod(const Manifest& m, const std::wstring& datPath, const std::wstring& myGames);

}  // namespace update
