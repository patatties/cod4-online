#include "cod4x.h"

#include <windows.h>
#include <knownfolders.h>
#include <shlobj.h>

#include <cstdint>
#include <cstdio>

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

bool g_active = false;
using WinMainFn = int(WINAPI*)(HINSTANCE, HINSTANCE, LPSTR, int);
WinMainFn g_winMain = nullptr;

std::string Hex(uintptr_t addr, int n) {
    std::string out;
    MEMORY_BASIC_INFORMATION mbi{};
    if (!VirtualQuery(reinterpret_cast<void*>(addr), &mbi, sizeof(mbi)) || mbi.State != MEM_COMMIT) return "??";
    char buf[4];
    for (int i = 0; i < n; ++i) {
        std::snprintf(buf, sizeof(buf), "%02X", reinterpret_cast<const unsigned char*>(addr)[i]);
        out += buf;
    }
    return out;
}

uintptr_t RelTarget(uintptr_t at) {
    return at + 5 + *reinterpret_cast<const int32_t*>(at + 1);
}

void WriteRel(uintptr_t at, unsigned char op, uintptr_t target) {
    DWORD old = 0;
    VirtualProtect(reinterpret_cast<void*>(at), 5, PAGE_EXECUTE_READWRITE, &old);
    *reinterpret_cast<unsigned char*>(at) = op;
    *reinterpret_cast<int32_t*>(at + 1) = static_cast<int32_t>(target - (at + 5));
    VirtualProtect(reinterpret_cast<void*>(at), 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<void*>(at), 5);
}

// Same as CoD4x's own entry point: run the game on a thread with a 12 MB stack.
DWORD WINAPI MainThread(LPVOID) {
    char cmd[1024];
    lstrcpynA(cmd, GetCommandLineA(), sizeof(cmd));
    int r = g_winMain(reinterpret_cast<HINSTANCE>(0x400000), nullptr, cmd, 0);
    ExitProcess(static_cast<UINT>(r));
}
int __cdecl EntryPoint() {
    if (!CreateThread(nullptr, 12 * 1024 * 1024, MainThread, nullptr, STACK_SIZE_PARAM_IS_A_RESERVATION, nullptr))
        return -1;
    ExitThread(0);
}

// CoD4x's DllMain only redirects iw3mp's entry (0x67493C) when its own loader prepared the
// process; otherwise do the same here: entry and WinMain call (0x6748CE)
// to itself. When it did not, do the same here with its exported WinMain.
void EnsureTakeover(HMODULE m) {
    const uintptr_t kEntryJmp = 0x67493C, kWinMainCall = 0x6748CE;
    util::Log(L"mod", "cod4x: bytes 0x690429=" + Hex(0x690429, 4) + " 0x67493C=" + Hex(kEntryJmp, 5) +
                          " 0x6748CE=" + Hex(kWinMainCall, 5));
    g_winMain = reinterpret_cast<WinMainFn>(GetProcAddress(m, "WinMain@16"));
    if (!g_winMain) g_winMain = reinterpret_cast<WinMainFn>(GetProcAddress(m, "_WinMain@16"));
    // 1.7.568: 0x67493C is the entry's call to __security_init_cookie (E8), which CoD4x
    // overwrites with its jump (E9 once taken over); 0x6748CE calls the game's WinMain.
    const std::string entry = Hex(kEntryJmp, 1);
    if ((entry != "E8" && entry != "E9") || Hex(kWinMainCall, 1) != "E8") {
        util::Log(L"mod", "cod4x: onverwachte code bij het startpunt, CoD4x niet actief");
        return;
    }
    if (entry == "E9" && FromCod4x(reinterpret_cast<void*>(RelTarget(kEntryJmp)))) {
        g_active = true;
        util::Log(L"mod", "cod4x: startpunt al door CoD4x overgenomen");
        return;
    }
    if (!g_winMain) {
        util::Log(L"mod", "cod4x: geen WinMain-export, CoD4x niet actief");
        return;
    }
    WriteRel(kWinMainCall, 0xE8, reinterpret_cast<uintptr_t>(g_winMain));
    WriteRel(kEntryJmp, 0xE9, reinterpret_cast<uintptr_t>(&EntryPoint));
    g_active = true;
    util::Log(L"mod", "cod4x: startpunt omgezet naar CoD4x");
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
    util::Log(L"mod", "cod4x: dll geladen (" + (v.empty() ? std::string("versie onbekend") : v) + ")");
    EnsureTakeover(m);
    if (!g_active) return false;
    g_label = L"CoD4x" + (v.empty() ? std::wstring() : L" " + util::Widen(v));
    return true;
}

std::wstring Label() { return g_label; }

}  // namespace cod4x
