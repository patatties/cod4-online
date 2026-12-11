#include "cod4x.h"

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"

namespace cod4x {
namespace {

std::wstring g_saveRoot;
std::wstring g_label;
uintptr_t g_base = 0, g_end = 0;

using KnownFolderFn = HRESULT(WINAPI*)(REFKNOWNFOLDERID, DWORD, HANDLE, PWSTR*);
KnownFolderFn oSHGetKnownFolderPath = nullptr;

bool FromCod4x(void* ret) {
    uintptr_t a = reinterpret_cast<uintptr_t>(ret);
    return g_base && a >= g_base && a < g_end;
}

// CoD4x asks for LocalAppData and appends "\CallofDuty4MW"; give it a folder in My Games.
HRESULT WINAPI hkSHGetKnownFolderPath(REFKNOWNFOLDERID id, DWORD flags, HANDLE token, PWSTR* path) {
    if (path && IsEqualGUID(id, FOLDERID_LocalAppData) && FromCod4x(__builtin_return_address(0))) {
        util::CreateDirs(g_saveRoot);
        const size_t bytes = (g_saveRoot.size() + 1) * sizeof(wchar_t);
        *path = static_cast<PWSTR>(CoTaskMemAlloc(bytes));
        if (!*path) return E_OUTOFMEMORY;
        memcpy(*path, g_saveRoot.c_str(), bytes);
        return S_OK;
    }
    return oSHGetKnownFolderPath(id, flags, token, path);
}

}  // namespace

bool Load(const std::wstring& dllPath, const std::wstring& home) {
    if (!util::FileExists(dllPath)) {
        util::Log(L"mod", "cod4x: dll niet gevonden, gewoon 1.7");
        return false;
    }
    g_saveRoot = home + L"\\cod4x";
    LoadLibraryW(L"shell32.dll");
    if (MH_CreateHookApi(L"shell32", "SHGetKnownFolderPath", reinterpret_cast<LPVOID>(&hkSHGetKnownFolderPath),
                         reinterpret_cast<LPVOID*>(&oSHGetKnownFolderPath)) != MH_OK ||
        MH_EnableHook(MH_ALL_HOOKS) != MH_OK)
        util::Log(L"mod", "cod4x: savepath-hook mislukt, CoD4x schrijft dan in LocalAppData");

    // The real Miles DLL is mss32.dll here; CoD4x expects it as miles32.dll next to the exe
    // (the launcher puts a copy there).
    HMODULE m = LoadLibraryW(dllPath.c_str());
    if (!m) {
        util::Log(L"mod", "cod4x: laden mislukt, fout " + std::to_string(GetLastError()));
        return false;
    }
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(m);
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS*>(reinterpret_cast<char*>(m) + dos->e_lfanew);
    g_base = reinterpret_cast<uintptr_t>(m);
    g_end = g_base + nt->OptionalHeader.SizeOfImage;
    using VersionFn = const char*(__cdecl*)();
    auto ver = reinterpret_cast<VersionFn>(GetProcAddress(m, "GetCoD4xVersion"));
    std::string v = ver ? ver() : "";
    g_label = L"CoD4x" + (v.empty() ? std::wstring() : L" " + util::Widen(v));
    util::Log(L"mod", "cod4x: geladen (" + (v.empty() ? std::string("versie onbekend") : v) + ")");
    return true;
}

std::wstring Label() { return g_label; }

}  // namespace cod4x
