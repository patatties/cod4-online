// cod4-online mod DLL. The game loads it as d3d9.dll from its own folder; it forwards
// Direct3D to the system d3d9.dll and installs the mod's hooks before the game starts.
#include <windows.h>

#include <string>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"
#include "net.h"
#include "overlay.h"
#include "registry.h"
#include "steam.h"
#include "version.h"
#include "vfs.h"

namespace {

HMODULE g_self = nullptr;
HMODULE g_realD3D9 = nullptr;
bool g_lateInitDone = false;

FARPROC Real(const char* name) {
    if (!g_realD3D9) {
        wchar_t sys[MAX_PATH];
        UINT n = GetSystemDirectoryW(sys, MAX_PATH);
        std::wstring path = std::wstring(sys, n) + L"\\d3d9.dll";
        g_realD3D9 = LoadLibraryW(path.c_str());
        if (!g_realD3D9) {
            MessageBoxW(nullptr, L"Kan de Direct3D 9-bibliotheek van Windows niet laden.", L"cod4-online",
                        MB_ICONERROR);
            ExitProcess(1);
        }
    }
    return GetProcAddress(g_realD3D9, name);
}

// Background test runs: make DirectSound unavailable so the game starts without sound.
HRESULT WINAPI NoDirectSound(const GUID*, void** out, void*) {
    if (out) *out = nullptr;
    return static_cast<HRESULT>(0x88780078L);  // DSERR_NODRIVER
}

void MuteSound() {
    LoadLibraryW(L"dsound.dll");
    MH_CreateHookApi(L"dsound", "DirectSoundCreate", reinterpret_cast<LPVOID>(&NoDirectSound), nullptr);
    MH_CreateHookApi(L"dsound", "DirectSoundCreate8", reinterpret_cast<LPVOID>(&NoDirectSound), nullptr);
    util::Log(L"mod", "testmodus: geluid uit");
}

void EarlyInit() {
    std::wstring baseDir = util::ModuleDir(g_self);
    std::string ini = util::ReadTextFile(baseDir + L"\\cod4online.ini");
    std::wstring datPath = util::Widen(util::IniGet(ini, "dat"));
    std::wstring home = util::Widen(util::IniGet(ini, "home"));
    if (home.empty()) home = util::MyGamesDir();

    util::Log(L"mod", std::string("cod4-online ") + COD4ONLINE_VERSION + " geladen");
    if (MH_Initialize() != MH_OK) {
        util::Log(L"mod", "MinHook kon niet starten");
        return;
    }
    if (!datPath.empty()) vfs::Install(baseDir, home, datPath);
    registry::Install(home, baseDir);
    net::Install();
    wchar_t mute[8] = {};
    if (GetEnvironmentVariableW(L"COD4ONLINE_MUTE", mute, 8) && mute[0] == L'1') MuteSound();
    MH_EnableHook(MH_ALL_HOOKS);
}

// Work that must not run under the loader lock: Steam and the overlay.
void LateInit() {
    if (g_lateInitDone) return;
    g_lateInitDone = true;
    steam::Start();
}

}  // namespace

extern "C" {

void* WINAPI Direct3DCreate9(UINT sdk) {
    LateInit();
    using Fn = void*(WINAPI*)(UINT);
    void* d3d = reinterpret_cast<Fn>(Real("Direct3DCreate9"))(sdk);
    if (d3d) overlay::OnDirect3DCreated(d3d);
    return d3d;
}

HRESULT WINAPI Direct3DCreate9Ex(UINT sdk, void** out) {
    LateInit();
    using Fn = HRESULT(WINAPI*)(UINT, void**);
    return reinterpret_cast<Fn>(Real("Direct3DCreate9Ex"))(sdk, out);
}

int WINAPI D3DPERF_BeginEvent(DWORD col, LPCWSTR name) {
    using Fn = int(WINAPI*)(DWORD, LPCWSTR);
    return reinterpret_cast<Fn>(Real("D3DPERF_BeginEvent"))(col, name);
}

int WINAPI D3DPERF_EndEvent() {
    using Fn = int(WINAPI*)();
    return reinterpret_cast<Fn>(Real("D3DPERF_EndEvent"))();
}

void WINAPI D3DPERF_SetMarker(DWORD col, LPCWSTR name) {
    using Fn = void(WINAPI*)(DWORD, LPCWSTR);
    reinterpret_cast<Fn>(Real("D3DPERF_SetMarker"))(col, name);
}

void WINAPI D3DPERF_SetRegion(DWORD col, LPCWSTR name) {
    using Fn = void(WINAPI*)(DWORD, LPCWSTR);
    reinterpret_cast<Fn>(Real("D3DPERF_SetRegion"))(col, name);
}

BOOL WINAPI D3DPERF_QueryRepeatFrame() {
    using Fn = BOOL(WINAPI*)();
    return reinterpret_cast<Fn>(Real("D3DPERF_QueryRepeatFrame"))();
}

void WINAPI D3DPERF_SetOptions(DWORD options) {
    using Fn = void(WINAPI*)(DWORD);
    reinterpret_cast<Fn>(Real("D3DPERF_SetOptions"))(options);
}

DWORD WINAPI D3DPERF_GetStatus() {
    using Fn = DWORD(WINAPI*)();
    return reinterpret_cast<Fn>(Real("D3DPERF_GetStatus"))();
}

BOOL WINAPI DllMain(HINSTANCE inst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_self = inst;
        DisableThreadLibraryCalls(inst);
        EarlyInit();
    } else if (reason == DLL_PROCESS_DETACH) {
        steam::Stop();
    }
    return TRUE;
}

}  // extern "C"
