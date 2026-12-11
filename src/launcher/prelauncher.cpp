// The pre-launcher: a small window in the dark, olive style of the game's menus, shown
// before the game starts. Play, enter the CD-key, see update status and open or zip logs.
#include "prelauncher.h"

#include <windows.h>
#include <shellapi.h>
#include <shlobj.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cwctype>
#include <thread>

#include "../common/cdkey.h"
#include "../common/util.h"
#include "feedback.h"
#include "serverstab.h"

namespace prelauncher {
namespace {

const wchar_t kClass[] = L"cod4online_prelauncher";
const wchar_t kTitle[] = L"Call of Duty 4 - Modern Warfare 1.7";

const COLORREF kBg = RGB(18, 20, 16);
const COLORREF kBand = RGB(30, 33, 26);
const COLORREF kPanel = RGB(44, 48, 38);
const COLORREF kAccent = RGB(146, 156, 84);
const COLORREF kAccentHi = RGB(176, 186, 110);
const COLORREF kText = RGB(226, 222, 200);
const COLORREF kDim = RGB(140, 140, 124);

enum : int { kIdPlay = 100, kIdSaveKey, kIdLogs, kIdZip, kIdSkip, kIdKey, kIdFeedback, kIdBorderless, kIdCod4x,
             kIdFbText, kIdFbLogs, kIdFbSend, kIdFbCancel };
constexpr UINT kMsgUpdated = WM_APP + 1;
constexpr UINT kMsgSent = WM_APP + 2;
const wchar_t kFbClass[] = L"cod4online_feedback";
// SPELEN / SERVERS tabs and the five CD-key fields (5 groups of 4).
enum : int { kIdTabPlay = 300, kIdTabServers, kIdKeyPart = 310 };
constexpr int kKeyParts = 5;
constexpr UINT_PTR kTimerScreenshot = 77;

struct State {
    Callbacks cb;
    std::string launcherVersion;
    std::wstring myGames;
    std::string updateStatus = "checking for updates...";
    bool updating = true;
    bool skip = false;
    bool borderless = true;
    bool cod4x = true;
    HWND borderlessBox = nullptr, cod4xBox = nullptr;
    bool fbLogs = true;
    bool testMode = false;
    std::wstring screenshot;
    bool sending = false;
    HWND fb = nullptr, fbText = nullptr, fbSend = nullptr, fbLogsBox = nullptr;
    int dpi = 96;
    HFONT fontTitle = nullptr, fontSub = nullptr, fontText = nullptr, fontButton = nullptr, fontSmall = nullptr,
          fontKey = nullptr;
    HBRUSH bgBrush = nullptr, editBrush = nullptr;
    HWND hwnd = nullptr, play = nullptr, key = nullptr, skipBox = nullptr;
    int exitCode = 0;
    int tab = 0;  // 0 = SPELEN, 1 = SERVERS
    HWND tabPlay = nullptr, tabServers = nullptr, page = nullptr;
    HWND keyParts[kKeyParts] = {};
};
State* g = nullptr;

int S(int v) { return MulDiv(v, g->dpi, 96); }

HFONT MakeFont(int px, int weight, const wchar_t* face) {
    return CreateFontW(-S(px), 0, 0, 0, weight, FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS,
                       CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, face);
}

std::wstring IniPath() { return g->myGames + L"\\launcher.ini"; }

void SaveSettings() {
    util::WriteTextFile(IniPath(), std::string("skip_prelauncher=") + (g->skip ? "1" : "0") +
                                       "\nborderless=" + (g->borderless ? "1" : "0") +
                                       "\ncod4x=" + (g->cod4x ? "1" : "0") + "\n");
}

std::wstring KeyStatus() {
    std::string key = cdkey::Load(g->myGames);
    if (key.size() >= 4)
        return L"CD key set (ends in " + util::Widen(key.substr(key.size() - 4)) +
               L"). Only needed for internet servers.";
    return L"No CD key set. Only needed for internet servers; Steam and LAN work without.";
}

std::wstring Footer() {
    std::string mod = util::ReadTextFile(g->myGames + L"\\mod-version.txt");
    while (!mod.empty() && (mod.back() == '\n' || mod.back() == '\r' || mod.back() == ' ')) mod.pop_back();
    return L"launcher v" + util::Widen(g->launcherVersion) + L"   ·   mod " +
           (mod.empty() ? std::wstring(L"unknown") : L"v" + util::Widen(mod));
}

void DrawTextAt(HDC dc, const std::wstring& text, RECT r, HFONT font, COLORREF color, UINT flags) {
    SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text.c_str(), -1, &r, flags);
}

void Paint(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);
    FillRect(dc, &client, g->bgBrush);
    RECT band{0, 0, client.right, S(92)};
    HBRUSH b = CreateSolidBrush(kBand);
    FillRect(dc, &band, b);
    DeleteObject(b);
    RECT line{0, S(92), client.right, S(94)};
    b = CreateSolidBrush(kAccent);
    FillRect(dc, &line, b);
    DeleteObject(b);

    DrawTextAt(dc, L"CALL OF DUTY 4", {S(24), S(14), client.right, S(56)}, g->fontTitle, kText, DT_LEFT | DT_SINGLELINE);
    DrawTextAt(dc, L"MODERN WARFARE   ·   1.7   ·   cod4-online", {S(26), S(56), client.right, S(84)}, g->fontSub,
               kAccent, DT_LEFT | DT_SINGLELINE);
    if (g->tab == 1) {  // SERVERS: the tab draws itself; keep the version footer
        DrawTextAt(dc, Footer(), {S(24), client.bottom - S(28), client.right - S(24), client.bottom - S(8)},
                   g->fontSmall, kDim, DT_LEFT | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return;
    }
    for (int i = 1; i < kKeyParts; ++i)
        DrawTextAt(dc, L"-", {S(24 + i * 76 - 10), S(184), S(24 + i * 76), S(214)}, g->fontText, kDim,
                   DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    DrawTextAt(dc, L"UPDATES", {S(24), S(110), S(200), S(130)}, g->fontSmall, kAccent, DT_LEFT | DT_SINGLELINE);
    DrawTextAt(dc, util::Widen(g->updateStatus), {S(24), S(128), client.right - S(24), S(150)}, g->fontText, kText,
               DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

    DrawTextAt(dc, L"CD KEY", {S(24), S(164), S(200), S(184)}, g->fontSmall, kAccent, DT_LEFT | DT_SINGLELINE);
    DrawTextAt(dc, KeyStatus(), {S(24), S(218), client.right - S(24), S(248)}, g->fontSmall, kDim, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS);

    DrawTextAt(dc, Footer(), {S(24), client.bottom - S(28), client.right - S(24), client.bottom - S(8)}, g->fontSmall,
               kDim, DT_LEFT | DT_SINGLELINE);
    EndPaint(hwnd, &ps);
}

void DrawButton(const DRAWITEMSTRUCT* di) {
    wchar_t text[128];
    GetWindowTextW(di->hwndItem, text, 128);
    const bool disabled = di->itemState & ODS_DISABLED;
    const bool pressed = di->itemState & ODS_SELECTED;
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    if (di->CtlID == kIdSkip || di->CtlID == kIdFbLogs || di->CtlID == kIdBorderless || di->CtlID == kIdCod4x) {
        const bool on = di->CtlID == kIdSkip         ? g->skip
                        : di->CtlID == kIdBorderless ? g->borderless
                        : di->CtlID == kIdCod4x      ? g->cod4x
                                                     : g->fbLogs;
        FillRect(dc, &r, g->bgBrush);
        RECT box{r.left, r.top + (r.bottom - r.top - S(16)) / 2, r.left + S(16), 0};
        box.bottom = box.top + S(16);
        HBRUSH frame = CreateSolidBrush(kAccent);
        FrameRect(dc, &box, frame);
        if (on) {
            RECT inner{box.left + S(4), box.top + S(4), box.right - S(4), box.bottom - S(4)};
            FillRect(dc, &inner, frame);
        }
        DeleteObject(frame);
        DrawTextAt(dc, text, {box.right + S(10), r.top, r.right, r.bottom}, g->fontSmall, kText,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    const bool primary = di->CtlID == kIdPlay;
    COLORREF fill = disabled ? kPanel : primary ? (pressed ? kAccentHi : kAccent) : (pressed ? kAccent : kPanel);
    HBRUSH br = CreateSolidBrush(fill);
    FillRect(dc, &r, br);
    DeleteObject(br);
    HBRUSH frame = CreateSolidBrush(disabled ? kPanel : kAccent);
    FrameRect(dc, &r, frame);
    DeleteObject(frame);
    DrawTextAt(dc, text, r, primary ? g->fontButton : g->fontText,
               disabled ? kDim : primary ? RGB(16, 18, 12) : kText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

HWND Button(HWND parent, const wchar_t* text, int id, int x, int y, int w, int h) {
    return CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, S(x), S(y), S(w),
                           S(h), parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
}

void SaveKey() {
    std::wstring typed;
    for (HWND part : g->keyParts) {
        wchar_t buf[16] = {};
        GetWindowTextW(part, buf, 16);
        typed += buf;
    }
    std::string key = cdkey::Normalise(util::Narrow(typed));
    if (key.empty()) return;
    if (key.size() != 20) {
        MessageBoxW(g->hwnd, L"A Call of Duty 4 CD key has 20 letters and digits (5 groups of 4).",
                    kTitle, MB_ICONWARNING | MB_OK);
        return;
    }
    if (!cdkey::Save(g->myGames, key)) {
        MessageBoxW(g->hwnd, L"The CD key could not be saved.", kTitle, MB_ICONERROR | MB_OK);
        return;
    }
    util::Log(L"launcher", "CD-key opgeslagen via de pre-launcher");
    for (HWND part : g->keyParts) SetWindowTextW(part, L"");
    InvalidateRect(g->hwnd, nullptr, FALSE);
}

std::wstring LogsDir() {
    std::wstring dir = g->myGames + L"\\logs";
    util::CreateDirs(dir);
    return dir;
}

void ZipLogs() {
    PWSTR desk = nullptr;
    std::wstring desktop;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Desktop, 0, nullptr, &desk))) desktop = desk;
    CoTaskMemFree(desk);
    if (desktop.empty()) desktop = g->myGames;
    SYSTEMTIME t;
    GetLocalTime(&t);
    wchar_t name[64];
    swprintf(name, 64, L"cod4-logs-%04d%02d%02d-%02d%02d.zip", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute);
    const std::wstring zip = desktop + L"\\" + name;
    // tar.exe ships with Windows 10 and 11 and writes zip files with -a.
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring tar = std::wstring(sys) + L"\\tar.exe";
    std::wstring cmd = L"\"" + tar + L"\" -a -c -f \"" + zip + L"\" -C \"" + LogsDir() + L"\" .";
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    DWORD code = 1;
    if (CreateProcessW(tar.c_str(), cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        WaitForSingleObject(pi.hProcess, 15000);
        GetExitCodeProcess(pi.hProcess, &code);
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    if (code != 0 || !util::FileExists(zip)) {
        MessageBoxW(g->hwnd, L"The zip file could not be created. Use 'Open logs' instead.", kTitle,
                    MB_ICONWARNING | MB_OK);
        return;
    }
    util::Log(L"launcher", "logs gezipt: " + util::Narrow(zip));
    std::wstring args = L"/select,\"" + zip + L"\"";
    ShellExecuteW(g->hwnd, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}

// ---- Feedback window ---------------------------------------------------------------

std::wstring KiB(uint64_t bytes) { return std::to_wstring((bytes + 1023) / 1024) + L" kB"; }

void SendFeedback() {
    int len = GetWindowTextLengthW(g->fbText);
    std::wstring text(static_cast<size_t>(len) + 1, L'\0');
    GetWindowTextW(g->fbText, text.data(), len + 1);
    text.resize(static_cast<size_t>(len));
    if (text.empty() && !g->fbLogs) {
        MessageBoxW(g->fb, L"Write what you want to report first, or include the logs.", kTitle, MB_ICONINFORMATION);
        return;
    }
    // Show exactly what leaves the computer before anything is sent.
    std::wstring what = L"This will be sent to the cod4-online Discord channel:\n\n";
    what += text.empty() ? L"- no message\n" : L"- your message (" + std::to_wstring(text.size()) + L" characters)\n";
    what += L"- launcher and mod version\n";
    if (g->fbLogs) {
        auto files = feedback::LogFiles(g->myGames);
        if (files.empty()) what += L"- logs: there are no logs yet\n";
        for (const auto& f : files) what += L"- " + f.first + L" (" + KiB(f.second) + L")\n";
        what += L"\nLogs may contain your Windows user name, Steam name and server IP addresses.";
    }
    what += L"\nYour CD key is never sent.\n\nSend?";
    if (MessageBoxW(g->fb, what.c_str(), L"Send feedback", MB_ICONQUESTION | MB_YESNO) != IDYES) return;

    std::string message = "**Feedback** (" + util::Narrow(Footer()) + ")\n" + util::Narrow(text);
    std::wstring zip;
    if (g->fbLogs) {
        wchar_t tmp[MAX_PATH];
        GetTempPathW(MAX_PATH, tmp);
        zip = std::wstring(tmp) + L"cod4online-logs.zip";
    }
    g->sending = true;
    SetWindowTextW(g->fbSend, L"SENDING...");
    EnableWindow(g->fbSend, FALSE);
    HWND fb = g->fb;
    std::wstring myGames = g->myGames;
    std::thread([fb, message, zip, myGames]() {
        auto* err = new std::string;
        bool ok = true;
        if (!zip.empty() && !feedback::ZipLogs(myGames, zip)) {
            *err = "packing the logs failed";
            ok = false;
        }
        if (ok) ok = feedback::Send(message, zip, err);
        if (!zip.empty()) DeleteFileW(zip.c_str());
        if (!PostMessageW(fb, kMsgSent, ok ? 1 : 0, reinterpret_cast<LPARAM>(err))) delete err;
    }).detach();
}

LRESULT CALLBACK FbProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT client;
        GetClientRect(hwnd, &client);
        FillRect(dc, &client, g->bgBrush);
        DrawTextAt(dc, L"WHAT WOULD YOU LIKE TO REPORT?", {S(20), S(14), client.right, S(34)}, g->fontSmall, kAccent,
                   DT_LEFT | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DRAWITEM:
        DrawButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wp), kText);
        SetBkColor(reinterpret_cast<HDC>(wp), kPanel);
        return reinterpret_cast<LRESULT>(g->editBrush);
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case kIdFbLogs:
            g->fbLogs = !g->fbLogs;
            InvalidateRect(g->fbLogsBox, nullptr, FALSE);
            return 0;
        case kIdFbSend:
            if (!g->sending) SendFeedback();
            return 0;
        case kIdFbCancel:
            if (!g->sending) DestroyWindow(hwnd);
            return 0;
        }
        break;
    case kMsgSent: {
        auto* err = reinterpret_cast<std::string*>(lp);
        g->sending = false;
        if (wp) {
            MessageBoxW(hwnd, L"Thanks! Your feedback has been sent.", kTitle, MB_ICONINFORMATION);
            DestroyWindow(hwnd);
        } else {
            MessageBoxW(hwnd, (L"Sending failed: " + util::Widen(*err)).c_str(), kTitle, MB_ICONWARNING);
            SetWindowTextW(g->fbSend, L"SEND");
            EnableWindow(g->fbSend, TRUE);
        }
        delete err;
        return 0;
    }
    case WM_CLOSE:
        if (g->sending) return 0;
        break;
    case WM_DESTROY:
        g->fb = nullptr;
        EnableWindow(g->hwnd, TRUE);
        SetForegroundWindow(g->hwnd);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void OpenFeedback() {
    if (g->fb) return;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    RECT r{0, 0, S(480), S(330)};
    AdjustWindowRect(&r, style, FALSE);
    RECT owner;
    GetWindowRect(g->hwnd, &owner);
    const int w = r.right - r.left, h = r.bottom - r.top;
    g->fb = CreateWindowExW(0, kFbClass, L"Send feedback", style, owner.left + (owner.right - owner.left - w) / 2,
                            owner.top + (owner.bottom - owner.top - h) / 2, w, h, g->hwnd, nullptr, inst, nullptr);
    g->fbText = CreateWindowExW(0, L"EDIT", L"",
                                WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | ES_MULTILINE | ES_WANTRETURN |
                                    ES_AUTOVSCROLL,
                                S(20), S(38), S(440), S(170), g->fb, reinterpret_cast<HMENU>(kIdFbText), inst, nullptr);
    SendMessageW(g->fbText, WM_SETFONT, reinterpret_cast<WPARAM>(g->fontText), TRUE);
    SendMessageW(g->fbText, EM_SETLIMITTEXT, 1800, 0);
    g->fbLogsBox = Button(g->fb, L"Include logs (you see which files before anything is sent)", kIdFbLogs, 20,
                          218, 440, 24);
    g->fbSend = Button(g->fb, L"SEND", kIdFbSend, 20, 262, 210, 46);
    Button(g->fb, L"CANCEL", kIdFbCancel, 250, 262, 210, 46);
    EnableWindow(g->hwnd, FALSE);
    ShowWindow(g->fb, SW_SHOWNORMAL);
    SetFocus(g->fbText);
}

// Saves the window as a 24-bit BMP (for test runs).
void SaveScreenshot(HWND hwnd, const std::wstring& path) {
    RECT r;
    GetWindowRect(hwnd, &r);
    const int w = r.right - r.left, h = r.bottom - r.top;
    HDC screen = GetDC(nullptr);
    HDC mem = CreateCompatibleDC(screen);
    HBITMAP bmp = CreateCompatibleBitmap(screen, w, h);
    HGDIOBJ old = SelectObject(mem, bmp);
    PrintWindow(hwnd, mem, 2 /* PW_RENDERFULLCONTENT */);
    BITMAPINFOHEADER bi{};
    bi.biSize = sizeof(bi);
    bi.biWidth = w;
    bi.biHeight = h;
    bi.biPlanes = 1;
    bi.biBitCount = 24;
    const DWORD stride = ((w * 3 + 3) & ~3);
    std::string pixels(static_cast<size_t>(stride) * h, '\0');
    SelectObject(mem, old);
    GetDIBits(mem, bmp, 0, h, pixels.data(), reinterpret_cast<BITMAPINFO*>(&bi), DIB_RGB_COLORS);
    BITMAPFILEHEADER bf{};
    bf.bfType = 0x4D42;
    bf.bfOffBits = sizeof(bf) + sizeof(bi);
    bf.bfSize = bf.bfOffBits + static_cast<DWORD>(pixels.size());
    std::string file(reinterpret_cast<char*>(&bf), sizeof(bf));
    file.append(reinterpret_cast<char*>(&bi), sizeof(bi));
    file += pixels;
    util::WriteTextFile(path, file);
    DeleteObject(bmp);
    DeleteDC(mem);
    ReleaseDC(nullptr, screen);
}

// ---- CD-key in five fields of four (ES_AUTOHSCROLL: without it an edit only takes what fits its width,
// which cut wide letters such as W or M off at three) ----------------------------------------------------

WNDPROC g_keyProc[kKeyParts] = {};

int KeyIndex(HWND part) {
    for (int i = 0; i < kKeyParts; ++i)
        if (g->keyParts[i] == part) return i;
    return 0;
}

std::wstring PartText(int i) {
    wchar_t buf[16] = {};
    GetWindowTextW(g->keyParts[i], buf, 16);
    return buf;
}

// Spreads a pasted or typed run of characters over the fields, from field `from` on.
void FillKeyParts(int from, const std::string& chars) {
    size_t pos = 0;
    int i = from;
    for (; i < kKeyParts && pos < chars.size(); ++i) {
        std::string part = chars.substr(pos, 4);
        pos += part.size();
        SetWindowTextW(g->keyParts[i], util::Widen(part).c_str());
    }
    const int last = i - 1 < from ? from : i - 1;
    const int next = (PartText(last).size() == 4 && last + 1 < kKeyParts) ? last + 1 : last;
    SetFocus(g->keyParts[next]);
    SendMessageW(g->keyParts[next], EM_SETSEL, 4, 4);
}

LRESULT CALLBACK KeyPartProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    const int i = KeyIndex(hwnd);
    switch (msg) {
    case WM_PASTE: {
        std::string text;
        if (OpenClipboard(hwnd)) {
            if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
                if (auto* w = static_cast<const wchar_t*>(GlobalLock(h))) {
                    text = util::Narrow(w);
                    GlobalUnlock(h);
                }
            }
            CloseClipboard();
        }
        // A whole key (with or without spaces or dashes) always fills all five fields.
        std::string key = cdkey::Normalise(text);
        if (key.size() > 4) {
            FillKeyParts(key.size() >= 20 ? 0 : i, key);
            return 0;
        }
        if (!key.empty()) {
            std::string cur = util::Narrow(PartText(i));
            DWORD a = 0, b = 0;
            SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&a), reinterpret_cast<LPARAM>(&b));
            cur = cur.substr(0, a) + key + cur.substr(b < cur.size() ? b : cur.size());
            FillKeyParts(i, cur);
        }
        return 0;
    }
    case WM_CHAR: {
        const wchar_t c = static_cast<wchar_t>(wp);
        if (c == L'\b') {
            DWORD a = 0, b = 0;
            SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&a), reinterpret_cast<LPARAM>(&b));
            if (a == 0 && b == 0 && i > 0) {  // at the start: go back and remove from the previous field
                std::wstring prev = PartText(i - 1);
                if (!prev.empty()) prev.pop_back();
                SetWindowTextW(g->keyParts[i - 1], prev.c_str());
                SetFocus(g->keyParts[i - 1]);
                SendMessageW(g->keyParts[i - 1], EM_SETSEL, prev.size(), prev.size());
                return 0;
            }
            break;
        }
        if (c == L'\r') {
            SaveKey();
            return 0;
        }
        if (c < 32) break;  // Ctrl+V, Ctrl+A ...
        if (c == L'-' || c == L' ') {  // separators: on to the next field
            if (!PartText(i).empty() && i + 1 < kKeyParts) SetFocus(g->keyParts[i + 1]);
            return 0;
        }
        if (!iswalnum(c)) return 0;
        DWORD a = 0, b = 0;
        SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&a), reinterpret_cast<LPARAM>(&b));
        if (PartText(i).size() >= 4 && a == b) {  // full: type into the next field
            if (i + 1 < kKeyParts) {
                SetFocus(g->keyParts[i + 1]);
                SendMessageW(g->keyParts[i + 1], EM_SETSEL, 0, -1);
                SendMessageW(g->keyParts[i + 1], WM_CHAR, wp, lp);
            }
            return 0;
        }
        LRESULT r = CallWindowProcW(g_keyProc[i], hwnd, msg, wp, lp);
        if (PartText(i).size() >= 4 && i + 1 < kKeyParts) {
            SetFocus(g->keyParts[i + 1]);
            SendMessageW(g->keyParts[i + 1], EM_SETSEL, 0, -1);
        }
        return r;
    }
    case WM_KEYDOWN: {
        DWORD a = 0, b = 0;
        SendMessageW(hwnd, EM_GETSEL, reinterpret_cast<WPARAM>(&a), reinterpret_cast<LPARAM>(&b));
        if (wp == VK_LEFT && a == 0 && b == 0 && i > 0) {
            SetFocus(g->keyParts[i - 1]);
            SendMessageW(g->keyParts[i - 1], EM_SETSEL, 4, 4);
            return 0;
        }
        if (wp == VK_RIGHT && a == b && a >= PartText(i).size() && i + 1 < kKeyParts) {
            SetFocus(g->keyParts[i + 1]);
            SendMessageW(g->keyParts[i + 1], EM_SETSEL, 0, 0);
            return 0;
        }
        break;
    }
    }
    return CallWindowProcW(g_keyProc[i], hwnd, msg, wp, lp);
}

// ---- SPELEN / SERVERS tabs --------------------------------------------------------------

void DrawTab(const DRAWITEMSTRUCT* di) {
    wchar_t text[64];
    GetWindowTextW(di->hwndItem, text, 64);
    const bool on = (di->CtlID == kIdTabPlay) == (g->tab == 0);
    RECT r = di->rcItem;
    HBRUSH band = CreateSolidBrush(kBand);
    FillRect(di->hDC, &r, band);
    DeleteObject(band);
    DrawTextAt(di->hDC, text, r, g->fontButton, on ? kText : kDim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    RECT line{r.left + S(8), r.bottom - S(4), r.right - S(8), r.bottom};
    HBRUSH b = CreateSolidBrush(on ? kAccent : kPanel);
    FillRect(di->hDC, &line, b);
    DeleteObject(b);
}

SIZE ClientSizeFor(int tab) {
    if (tab == 0) {
        RECT r{};
        GetClientRect(g->hwnd, &r);
        static SIZE play{0, 0};
        if (!play.cx) play = SIZE{MulDiv(r.right, 96, g->dpi), MulDiv(r.bottom, 96, g->dpi)};
        return play;
    }
    SIZE page = serverstab::PreferredSize();
    return SIZE{page.cx, 100 + page.cy + 34};
}

void PlaceTabs() {
    RECT c;
    GetClientRect(g->hwnd, &c);
    const int right = MulDiv(c.right, 96, g->dpi) - 20;
    SetWindowPos(g->tabPlay, nullptr, S(right - 230), S(12), S(110), S(40), SWP_NOZORDER | SWP_NOACTIVATE);
    SetWindowPos(g->tabServers, nullptr, S(right - 116), S(12), S(116), S(40), SWP_NOZORDER | SWP_NOACTIVATE);
}

constexpr DWORD kResizable = WS_THICKFRAME | WS_MAXIMIZEBOX;

void LayoutServers() {
    if (g->tab != 1 || !g->page) return;
    RECT c;
    GetClientRect(g->hwnd, &c);
    PlaceTabs();
    serverstab::Resize(c.right, c.bottom - S(100) - S(34));
    InvalidateRect(g->hwnd, nullptr, TRUE);
}

// Remembers the size of the SERVERS window (the normal size, also when maximised).
void SaveServersWindow() {
    if (g->tab != 1) return;
    WINDOWPLACEMENT wp{sizeof(wp)};
    GetWindowPlacement(g->hwnd, &wp);
    RECT frame{0, 0, 0, 0};
    AdjustWindowRect(&frame, static_cast<DWORD>(GetWindowLongPtrW(g->hwnd, GWL_STYLE)), FALSE);
    const int cw = (wp.rcNormalPosition.right - wp.rcNormalPosition.left) - (frame.right - frame.left);
    const int ch = (wp.rcNormalPosition.bottom - wp.rcNormalPosition.top) - (frame.bottom - frame.top);
    serverstab::SaveWindow(MulDiv(cw, 96, g->dpi), MulDiv(ch, 96, g->dpi), IsZoomed(g->hwnd) != FALSE);
}

void SwitchTab(int tab) {
    if (g->tab == tab) return;
    ClientSizeFor(0);  // remembers the PLAY size before the first switch
    SaveServersWindow();
    if (IsZoomed(g->hwnd)) ShowWindow(g->hwnd, SW_RESTORE);
    g->tab = tab;
    for (HWND c = GetWindow(g->hwnd, GW_CHILD); c; c = GetWindow(c, GW_HWNDNEXT))
        if (c != g->tabPlay && c != g->tabServers && c != g->page) ShowWindow(c, tab == 0 ? SW_SHOW : SW_HIDE);
    // SERVERS can be resized and maximised; PLAY keeps its fixed size.
    DWORD style = static_cast<DWORD>(GetWindowLongPtrW(g->hwnd, GWL_STYLE));
    style = tab == 1 ? (style | kResizable) : (style & ~kResizable);
    SetWindowLongPtrW(g->hwnd, GWL_STYLE, style);
    SIZE want = ClientSizeFor(tab);
    bool maximize = false;
    if (tab == 1) {
        int sw = 0, sh = 0;
        const SIZE min = ClientSizeFor(1);
        if (serverstab::SavedWindow(&sw, &sh, &maximize)) want = SIZE{std::max<int>(sw, min.cx), std::max<int>(sh, min.cy)};
    }
    // Grow or shrink around the window's centre, within the screen.
    RECT r{0, 0, S(want.cx), S(want.cy)};
    AdjustWindowRect(&r, style, FALSE);
    RECT now;
    GetWindowRect(g->hwnd, &now);
    RECT work{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);
    const int w = std::min<int>(r.right - r.left, work.right - work.left);
    const int h = std::min<int>(r.bottom - r.top, work.bottom - work.top);
    int x = (now.left + now.right) / 2 - w / 2, y = (now.top + now.bottom) / 2 - h / 2;
    x = std::max<int>(work.left, std::min<int>(x, work.right - w));
    y = std::max<int>(work.top, std::min<int>(y, work.bottom - h));
    const UINT quiet = g->testMode ? SWP_NOACTIVATE : 0;
    SetWindowPos(g->hwnd, nullptr, x, y, w, h, SWP_NOZORDER | SWP_FRAMECHANGED | quiet);
    if (maximize) {
        // ShowWindow(SW_MAXIMIZE) always activates; test runs fill the work area instead.
        if (g->testMode)
            SetWindowPos(g->hwnd, nullptr, work.left, work.top, work.right - work.left, work.bottom - work.top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
        else
            ShowWindow(g->hwnd, SW_MAXIMIZE);
    }
    PlaceTabs();
    LayoutServers();
    ShowWindow(g->page, tab == 1 ? SW_SHOW : SW_HIDE);
    InvalidateRect(g->hwnd, nullptr, TRUE);
    InvalidateRect(g->tabPlay, nullptr, FALSE);
    InvalidateRect(g->tabServers, nullptr, FALSE);
    if (tab == 1) serverstab::OnShown();
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        Paint(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DRAWITEM: {
        auto* di = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        if (di->CtlID == kIdTabPlay || di->CtlID == kIdTabServers)
            DrawTab(di);
        else
            DrawButton(di);
        return TRUE;
    }
    case WM_CTLCOLOREDIT:
        SetTextColor(reinterpret_cast<HDC>(wp), kText);
        SetBkColor(reinterpret_cast<HDC>(wp), kPanel);
        return reinterpret_cast<LRESULT>(g->editBrush);
    case WM_COMMAND:
        switch (LOWORD(wp)) {
        case kIdTabPlay:
        case kIdTabServers:
            SwitchTab(LOWORD(wp) == kIdTabServers ? 1 : 0);
            return 0;
        case kIdPlay:
            if (!g->updating) serverstab::Shutdown();
            if (!g->updating && g->cb.play() == 0) DestroyWindow(hwnd);
            return 0;
        case kIdSaveKey:
            SaveKey();
            return 0;
        case IDOK:  // Enter in a CD-key field
            for (HWND part : g->keyParts)
                if (GetFocus() == part) SaveKey();
            return 0;
        case kIdLogs:
            ShellExecuteW(hwnd, L"open", LogsDir().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        case kIdZip:
            ZipLogs();
            return 0;
        case kIdFeedback:
            OpenFeedback();
            return 0;
        case kIdSkip:
            g->skip = !g->skip;
            SaveSettings();
            InvalidateRect(g->skipBox, nullptr, FALSE);
            return 0;
        case kIdCod4x:
            g->cod4x = !g->cod4x;
            SaveSettings();
            InvalidateRect(g->cod4xBox, nullptr, FALSE);
            return 0;
        case kIdBorderless:
            g->borderless = !g->borderless;
            SaveSettings();
            InvalidateRect(g->borderlessBox, nullptr, FALSE);
            return 0;
        }
        break;
    case kMsgUpdated: {
        auto* status = reinterpret_cast<std::string*>(lp);
        g->updateStatus = *status;
        delete status;
        if (wp == 0) {  // a new launcher is starting
            DestroyWindow(hwnd);
            return 0;
        }
        g->updating = false;
        SetWindowTextW(g->play, L"PLAY");
        EnableWindow(g->play, TRUE);
        InvalidateRect(hwnd, nullptr, FALSE);
        serverstab::OnReady();
        if (!g->screenshot.empty() && g->tab == 1) {  // give the server lists a few seconds
            SetTimer(hwnd, kTimerScreenshot, 8000, nullptr);
            return 0;
        }
        if (!g->screenshot.empty()) {
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
            SaveScreenshot(hwnd, g->screenshot);
            DestroyWindow(hwnd);
        }
        return 0;
    }
    case WM_TIMER:
        if (wp == kTimerScreenshot) {
            KillTimer(hwnd, kTimerScreenshot);
            RedrawWindow(hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
            SaveScreenshot(hwnd, g->screenshot);
            DestroyWindow(hwnd);
        }
        return 0;
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) LayoutServers();
        return 0;
    case WM_GETMINMAXINFO:
        if (g && g->tab == 1) {
            const SIZE min = ClientSizeFor(1);
            RECT r{0, 0, S(min.cx), S(std::min<int>(min.cy, 480))};
            AdjustWindowRect(&r, static_cast<DWORD>(GetWindowLongPtrW(hwnd, GWL_STYLE)), FALSE);
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            mm->ptMinTrackSize = POINT{r.right - r.left, r.bottom - r.top};
            return 0;
        }
        break;
    case WM_DESTROY:
        SaveServersWindow();
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

bool BorderlessEnabled() {
    return util::IniGet(util::ReadTextFile(util::MyGamesDir() + L"\\launcher.ini"), "borderless") != "0";
}

bool Cod4xEnabled() {
    return util::IniGet(util::ReadTextFile(util::MyGamesDir() + L"\\launcher.ini"), "cod4x") != "0";
}

bool SkipRequested() {
    return util::IniGet(util::ReadTextFile(util::MyGamesDir() + L"\\launcher.ini"), "skip_prelauncher") == "1";
}

int Run(const Callbacks& cb, const char* launcherVersion) {
    State state;
    g = &state;
    state.cb = cb;
    state.launcherVersion = launcherVersion;
    state.myGames = util::MyGamesDir();
    state.skip = SkipRequested();
    state.borderless = BorderlessEnabled();
    state.cod4x = Cod4xEnabled();
    HDC screen = GetDC(nullptr);
    state.dpi = GetDeviceCaps(screen, LOGPIXELSY);
    ReleaseDC(nullptr, screen);
    state.fontTitle = MakeFont(34, FW_HEAVY, L"Bahnschrift");
    state.fontSub = MakeFont(14, FW_SEMIBOLD, L"Bahnschrift");
    state.fontText = MakeFont(15, FW_NORMAL, L"Segoe UI");
    // Fixed width, so the widest groups (WWWW, MWWW) fit and stay readable in every field.
    state.fontKey = MakeFont(17, FW_SEMIBOLD, L"Consolas");
    state.fontButton = MakeFont(18, FW_BOLD, L"Bahnschrift");
    state.fontSmall = MakeFont(13, FW_NORMAL, L"Segoe UI");
    state.bgBrush = CreateSolidBrush(kBg);
    state.editBrush = CreateSolidBrush(kPanel);

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = WndProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = state.bgBrush;
    wc.lpszClassName = kClass;
    wc.hIcon = LoadIconW(inst, MAKEINTRESOURCEW(1));
    if (!wc.hIcon) {
        // The game icon is added by --brand as the first icon group, whatever its id.
        wc.hIcon = ExtractIconW(inst, util::ModulePath(nullptr).c_str(), 0);
    }
    RegisterClassExW(&wc);
    wc.lpfnWndProc = FbProc;
    wc.lpszClassName = kFbClass;
    RegisterClassExW(&wc);

    // WS_CLIPCHILDREN: painting the window must not wipe out the server tab and buttons on it.
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_CLIPCHILDREN;
    RECT r{0, 0, S(560), S(440)};
    AdjustWindowRect(&r, style, FALSE);
    const int w = r.right - r.left, h = r.bottom - r.top;
    HWND hwnd = CreateWindowExW(0, kClass, kTitle, style, (GetSystemMetrics(SM_CXSCREEN) - w) / 2,
                                (GetSystemMetrics(SM_CYSCREEN) - h) / 2, w, h, nullptr, nullptr, inst, nullptr);
    state.hwnd = hwnd;

    for (int i = 0; i < kKeyParts; ++i) {
        HWND part = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_UPPERCASE | ES_CENTER | ES_AUTOHSCROLL,
                                    S(24 + i * 76), S(184), S(66), S(30), hwnd,
                                    reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdKeyPart + i)), inst, nullptr);
        SendMessageW(part, WM_SETFONT, reinterpret_cast<WPARAM>(state.fontKey), TRUE);
        SendMessageW(part, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(S(2), S(2)));
        SendMessageW(part, EM_SETLIMITTEXT, 4, 0);
        g_keyProc[i] = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(part, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&KeyPartProc)));
        state.keyParts[i] = part;
    }
    state.key = state.keyParts[0];
    Button(hwnd, L"SAVE CD KEY", kIdSaveKey, 406, 184, 130, 30);
    state.borderlessBox = Button(hwnd, L"Borderless fullscreen (fast and safe alt-tab)", kIdBorderless, 24, 250,
                                 512, 24);
    state.cod4xBox = Button(hwnd, L"Join CoD4x servers (load the official CoD4x client)", kIdCod4x, 24, 274,
                            512, 24);
    state.skipBox = Button(hwnd, L"Skip this window from now on (hold Shift to see it again)", kIdSkip,
                           24, 298, 512, 24);
    state.play = Button(hwnd, L"UPDATES...", kIdPlay, 24, 336, 176, 48);
    EnableWindow(state.play, FALSE);
    Button(hwnd, L"OPEN LOGS", kIdLogs, 210, 336, 104, 48);
    Button(hwnd, L"ZIP LOGS", kIdZip, 324, 336, 104, 48);
    Button(hwnd, L"FEEDBACK", kIdFeedback, 438, 336, 98, 48);

    // Test runs (COD4ONLINE_TESTMODE=1) never take focus; COD4ONLINE_SCREENSHOT=<file.bmp> saves
    // the window once the update check is done and closes it.
    wchar_t env[MAX_PATH] = {};
    state.testMode = GetEnvironmentVariableW(L"COD4ONLINE_TESTMODE", env, MAX_PATH) && env[0] == L'1';
    if (GetEnvironmentVariableW(L"COD4ONLINE_SCREENSHOT", env, MAX_PATH)) state.screenshot = env;
    // Dark title bar to match the window (Windows 10 2004+: 20, older builds: 19).
    if (HMODULE dwm = LoadLibraryW(L"dwmapi.dll")) {
        using SetAttr = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
        if (auto set = reinterpret_cast<SetAttr>(GetProcAddress(dwm, "DwmSetWindowAttribute"))) {
            const BOOL on = TRUE;
            if (FAILED(set(hwnd, 20, &on, sizeof(on)))) set(hwnd, 19, &on, sizeof(on));
        }
    }
    ShowWindow(hwnd, state.testMode ? SW_SHOWNOACTIVATE : SW_SHOWNORMAL);
    UpdateWindow(hwnd);

    // SPELEN / SERVERS tabs in the top band, and the server tab itself (hidden until chosen).
    state.tabPlay = Button(hwnd, L"PLAY", kIdTabPlay, 0, 0, 10, 10);
    state.tabServers = Button(hwnd, L"SERVERS", kIdTabServers, 0, 0, 10, 10);
    PlaceTabs();
    {
        serverstab::Theme theme;
        theme.dpi = state.dpi;
        theme.text = state.fontText;
        theme.button = state.fontButton;
        theme.smallFont = state.fontSmall;
        theme.bg = state.bgBrush;
        theme.edit = state.editBrush;
        serverstab::Hooks hooks;
        hooks.ready = []() { return !g->updating; };
        hooks.launch = [](const std::vector<std::wstring>& args, const std::string& ini) {
            if (g->updating || !g->cb.playWith || g->cb.playWith(args, ini) != 0) return false;
            PostMessageW(g->hwnd, WM_CLOSE, 0, 0);
            return true;
        };
        hooks.steamDll = state.cb.steamDll;
        const SIZE page = serverstab::PreferredSize();
        state.page = serverstab::Create(hwnd, theme, hooks, 0, S(100), S(page.cx), S(page.cy));
    }
    if (GetEnvironmentVariableW(L"COD4ONLINE_TAB", env, MAX_PATH) && std::wstring(env) == L"servers") SwitchTab(1);

    std::thread worker([hwnd, updates = cb.updates]() {
        auto* status = new std::string;
        bool keepRunning = updates(status);
        if (!PostMessageW(hwnd, kMsgUpdated, keepRunning ? 1 : 0, reinterpret_cast<LPARAM>(status))) delete status;
    });

    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        HWND dlg = (g->fb && IsChild(g->fb, m.hwnd)) ? g->fb : hwnd;
        if (!IsDialogMessageW(dlg, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    serverstab::Shutdown();
    worker.join();
    for (HFONT f : {state.fontTitle, state.fontSub, state.fontText, state.fontButton, state.fontSmall}) DeleteObject(f);
    DeleteObject(state.editBrush);
    g = nullptr;
    return state.exitCode;
}

}  // namespace prelauncher
