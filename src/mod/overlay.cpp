// Draws the mod version small in the bottom-right corner while the player is in the menus.
#include "overlay.h"

#include <windows.h>

#include <string>

#include "../../third_party/minhook/include/MinHook.h"
#include "../common/util.h"
#include "cod4x.h"
#include "net.h"
#include "steam.h"
#include "version.h"

namespace overlay {
namespace {

// Vtable slots (IDirect3D9 / IDirect3DDevice9 / ID3DXFont).
constexpr int kD3DCreateDevice = 16;
constexpr int kDevReset = 16;
constexpr int kDevEndScene = 42;
constexpr int kDevGetViewport = 48;
constexpr int kFontRelease = 2;
constexpr int kFontDrawTextW = 15;
constexpr int kFontOnLostDevice = 16;
constexpr int kFontOnResetDevice = 17;

struct Viewport {
    DWORD x, y, width, height;
    float minZ, maxZ;
};

using CreateDeviceFn = HRESULT(WINAPI*)(void*, UINT, DWORD, HWND, DWORD, void*, void**);
using EndSceneFn = HRESULT(WINAPI*)(void*);
using ResetFn = HRESULT(WINAPI*)(void*, void*);
using GetViewportFn = HRESULT(WINAPI*)(void*, Viewport*);
using CreateFontFn = HRESULT(WINAPI*)(void*, INT, UINT, UINT, UINT, BOOL, DWORD, DWORD, DWORD, DWORD, LPCWSTR,
                                      void**);
using DrawTextFn = INT(WINAPI*)(void*, void*, LPCWSTR, INT, RECT*, DWORD, DWORD);
using SimpleFn = HRESULT(WINAPI*)(void*);

CreateDeviceFn oCreateDevice = nullptr;
EndSceneFn oEndScene = nullptr;
ResetFn oReset = nullptr;
bool g_deviceHooked = false;
void* g_font = nullptr;
bool g_fontFailed = false;

void** VTable(void* obj) { return *reinterpret_cast<void***>(obj); }

void FontCall(int slot) {
    if (g_font) reinterpret_cast<SimpleFn>(VTable(g_font)[slot])(g_font);
}

void EnsureFont(void* device) {
    if (g_font || g_fontFailed) return;
    HMODULE d3dx = LoadLibraryW(L"d3dx9_34.dll");
    if (!d3dx) d3dx = LoadLibraryW(L"d3dx9_43.dll");
    auto create = d3dx ? reinterpret_cast<CreateFontFn>(GetProcAddress(d3dx, "D3DXCreateFontW")) : nullptr;
    if (!create || FAILED(create(device, 14, 0, FW_NORMAL, 1, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                                 ANTIALIASED_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Arial", &g_font))) {
        g_fontFailed = true;
        util::Log(L"mod", "overlay: geen D3DX-font, versienummer niet zichtbaar");
    }
}

HRESULT WINAPI hkEndScene(void* device) {
    if (!net::InGame()) {
        EnsureFont(device);
        if (g_font) {
            Viewport vp{};
            reinterpret_cast<GetViewportFn>(VTable(device)[kDevGetViewport])(device, &vp);
            RECT r{static_cast<LONG>(vp.x), static_cast<LONG>(vp.y), static_cast<LONG>(vp.x + vp.width) - 8,
                   static_cast<LONG>(vp.y + vp.height) - 6};
            std::wstring text = L"cod4-online v" + util::Widen(COD4ONLINE_VERSION);
            if (!cod4x::Label().empty()) text += L" · " + cod4x::Label();
            if (steam::Ready()) text += L" · Steam";
            // CoD4x prints its own lines bottom right; ours then goes top right.
            const UINT vert = cod4x::Label().empty() ? DT_BOTTOM : DT_TOP;
            if (vert == DT_TOP) r.top += 26;  // below the FPS counter
            reinterpret_cast<DrawTextFn>(VTable(g_font)[kFontDrawTextW])(
                g_font, nullptr, text.c_str(), -1, &r, DT_RIGHT | vert | DT_SINGLELINE | DT_NOCLIP, 0x99C8C8C8);
            std::wstring notice = steam::Notice();
            if (!notice.empty()) {
                RECT n{r.left, r.top, r.right, r.bottom - 18};
                reinterpret_cast<DrawTextFn>(VTable(g_font)[kFontDrawTextW])(
                    g_font, nullptr, notice.c_str(), -1, &n, DT_RIGHT | DT_BOTTOM | DT_SINGLELINE | DT_NOCLIP,
                    0xFFFFD34D);
            }
        }
    }
    return oEndScene(device);
}

bool g_borderless = false;

// D3DPRESENT_PARAMETERS (32-bit): hDeviceWindow at 28, Windowed at 32.
HWND PresentWindow(const void* params, HWND fallback) {
    if (!params) return fallback;
    HWND w = *reinterpret_cast<const HWND*>(static_cast<const char*>(params) + 28);
    return w ? w : fallback;
}
bool PresentWindowed(const void* params) {
    return params && *reinterpret_cast<const BOOL*>(static_cast<const char*>(params) + 32);
}

void ApplyBorderless(HWND wnd) {
    if (!wnd || !IsWindow(wnd)) return;
    LONG style = GetWindowLongA(wnd, GWL_STYLE);
    LONG ex = GetWindowLongA(wnd, GWL_EXSTYLE);
    LONG newStyle = (style & ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_BORDER |
                               WS_DLGFRAME)) |
                    WS_POPUP;
    LONG newEx = ex & ~(WS_EX_DLGMODALFRAME | WS_EX_CLIENTEDGE | WS_EX_STATICEDGE | WS_EX_WINDOWEDGE);
    MONITORINFO mi{};
    mi.cbSize = sizeof(mi);
    if (!GetMonitorInfoW(MonitorFromWindow(wnd, MONITOR_DEFAULTTOPRIMARY), &mi)) return;
    RECT cur{};
    GetWindowRect(wnd, &cur);
    if (newStyle == style && newEx == ex && EqualRect(&cur, &mi.rcMonitor)) return;
    SetWindowLongA(wnd, GWL_STYLE, newStyle);
    SetWindowLongA(wnd, GWL_EXSTYLE, newEx);
    SetWindowPos(wnd, nullptr, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                 mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    util::Log(L"mod", "randloos venster: " + std::to_string(mi.rcMonitor.right - mi.rcMonitor.left) + "x" +
                          std::to_string(mi.rcMonitor.bottom - mi.rcMonitor.top));
}

HWND g_window = nullptr;

HRESULT WINAPI hkReset(void* device, void* params) {
    FontCall(kFontOnLostDevice);
    HRESULT hr = oReset(device, params);
    if (SUCCEEDED(hr)) FontCall(kFontOnResetDevice);
    if (SUCCEEDED(hr) && g_borderless && PresentWindowed(params)) ApplyBorderless(PresentWindow(params, g_window));
    return hr;
}

HRESULT WINAPI hkCreateDevice(void* d3d, UINT adapter, DWORD type, HWND wnd, DWORD flags, void* params,
                              void** device) {
    HRESULT hr = oCreateDevice(d3d, adapter, type, wnd, flags, params, device);
    if (SUCCEEDED(hr)) g_window = PresentWindow(params, wnd);
    if (SUCCEEDED(hr) && g_borderless && PresentWindowed(params)) ApplyBorderless(g_window);
    if (SUCCEEDED(hr) && device && *device && !g_deviceHooked) {
        g_deviceHooked = true;
        void** vt = VTable(*device);
        MH_CreateHook(vt[kDevEndScene], reinterpret_cast<LPVOID>(&hkEndScene), reinterpret_cast<LPVOID*>(&oEndScene));
        MH_CreateHook(vt[kDevReset], reinterpret_cast<LPVOID>(&hkReset), reinterpret_cast<LPVOID*>(&oReset));
        MH_EnableHook(vt[kDevEndScene]);
        MH_EnableHook(vt[kDevReset]);
        steam::SetWindow(wnd);
    }
    return hr;
}

}  // namespace

void SetBorderless(bool on) { g_borderless = on; }

void OnDirect3DCreated(void* d3d) {
    static bool hooked = false;
    if (hooked) return;
    hooked = true;
    void* target = VTable(d3d)[kD3DCreateDevice];
    if (MH_CreateHook(target, reinterpret_cast<LPVOID>(&hkCreateDevice), reinterpret_cast<LPVOID*>(&oCreateDevice)) ==
        MH_OK)
        MH_EnableHook(target);
}

}  // namespace overlay
