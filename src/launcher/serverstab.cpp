#include "serverstab.h"

#include <commctrl.h>
#include <uxtheme.h>
#include <windowsx.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cwctype>
#include <map>
#include <memory>

#include "../common/cdkey.h"
#include "../common/util.h"
#include "browser.h"
#include "serverproto.h"
#include "steamlobby.h"

namespace serverstab {
namespace {

using serverproto::Saved;
using serverproto::Server;

const COLORREF kBg = RGB(18, 20, 16);
const COLORREF kPanel = RGB(44, 48, 38);
const COLORREF kRow = RGB(26, 29, 23);
const COLORREF kAccent = RGB(146, 156, 84);
const COLORREF kAccentHi = RGB(176, 186, 110);
const COLORREF kText = RGB(226, 222, 200);
const COLORREF kDim = RGB(140, 140, 124);
const COLORREF kFriend = RGB(120, 190, 230);

const wchar_t kClass[] = L"cod4online_servers";
const wchar_t kFormClass[] = L"cod4online_form";
const wchar_t kTitle[] = L"Call of Duty 4 - Modern Warfare 1.7";
// The mod gives the Steam host this virtual address (cod4online.ini join_ip), see src/mod/net.cpp.
const char kJoinIp[] = "127.77.0.2";
constexpr int kListTop = 120;  // below the search row and the filter row

constexpr UINT kMsgServer = WM_APP + 20;
constexpr UINT kMsgStatus = WM_APP + 21;
constexpr UINT kMsgSteamServer = WM_APP + 22;
constexpr UINT kMsgSteamStatus = WM_APP + 23;
constexpr UINT_PTR kTimerRebuild = 1;

enum View { kViewInternet, kViewLan, kViewSteam, kViewFavorites, kViewRecent, kViewCount };
const wchar_t* const kViewNames[kViewCount] = {L"INTERNET", L"LAN", L"STEAM", L"FAVORITES", L"RECENT"};
const char* const kViewKeys[kViewCount] = {"internet", "lan", "steam", "favorites", "recent"};

enum : int {
    kIdView = 200,  // + view
    kIdSearch = 220, kIdHideEmpty, kIdHideFull, kIdHidePassword, kIdList, kIdFilter = 240,  // + filter (kFilterCount ids)
    kIdJoin = 250, kIdHost, kIdFavorite, kIdAddress, kIdRefresh,
    kIdMenuJoin = 260, kIdMenuFavorite, kIdMenuCopy,
};
// Button flags in GWLP_USERDATA.
constexpr LONG_PTR kCheck = 1, kOn = 2, kPrimary = 4, kTab = 8;

// Filters like the game's own server browser (saved in servers.ini as filter_<key>).
enum Filter { kFilterGameType, kFilterMap, kFilterMode, kFilterPing, kFilterMods, kFilterVersion, kFilterCount };
static_assert(kIdFilter + kFilterCount <= kIdJoin, "filter ids run into the button ids");
struct FilterChoice {
    std::string value;
    std::wstring label;
};
struct FilterDef {
    const char* key;
    int width;
    std::vector<FilterChoice> choices;
};

std::vector<FilterDef> MakeFilters() {
    std::vector<FilterDef> f(kFilterCount);
    f[kFilterGameType] = {"gametype", 150, {{"", L"All game types"}}};
    for (const auto& c : serverproto::GameTypes()) f[kFilterGameType].choices.push_back({c.id, util::Widen(c.label)});
    f[kFilterMap] = {"map", 130, {{"", L"All maps"}}};
    for (const auto& c : serverproto::Maps()) f[kFilterMap].choices.push_back({c.id, util::Widen(c.label)});
    f[kFilterMode] = {"mode", 170, {{"", L"Standard + hardcore"}, {"std", L"Standard only"}, {"hc", L"Hardcore only"}}};
    f[kFilterPing] = {"ping", 100, {{"", L"Any ping"}, {"50", L"Ping < 50"}, {"100", L"Ping < 100"},
                                    {"150", L"Ping < 150"}, {"250", L"Ping < 250"}}};
    f[kFilterMods] = {"mods", 120, {{"", L"Stock + mods"}, {"stock", L"Stock only"}, {"mods", L"Mods only"}}};
    f[kFilterVersion] = {"version", 120, {{"", L"1.7 + CoD4x"}, {"17", L"1.7 only"}, {"cod4x", L"CoD4x only"}}};
    return f;
}

enum Column { kColFav, kColName, kColMap, kColType, kColPlayers, kColPing, kColVia, kColCount };

struct Page {
    Theme theme;
    Hooks hooks;
    HWND hwnd = nullptr, list = nullptr, search = nullptr;
    HWND viewButtons[kViewCount] = {};
    HWND hideEmpty = nullptr, hideFull = nullptr, hidePassword = nullptr, favButton = nullptr, joinButton = nullptr;
    HWND hostButton = nullptr, addressButton = nullptr, refreshButton = nullptr;
    std::vector<FilterDef> filterDefs;
    HWND filters[kFilterCount] = {};
    std::string filterValue[kFilterCount];
    std::unique_ptr<browser::Engine> engine;
    std::map<std::string, Server> rows;
    std::vector<std::string> view;  // keys shown, in order
    std::vector<Saved> favorites, recent;
    std::string status[kViewCount];
    bool loaded[kViewCount] = {};
    int current = kViewInternet;
    int sortCol = kColPlayers;
    bool sortAsc = false, sortChosen = false;
    bool dirty = false, ready = false, steamStarted = false;
    unsigned jobInternet = 0, jobLan = 0, jobQuery = 0;
    std::wstring myGames;
};
Page* p = nullptr;

int S(int v) { return MulDiv(v, p->theme.dpi, 96); }

// Server names arrive as raw bytes: UTF-8 when valid, otherwise Windows-1252 (what most CoD4 servers send).
std::wstring W(const std::string& s) {
    if (s.empty()) return {};
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), static_cast<int>(s.size()), nullptr, 0) > 0)
        return util::Widen(s);
    // Not UTF-8: Western (1252) unless most letters are high bytes, which is Cyrillic (1251) text.
    int high = 0, ascii = 0;
    for (unsigned char c : s) {
        if (c >= 0xC0) ++high;
        else if ((c | 0x20) >= 'a' && (c | 0x20) <= 'z') ++ascii;
    }
    return util::Widen(s, high >= 3 && high > ascii ? 1251 : 1252);
}

// Lets Windows draw popup menus, scrollbars and the filter dropdowns dark (uxtheme ordinals, Windows 10 1809+).
void EnableDarkControls(HWND hwnd) {
    static HMODULE ux = LoadLibraryW(L"uxtheme.dll");
    if (!ux) return;
    using SetAppMode = int(WINAPI*)(int);
    using AllowWindow = BOOL(WINAPI*)(HWND, BOOL);
    using Flush = void(WINAPI*)();
    static bool once = false;
    if (!once) {
        once = true;
        if (auto f = reinterpret_cast<SetAppMode>(GetProcAddress(ux, MAKEINTRESOURCEA(135)))) f(2);  // ForceDark
        if (auto f = reinterpret_cast<Flush>(GetProcAddress(ux, MAKEINTRESOURCEA(136)))) f();
    }
    if (hwnd)
        if (auto f = reinterpret_cast<AllowWindow>(GetProcAddress(ux, MAKEINTRESOURCEA(133)))) f(hwnd, TRUE);
}

// Draws a filter dropdown entry (and the closed field) in the page colours.
void DrawFilterItem(const DRAWITEMSTRUCT* d) {
    if (d->itemID == static_cast<UINT>(-1) && !(d->itemState & ODS_COMBOBOXEDIT)) return;
    const bool field = (d->itemState & ODS_COMBOBOXEDIT) != 0;
    const bool hot = !field && (d->itemState & ODS_SELECTED);
    HBRUSH b = CreateSolidBrush(hot ? kAccent : kPanel);
    FillRect(d->hDC, &d->rcItem, b);
    DeleteObject(b);
    wchar_t text[128] = L"";
    int item = static_cast<int>(d->itemID);
    if (item < 0) item = static_cast<int>(SendMessageW(d->hwndItem, CB_GETCURSEL, 0, 0));
    if (item >= 0 && SendMessageW(d->hwndItem, CB_GETLBTEXTLEN, item, 0) < 127)
        SendMessageW(d->hwndItem, CB_GETLBTEXT, item, reinterpret_cast<LPARAM>(text));
    RECT r = d->rcItem;
    r.left += 6;
    SetBkMode(d->hDC, TRANSPARENT);
    SetTextColor(d->hDC, hot ? kBg : kText);
    HGDIOBJ old = SelectObject(d->hDC, reinterpret_cast<HFONT>(SendMessageW(d->hwndItem, WM_GETFONT, 0, 0)));
    DrawTextW(d->hDC, text, -1, &r, DT_SINGLELINE | DT_VCENTER | DT_NOPREFIX | DT_END_ELLIPSIS);
    SelectObject(d->hDC, old);
}

// The header sends its custom-draw notifications to the list, so the list is subclassed to give
// the column titles a readable colour.
LRESULT CALLBACK ListSubclass(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp, UINT_PTR, DWORD_PTR) {
    if (msg == WM_NOTIFY) {
        auto* nm = reinterpret_cast<NMHDR*>(lp);
        if (nm->code == NM_CUSTOMDRAW && nm->hwndFrom == ListView_GetHeader(hwnd)) {
            auto* cd = reinterpret_cast<NMCUSTOMDRAW*>(lp);
            if (cd->dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->dwDrawStage == CDDS_ITEMPREPAINT) {
                SetTextColor(cd->hdc, kText);
                return CDRF_DODEFAULT;
            }
            return CDRF_DODEFAULT;
        }
    }
    return DefSubclassProc(hwnd, msg, wp, lp);
}

// ---- storage ---------------------------------------------------------------------------

std::wstring FavPath() { return p->myGames + L"\\favorites.txt"; }
std::wstring RecentPath() { return p->myGames + L"\\recent-servers.txt"; }
std::wstring IniPath() { return p->myGames + L"\\servers.ini"; }

std::string IniValue(const char* key, const std::string& def) {
    std::string v = util::IniGet(util::ReadTextFile(IniPath()), key);
    return v.empty() ? def : v;
}

void IniSet(const std::map<std::string, std::string>& values) {
    std::string text = util::ReadTextFile(IniPath()), out;
    std::map<std::string, std::string> left = values;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find('\n', pos);
        if (eol == std::string::npos) eol = text.size();
        std::string line = text.substr(pos, eol - pos);
        pos = eol + 1;
        while (!line.empty() && line.back() == '\r') line.pop_back();
        size_t eq = line.find('=');
        if (eq != std::string::npos && left.count(line.substr(0, eq))) continue;
        if (!line.empty()) out += line + "\n";
    }
    for (const auto& kv : left) out += kv.first + "=" + kv.second + "\n";
    util::WriteTextFile(IniPath(), out);
}

void SaveLists() {
    util::WriteTextFile(FavPath(), serverproto::FormatSaved(p->favorites));
    util::WriteTextFile(RecentPath(), serverproto::FormatSaved(p->recent));
}

long long Now() { return static_cast<long long>(std::time(nullptr)); }

bool IsFavorite(const std::string& key) { return serverproto::Contains(p->favorites, key); }

std::string SavedName(const std::vector<Saved>& list, const std::string& key) {
    for (const Saved& s : list)
        if (s.key == key) return s.name;
    return {};
}

// ---- drawing ---------------------------------------------------------------------------

void DrawTextAt(HDC dc, const std::wstring& text, RECT r, HFONT font, COLORREF color, UINT flags) {
    SelectObject(dc, font);
    SetTextColor(dc, color);
    SetBkMode(dc, TRANSPARENT);
    DrawTextW(dc, text.c_str(), -1, &r, flags);
}

void DrawButton(const DRAWITEMSTRUCT* di) {
    wchar_t text[128];
    GetWindowTextW(di->hwndItem, text, 128);
    const LONG_PTR f = GetWindowLongPtrW(di->hwndItem, GWLP_USERDATA);
    const bool disabled = di->itemState & ODS_DISABLED;
    const bool pressed = di->itemState & ODS_SELECTED;
    HDC dc = di->hDC;
    RECT r = di->rcItem;
    if (f & kCheck) {
        FillRect(dc, &r, p->theme.bg);
        RECT box{r.left, r.top + (r.bottom - r.top - S(16)) / 2, r.left + S(16), 0};
        box.bottom = box.top + S(16);
        HBRUSH frame = CreateSolidBrush(kAccent);
        FrameRect(dc, &box, frame);
        if (f & kOn) {
            RECT inner{box.left + S(4), box.top + S(4), box.right - S(4), box.bottom - S(4)};
            FillRect(dc, &inner, frame);
        }
        DeleteObject(frame);
        DrawTextAt(dc, text, {box.right + S(8), r.top, r.right, r.bottom}, p->theme.smallFont, kText,
                   DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        return;
    }
    if (f & kTab) {
        const bool on = f & kOn;
        FillRect(dc, &r, p->theme.bg);
        DrawTextAt(dc, text, r, p->theme.text, on ? kText : kDim, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        RECT line{r.left + S(6), r.bottom - S(3), r.right - S(6), r.bottom};
        HBRUSH b = CreateSolidBrush(on ? kAccent : kPanel);
        FillRect(dc, &line, b);
        DeleteObject(b);
        return;
    }
    const bool primary = f & kPrimary;
    COLORREF fill = disabled ? kPanel : primary ? (pressed ? kAccentHi : kAccent) : (pressed ? kAccent : kPanel);
    HBRUSH br = CreateSolidBrush(fill);
    FillRect(dc, &r, br);
    DeleteObject(br);
    HBRUSH frame = CreateSolidBrush(disabled ? kPanel : kAccent);
    FrameRect(dc, &r, frame);
    DeleteObject(frame);
    DrawTextAt(dc, text, r, primary ? p->theme.button : p->theme.text,
               disabled ? kDim : primary ? RGB(16, 18, 12) : kText, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

HWND MakeButton(HWND parent, const wchar_t* text, int id, int x, int y, int w, int h, LONG_PTR flags) {
    HWND b = CreateWindowExW(0, L"BUTTON", text, WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_OWNERDRAW, S(x), S(y), S(w),
                             S(h), parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), nullptr, nullptr);
    SetWindowLongPtrW(b, GWLP_USERDATA, flags);
    return b;
}

bool IsOn(HWND b) { return GetWindowLongPtrW(b, GWLP_USERDATA) & kOn; }
void SetOn(HWND b, bool on) {
    LONG_PTR f = GetWindowLongPtrW(b, GWLP_USERDATA);
    SetWindowLongPtrW(b, GWLP_USERDATA, on ? (f | kOn) : (f & ~kOn));
    InvalidateRect(b, nullptr, FALSE);
}

// ---- small modal forms (host, password, address) -------------------------------------------

struct Field {
    enum Kind { Text, Password, Combo, Check } kind;
    std::wstring label;
    std::wstring text;                  // Text/Password: value
    std::vector<std::wstring> options;  // Combo
    int sel = 0;                        // Combo
    bool on = false;                    // Check
    HWND hwnd = nullptr;
    int labelY = 0;
};

struct Form {
    std::vector<Field>* fields;
    std::wstring intro;
    int introH = 0;
    bool done = false, ok = false;
};
Form* g_form = nullptr;

LRESULT CALLBACK FormProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(hwnd, &ps);
        RECT client;
        GetClientRect(hwnd, &client);
        FillRect(dc, &client, p->theme.bg);
        if (!g_form->intro.empty())
            DrawTextAt(dc, g_form->intro, {S(20), S(14), client.right - S(20), S(14) + g_form->introH}, p->theme.smallFont,
                       kDim, DT_LEFT | DT_WORDBREAK);
        for (const Field& f : *g_form->fields)
            if (f.kind != Field::Check)
                DrawTextAt(dc, f.label, {S(20), f.labelY, client.right - S(20), f.labelY + S(18)}, p->theme.smallFont,
                           kAccent, DT_LEFT | DT_SINGLELINE);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_DRAWITEM:
        DrawButton(reinterpret_cast<const DRAWITEMSTRUCT*>(lp));
        return TRUE;
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        SetTextColor(reinterpret_cast<HDC>(wp), kText);
        SetBkColor(reinterpret_cast<HDC>(wp), kPanel);
        return reinterpret_cast<LRESULT>(p->theme.edit);
    case WM_COMMAND:
        if (LOWORD(wp) == IDOK || LOWORD(wp) == IDCANCEL) {
            g_form->ok = LOWORD(wp) == IDOK;
            g_form->done = true;
            return 0;
        }
        if (HIWORD(wp) == BN_CLICKED) {
            HWND b = reinterpret_cast<HWND>(lp);
            if (GetWindowLongPtrW(b, GWLP_USERDATA) & kCheck) SetOn(b, !IsOn(b));
        }
        return 0;
    case WM_CLOSE:
        g_form->done = true;
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool RunForm(HWND owner, const wchar_t* title, const wchar_t* okText, std::vector<Field>& fields,
             const std::wstring& intro = L"") {
    Form form{&fields, intro};
    Form* outer = g_form;
    g_form = &form;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    const int width = 440;
    int y = 14;
    if (!intro.empty()) {
        HDC dc = GetDC(owner);
        SelectObject(dc, p->theme.smallFont);
        RECT r{0, 0, S(width - 40), 0};
        DrawTextW(dc, intro.c_str(), -1, &r, DT_LEFT | DT_WORDBREAK | DT_CALCRECT);
        ReleaseDC(owner, dc);
        form.introH = r.bottom;
        y += MulDiv(r.bottom, 96, p->theme.dpi) + 10;
    }
    const DWORD style = WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU;
    HWND hwnd = CreateWindowExW(WS_EX_DLGMODALFRAME, kFormClass, title, style, 0, 0, 10, 10, owner, nullptr, inst,
                                nullptr);
    HWND first = nullptr;
    for (Field& f : fields) {
        if (f.kind == Field::Check) {
            f.hwnd = MakeButton(hwnd, f.label.c_str(), 0, 20, y, width - 40, 24, kCheck | (f.on ? kOn : 0));
            y += 30;
        } else {
            f.labelY = S(y);
            y += 18;
            if (f.kind == Field::Combo) {
                f.hwnd = CreateWindowExW(0, WC_COMBOBOXW, L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST,
                                         S(20), S(y), S(width - 40), S(300), hwnd, nullptr, inst, nullptr);
                for (const auto& o : f.options) SendMessageW(f.hwnd, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(o.c_str()));
                SendMessageW(f.hwnd, CB_SETCURSEL, f.sel, 0);
                SetWindowTheme(f.hwnd, L"DarkMode_CFD", nullptr);
            } else {
                f.hwnd = CreateWindowExW(0, L"EDIT", f.text.c_str(),
                                         WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL |
                                             (f.kind == Field::Password ? ES_PASSWORD : 0),
                                         S(20), S(y), S(width - 40), S(26), hwnd, nullptr, inst, nullptr);
                SendMessageW(f.hwnd, EM_SETLIMITTEXT, 60, 0);
            }
            SendMessageW(f.hwnd, WM_SETFONT, reinterpret_cast<WPARAM>(p->theme.text), TRUE);
            y += 38;
        }
        if (!first) first = f.hwnd;
    }
    y += 6;
    MakeButton(hwnd, okText, IDOK, 20, y, 190, 42, kPrimary);
    MakeButton(hwnd, L"CANCEL", IDCANCEL, width - 20 - 190, y, 190, 42, 0);
    y += 42 + 18;
    RECT r{0, 0, S(width), S(y)};
    AdjustWindowRectEx(&r, style, FALSE, WS_EX_DLGMODALFRAME);
    RECT o;
    GetWindowRect(owner, &o);
    const int w = r.right - r.left, h = r.bottom - r.top;
    SetWindowPos(hwnd, nullptr, o.left + (o.right - o.left - w) / 2, o.top + (o.bottom - o.top - h) / 2, w, h,
                 SWP_NOZORDER);
    HWND top = GetAncestor(owner, GA_ROOT);
    EnableWindow(top, FALSE);
    ShowWindow(hwnd, SW_SHOWNORMAL);
    if (first) SetFocus(first);
    MSG m;
    bool quit = false;
    while (!form.done) {
        BOOL got = GetMessageW(&m, nullptr, 0, 0);
        if (got <= 0) {
            quit = true;
            break;
        }
        if (!IsDialogMessageW(hwnd, &m)) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
    }
    if (form.ok) {
        for (Field& f : fields) {
            if (f.kind == Field::Check) {
                f.on = IsOn(f.hwnd);
            } else if (f.kind == Field::Combo) {
                f.sel = static_cast<int>(SendMessageW(f.hwnd, CB_GETCURSEL, 0, 0));
            } else {
                wchar_t buf[128] = {};
                GetWindowTextW(f.hwnd, buf, 128);
                f.text = buf;
            }
        }
    }
    EnableWindow(top, TRUE);
    DestroyWindow(hwnd);
    SetForegroundWindow(top);
    g_form = outer;
    if (quit) PostQuitMessage(0);
    return form.ok;
}

// Game console values: no quotes, '+' (the command line splits on it) or ';'.
std::string Clean(const std::wstring& text) {
    std::string out;
    for (char c : util::Narrow(text))
        if (c != '"' && c != '+' && c != ';' && c != '\\' && static_cast<unsigned char>(c) >= 32) out.push_back(c);
    size_t a = out.find_first_not_of(' ');
    return a == std::string::npos ? std::string() : out.substr(a, out.find_last_not_of(' ') - a + 1);
}

// ---- the list ---------------------------------------------------------------------------

bool InView(const Server& s, int v) {
    switch (v) {
    case kViewInternet: return (s.sources & serverproto::kInternet) != 0;
    case kViewLan: return (s.sources & serverproto::kLan) != 0;
    case kViewSteam: return (s.sources & serverproto::kSteam) != 0;
    case kViewFavorites: return IsFavorite(s.key);
    case kViewRecent: return serverproto::Contains(p->recent, s.key);
    }
    return false;
}

std::wstring SearchText() {
    wchar_t buf[128] = {};
    GetWindowTextW(p->search, buf, 128);
    std::wstring t = buf;
    for (auto& c : t) c = static_cast<wchar_t>(towlower(c));
    return t;
}

const Server* Row(const std::string& key) {
    auto it = p->rows.find(key);
    return it == p->rows.end() ? nullptr : &it->second;
}

// A row for a favorite or recent entry that did not answer (yet).
Server Placeholder(const std::string& key) {
    Server s;
    s.key = key;
    if (key.rfind("steam:", 0) != 0) s.address = key;
    s.name = SavedName(p->favorites, key);
    if (s.name.empty()) s.name = SavedName(p->recent, key);
    if (s.name.empty()) s.name = key;
    return s;
}

int CompareRows(const Server& a, const Server& b, int col) {
    auto cmpStr = [](std::string x, std::string y) {
        std::transform(x.begin(), x.end(), x.begin(), ::tolower);
        std::transform(y.begin(), y.end(), y.begin(), ::tolower);
        return x < y ? -1 : x > y ? 1 : 0;
    };
    switch (col) {
    case kColFav: return int(IsFavorite(b.key)) - int(IsFavorite(a.key));
    case kColName: return cmpStr(a.name, b.name);
    case kColMap: return cmpStr(serverproto::MapLabel(a.map), serverproto::MapLabel(b.map));
    case kColType: return cmpStr(serverproto::GameTypeLabel(a.gametype), serverproto::GameTypeLabel(b.gametype));
    case kColPlayers: return a.clients - b.clients;
    case kColPing: {
        int x = a.ping < 0 ? 99999 : a.ping, y = b.ping < 0 ? 99999 : b.ping;
        return x - y;
    }
    case kColVia: return cmpStr(a.friendName, b.friendName);
    }
    return 0;
}

bool PassesFilters(const Server& s) {
    const std::string* f = p->filterValue;
    if (!f[kFilterGameType].empty() && s.gametype != f[kFilterGameType]) return false;
    if (!f[kFilterMap].empty() && s.map != f[kFilterMap]) return false;
    if (f[kFilterMode] == "std" && s.hardcore) return false;
    if (f[kFilterMode] == "hc" && !s.hardcore) return false;
    if (!f[kFilterPing].empty() && !(s.sources & serverproto::kSteam) && s.ping >= std::atoi(f[kFilterPing].c_str()))
        return false;
    if (f[kFilterMods] == "stock" && !s.mod.empty()) return false;
    if (f[kFilterMods] == "mods" && s.mod.empty()) return false;
    const bool cod4x = (s.sources & serverproto::kCod4xMaster) != 0;
    if (f[kFilterVersion] == "17" && cod4x) return false;
    if (f[kFilterVersion] == "cod4x" && !cod4x) return false;
    return true;
}

void FitColumns() {
    // Extra room goes to Server (most), Map and Game type, so a bigger window shows full names.
    RECT lc;
    GetClientRect(p->list, &lc);
    static const int base[kColCount] = {30, 270, 110, 176, 70, 60, 110};
    int total = 0;
    for (int c = 0; c < kColCount; ++c) total += S(base[c]);
    // Leave room for a vertical scrollbar only while there is none yet (the client rect excludes one).
    const bool bar = (GetWindowLongPtrW(p->list, GWL_STYLE) & WS_VSCROLL) != 0;
    const int room = lc.right - (bar ? 0 : GetSystemMetrics(SM_CXVSCROLL)) - 2;
    const int extra = room - total;
    const int mapExtra = extra > 0 ? std::min(extra / 5, S(120)) : 0;
    const int typeExtra = extra > 0 ? std::min(extra / 5, S(90)) : 0;
    ListView_SetColumnWidth(p->list, kColMap, S(base[kColMap]) + mapExtra);
    ListView_SetColumnWidth(p->list, kColType, S(base[kColType]) + typeExtra);
    const int nameWidth = S(base[kColName]) + extra - mapExtra - typeExtra;
    ListView_SetColumnWidth(p->list, kColName, std::max(nameWidth, S(160)));
}

void Rebuild() {
    p->dirty = false;
    std::string selected;
    int sel = ListView_GetNextItem(p->list, -1, LVNI_SELECTED);
    if (sel >= 0 && sel < static_cast<int>(p->view.size())) selected = p->view[sel];

    // Favorites and recent servers that did not answer are still shown, from the saved list.
    if (p->current == kViewFavorites || p->current == kViewRecent) {
        for (const Saved& s : p->current == kViewFavorites ? p->favorites : p->recent)
            if (!p->rows.count(s.key)) p->rows[s.key] = Placeholder(s.key);
    }
    const std::wstring q = SearchText();
    const bool hideEmpty = IsOn(p->hideEmpty), hideFull = IsOn(p->hideFull), hidePw = IsOn(p->hidePassword);
    const bool savedList = p->current == kViewFavorites || p->current == kViewRecent;
    std::vector<const Server*> shown;
    for (const auto& kv : p->rows) {
        const Server& s = kv.second;
        if (!InView(s, p->current)) continue;
        if (!savedList && s.responded) {
            if (hideEmpty && s.clients == 0) continue;
            if (hideFull && s.maxClients > 0 && s.clients >= s.maxClients) continue;
            if (hidePw && s.password) continue;
            if (!PassesFilters(s)) continue;
        }
        if (!q.empty()) {
            std::wstring hay = W(s.name + " " + s.map + " " + serverproto::MapLabel(s.map) + " " + s.gametype + " " +
                                 serverproto::GameTypeLabel(s.gametype) + " " + s.address + " " + s.friendName);
            for (auto& c : hay) c = static_cast<wchar_t>(towlower(c));
            if (hay.find(q) == std::wstring::npos) continue;
        }
        shown.push_back(&s);
    }
    if (savedList && !p->sortChosen) {
        const auto& order = p->current == kViewFavorites ? p->favorites : p->recent;
        auto rank = [&order](const std::string& k) {
            for (size_t i = 0; i < order.size(); ++i)
                if (order[i].key == k) return i;
            return order.size();
        };
        std::stable_sort(shown.begin(), shown.end(),
                         [&](const Server* a, const Server* b) { return rank(a->key) < rank(b->key); });
    } else {
        const int col = p->sortCol;
        const bool asc = p->sortAsc;
        std::stable_sort(shown.begin(), shown.end(), [&](const Server* a, const Server* b) {
            // Friends' games first in the Steam view, answering servers before silent ones.
            if (p->current == kViewSteam && a->friendName.empty() != b->friendName.empty()) return !a->friendName.empty();
            if (a->responded != b->responded) return a->responded;
            int c = CompareRows(*a, *b, col);
            if (c == 0) c = CompareRows(*a, *b, kColPing);
            return asc ? c < 0 : c > 0;
        });
    }
    p->view.clear();
    for (const Server* s : shown) p->view.push_back(s->key);
    ListView_SetItemCountEx(p->list, static_cast<int>(p->view.size()), LVSICF_NOSCROLL | LVSICF_NOINVALIDATEALL);
    FitColumns();
    int newSel = -1;
    for (size_t i = 0; i < p->view.size(); ++i)
        if (p->view[i] == selected) newSel = static_cast<int>(i);
    ListView_SetItemState(p->list, -1, 0, LVIS_SELECTED | LVIS_FOCUSED);
    if (newSel >= 0) ListView_SetItemState(p->list, newSel, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
    InvalidateRect(p->list, nullptr, FALSE);
    InvalidateRect(p->hwnd, nullptr, FALSE);
}

const Server* Selected() {
    int sel = ListView_GetNextItem(p->list, -1, LVNI_SELECTED);
    if (sel < 0 || sel >= static_cast<int>(p->view.size())) return nullptr;
    return Row(p->view[sel]);
}

void UpdateButtons() {
    const Server* s = Selected();
    SetWindowTextW(p->favButton, s && IsFavorite(s->key) ? L"UNFAVORITE" : L"FAVORITE");
    EnableWindow(p->favButton, s != nullptr);
    EnableWindow(p->joinButton, s != nullptr && p->ready);
}

std::wstring CellText(const Server& s, int col) {
    switch (col) {
    case kColFav: return IsFavorite(s.key) ? L"★" : L"";
    case kColName: return (s.password ? L"\U0001F512 " : L"") + W(s.name);
    case kColMap: return W(serverproto::MapLabel(s.map));
    case kColType: {
        std::wstring t = W(serverproto::GameTypeLabel(s.gametype));
        if (s.hardcore) t += L" (HC)";
        if (!s.mod.empty()) t += L" · mod";
        return t;
    }
    case kColPlayers:
        if (!s.responded) return L"—";
        return std::to_wstring(s.clients) + L"/" + std::to_wstring(s.maxClients);
    case kColPing:
        if (s.sources & serverproto::kSteam) return L"Steam";
        return s.ping >= 0 && s.responded ? std::to_wstring(s.ping) : L"—";
    case kColVia: {
        if (!s.friendName.empty()) return L"friend: " + W(s.friendName);
        if (s.sources & serverproto::kSteam) return L"Steam";
        if (s.sources & serverproto::kLan) return L"LAN";
        if (s.sources & serverproto::kCod4xMaster) return L"CoD4x";
        if (s.sources & serverproto::kInternet) return L"Internet";
        return s.responded ? L"address" : L"no reply";
    }
    }
    return L"";
}

// ---- refreshing ---------------------------------------------------------------------------

std::vector<std::string> Masters() {
    std::string m = IniValue("masters", "cod4master.activision.com:20810;cod4master.cod4x.ovh:20810");
    std::vector<std::string> out;
    size_t pos = 0;
    while (pos <= m.size()) {
        size_t semi = m.find(';', pos);
        if (semi == std::string::npos) semi = m.size();
        std::string one = m.substr(pos, semi - pos);
        if (!one.empty()) out.push_back(one);
        pos = semi + 1;
    }
    return out;
}

void SetStatus(int v, const std::string& text) {
    p->status[v] = text;
    InvalidateRect(p->hwnd, nullptr, FALSE);
}

// Drops rows that came only from this source (a fresh list replaces them).
void Forget(unsigned source) {
    for (auto it = p->rows.begin(); it != p->rows.end();) {
        it->second.sources &= ~source;
        if (source == serverproto::kInternet) it->second.sources &= ~serverproto::kCod4xMaster;
        if (it->second.sources == 0 && !IsFavorite(it->first) && !serverproto::Contains(p->recent, it->first))
            it = p->rows.erase(it);
        else
            ++it;
    }
}

bool QuerySaved() {
    std::vector<std::string> addrs;
    for (const auto* list : {&p->favorites, &p->recent})
        for (const Saved& s : *list)
            if (s.key.rfind("steam:", 0) != 0) addrs.push_back(s.key);
    if (addrs.empty()) return false;
    p->jobQuery = p->engine->Query(addrs);
    return true;
}

void Refresh(int v) {
    p->loaded[v] = true;
    switch (v) {
    case kViewInternet:
        Forget(serverproto::kInternet);
        SetStatus(v, "getting the server list from the master servers...");
        p->jobInternet = p->engine->Internet(Masters());
        break;
    case kViewLan:
        Forget(serverproto::kLan);
        SetStatus(v, "searching the local network...");
        p->jobLan = p->engine->Lan();
        break;
    case kViewSteam:
        if (!p->steamStarted) break;
        Forget(serverproto::kSteam);
        if (steamlobby::Ready()) SetStatus(v, "looking for Steam games...");
        steamlobby::Refresh();
        break;
    case kViewFavorites:
    case kViewRecent:
        SetStatus(v, "asking servers...");
        if (!QuerySaved()) {
            SetStatus(kViewFavorites, "");
            SetStatus(kViewRecent, "");
        }
        steamlobby::Refresh();
        break;
    }
    p->dirty = true;
}

void ShowView(int v) {
    p->current = v;
    p->sortChosen = false;
    if (v == kViewFavorites || v == kViewRecent) {
        p->sortCol = kColFav;
    } else {
        p->sortCol = kColPlayers;
        p->sortAsc = false;
    }
    for (int i = 0; i < kViewCount; ++i) SetOn(p->viewButtons[i], i == v);
    IniSet({{"view", kViewKeys[v]}});
    if (p->ready && !p->loaded[v]) Refresh(v);
    Rebuild();
    UpdateButtons();
}

void Merge(Server* incoming) {
    auto it = p->rows.find(incoming->key);
    if (it == p->rows.end()) {
        p->rows[incoming->key] = *incoming;
    } else {
        Server& s = it->second;
        unsigned sources = s.sources | incoming->sources;
        std::string friendName = incoming->friendName.empty() ? s.friendName : incoming->friendName;
        s = *incoming;
        s.sources = sources;
        s.friendName = friendName;
    }
    // Keep saved names current, so favorites are recognisable when the server is offline.
    for (auto* list : {&p->favorites, &p->recent})
        for (Saved& sv : *list)
            if (sv.key == incoming->key && !incoming->name.empty()) sv.name = incoming->name;
    delete incoming;
    p->dirty = true;
}

// ---- actions ---------------------------------------------------------------------------

void ToggleFavorite(const Server& s) {
    if (IsFavorite(s.key)) {
        serverproto::Remove(&p->favorites, s.key);
    } else {
        Saved e{s.key, s.name, Now()};
        p->favorites.push_back(e);
    }
    SaveLists();
    p->dirty = true;
    Rebuild();
    UpdateButtons();
}

void Join(const Server& s) {
    if (!p->ready || !p->hooks.ready()) {
        MessageBoxW(p->hwnd, L"One moment: the update check is still running.", kTitle, MB_ICONINFORMATION);
        return;
    }
    const bool steam = s.key.rfind("steam:", 0) == 0;
    if (steam && (!s.lobby || !s.owner || !s.steamPort)) {
        MessageBoxW(p->hwnd,
                    L"This Steam game is not visible right now. When the host plays again, it shows up under STEAM.",
                    kTitle, MB_ICONINFORMATION);
        return;
    }
    std::vector<std::wstring> args;
    if (s.password) {
        std::vector<Field> f = {{Field::Password, L"PASSWORD"}};
        if (!RunForm(p->hwnd, L"Password", L"JOIN", f, L"This server has a password.")) return;
        std::string pw = Clean(f[0].text);
        if (!pw.empty()) args.insert(args.end(), {L"+set", L"password", W(pw)});
    }
    std::string ini;
    if (steam) {
        ini = "join_lobby=" + std::to_string(s.lobby) + "\njoin_steam=" + std::to_string(s.owner) +
              "\njoin_ip=" + kJoinIp + "\n";
        args.insert(args.end(), {L"+connect", W(std::string(kJoinIp) + ":" + std::to_string(s.steamPort))});
    } else {
        const std::string addr = s.address.empty() ? s.key : s.address;
        const bool lan = (s.sources & serverproto::kLan) || serverproto::IsPrivateAddress(addr);
        if (!lan && cdkey::Load(p->myGames).size() < 20) {
            if (MessageBoxW(p->hwnd,
                            L"You have not set a CD key yet. Internet servers refuse you without a valid key.\n\n"
                            L"Enter your key on the PLAY tab. Connect anyway?",
                            kTitle, MB_ICONWARNING | MB_YESNO) != IDYES)
                return;
        }
        args.insert(args.end(), {L"+connect", W(addr)});
    }
    serverproto::Touch(&p->recent, {s.key, s.name, Now()}, 30);
    SaveLists();
    // One join at a time: a second start while the first is still loading gives "already running".
    static ULONGLONG lastJoin = 0;
    if (lastJoin && GetTickCount64() - lastJoin < 5000) return;
    lastJoin = GetTickCount64();
    util::Log(L"launcher", "joinen vanuit de serverlijst: " + s.key);
    Shutdown();
    if (!p->hooks.launch(args, ini)) {
        // The game did not start: Steam is needed again for the list.
        p->steamStarted = false;
    }
}

void JoinAddress() {
    std::vector<Field> f = {
        {Field::Text, L"ADDRESS (IP:PORT OR HOST NAME)"},
        {Field::Password, L"PASSWORD (IF THE SERVER HAS ONE)"},
        {Field::Check, L"Save as favorite"},
        {Field::Check, L"Connect now"},
    };
    f[2].on = p->current == kViewFavorites;
    f[3].on = true;
    if (!RunForm(p->hwnd, L"Connect to address", L"OK", f,
                 L"For example 192.168.1.10 or play.example.org:28961. Without a port, 28960 is used."))
        return;
    std::string host;
    uint16_t port;
    if (!serverproto::ParseAddress(util::Narrow(f[0].text), &host, &port)) {
        MessageBoxW(p->hwnd, L"That address is not valid. Use ip:port or a host name.", kTitle, MB_ICONWARNING);
        return;
    }
    Server s;
    s.key = s.address = host + ":" + std::to_string(port);
    const Server* known = Row(s.key);
    if (known) s = *known;
    if (s.name.empty()) s.name = s.key;
    if (f[2].on && !IsFavorite(s.key)) {
        p->favorites.push_back({s.key, s.name == s.key ? "" : s.name, Now()});
        SaveLists();
        p->jobQuery = p->engine->Query({s.key});
        p->dirty = true;
        Rebuild();
    }
    if (f[3].on) {
        std::string pw = Clean(f[1].text);
        s.password = false;  // asked above already
        std::vector<std::wstring> args;
        if (!pw.empty()) args.insert(args.end(), {L"+set", L"password", W(pw)});
        const bool lan = serverproto::IsPrivateAddress(s.key);
        if (!lan && cdkey::Load(p->myGames).size() < 20 &&
            MessageBoxW(p->hwnd,
                        L"You have not set a CD key yet. Internet servers refuse you without a valid key.\n\n"
                        L"Connect anyway?",
                        kTitle, MB_ICONWARNING | MB_YESNO) != IDYES)
            return;
        if (!p->ready) {
            MessageBoxW(p->hwnd, L"One moment: the update check is still running.", kTitle, MB_ICONINFORMATION);
            return;
        }
        args.insert(args.end(), {L"+connect", W(s.key)});
        serverproto::Touch(&p->recent, {s.key, s.name == s.key ? "" : s.name, Now()}, 30);
        SaveLists();
        Shutdown();
        if (!p->hooks.launch(args, "")) p->steamStarted = false;
    }
}

void Host() {
    if (!p->ready) {
        MessageBoxW(p->hwnd, L"One moment: the update check is still running.", kTitle, MB_ICONINFORMATION);
        return;
    }
    const auto& maps = serverproto::Maps();
    const auto& types = serverproto::GameTypes();
    const std::vector<int> sizes = {2, 4, 6, 8, 10, 12, 14, 16, 18, 24, 32};
    wchar_t user[64] = L"Player";
    DWORD n = 64;
    GetUserNameW(user, &n);

    std::vector<Field> f(7);
    f[0] = {Field::Text, L"SERVER NAME"};
    f[0].text = W(IniValue("host_name", util::Narrow(user) + "'s server"));
    f[1] = {Field::Combo, L"MAP"};
    for (size_t i = 0; i < maps.size(); ++i) {
        f[1].options.push_back(W(maps[i].label));
        if (IniValue("host_map", "mp_crash") == maps[i].id) f[1].sel = static_cast<int>(i);
    }
    f[2] = {Field::Combo, L"GAME TYPE"};
    for (size_t i = 0; i < types.size(); ++i) {
        f[2].options.push_back(W(types[i].label));
        if (IniValue("host_gametype", "war") == types[i].id) f[2].sel = static_cast<int>(i);
    }
    f[3] = {Field::Combo, L"MAX PLAYERS"};
    for (size_t i = 0; i < sizes.size(); ++i) {
        f[3].options.push_back(std::to_wstring(sizes[i]));
        if (std::atoi(IniValue("host_max", "12").c_str()) == sizes[i]) f[3].sel = static_cast<int>(i);
    }
    f[4] = {Field::Password, L"PASSWORD (EMPTY = NONE)"};
    f[5] = {Field::Combo, L"WHO CAN JOIN"};
    f[5].options = {L"Everyone: listed under STEAM and on LAN",
                    L"Steam friends only (and LAN)",
                    L"Invite only via Steam (and LAN)"};
    const std::string vis = IniValue("host_visibility", "public");
    f[5].sel = vis == "friends" ? 1 : vis == "private" ? 2 : 0;
    f[6] = {Field::Check, L"Hardcore"};
    f[6].on = IniValue("host_hardcore", "0") == "1";
    if (!RunForm(p->hwnd, L"Host a server", L"HOST", f,
                 L"You play on your own server. Steam players connect through the Steam relay, so no port forwarding "
                 L"is needed. Players outside Steam join on your IP and port 28960 (that does need port forwarding)."))
        return;
    std::string name = Clean(f[0].text);
    if (name.empty()) name = util::Narrow(user) + "'s server";
    const std::string map = maps[std::max(0, f[1].sel)].id, gt = types[std::max(0, f[2].sel)].id;
    const int max = sizes[std::max(0, f[3].sel)];
    const std::string pw = Clean(f[4].text);
    const char* visibility[] = {"public", "friends", "private"};
    const std::string visKey = visibility[std::max(0, std::min(2, f[5].sel))];
    IniSet({{"host_name", name}, {"host_map", map}, {"host_gametype", gt}, {"host_max", std::to_string(max)},
            {"host_visibility", visKey}, {"host_hardcore", f[6].on ? "1" : "0"}});

    std::vector<std::wstring> args = {L"+set", L"sv_hostname", W(name),           L"+set", L"g_gametype",
                                      W(gt),   L"+set",        L"sv_maxclients",  std::to_wstring(max),
                                      L"+set", L"scr_hardcore", f[6].on ? L"1" : L"0", L"+set",
                                      L"sv_punkbuster", L"0",  L"+set",           L"g_password", W(pw)};
    args.insert(args.end(), {L"+map", W(map)});
    util::Log(L"launcher", "hosten vanuit de serverlijst: " + map + " " + gt + ", " + visKey);
    Shutdown();
    if (!p->hooks.launch(args, "lobby_type=" + visKey + "\n")) p->steamStarted = false;
}

void CopyAddress(const Server& s) {
    std::wstring text = s.key.rfind("steam:", 0) == 0 ? W(s.name) : L"connect " + W(s.address.empty() ? s.key : s.address);
    if (!OpenClipboard(p->hwnd)) return;
    EmptyClipboard();
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, (text.size() + 1) * sizeof(wchar_t));
    if (mem) {
        memcpy(GlobalLock(mem), text.c_str(), (text.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(mem);
        SetClipboardData(CF_UNICODETEXT, mem);
    }
    CloseClipboard();
}

void ContextMenu(int x, int y) {
    const Server* s = Selected();
    if (!s) return;
    HMENU m = CreatePopupMenu();
    AppendMenuW(m, MF_STRING, kIdMenuJoin, L"Join");
    AppendMenuW(m, MF_STRING, kIdMenuFavorite, IsFavorite(s->key) ? L"Remove from favorites" : L"Save as favorite");
    if (s->key.rfind("steam:", 0) != 0) AppendMenuW(m, MF_STRING, kIdMenuCopy, L"Copy address (connect ...)");
    int cmd = TrackPopupMenu(m, TPM_RETURNCMD | TPM_RIGHTBUTTON, x, y, 0, p->hwnd, nullptr);
    DestroyMenu(m);
    s = Selected();
    if (!s) return;
    Server copy = *s;
    if (cmd == kIdMenuJoin) Join(copy);
    if (cmd == kIdMenuFavorite) ToggleFavorite(copy);
    if (cmd == kIdMenuCopy) CopyAddress(copy);
}

// ---- window ---------------------------------------------------------------------------

void PaintPage(HWND hwnd) {
    PAINTSTRUCT ps;
    HDC dc = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);
    FillRect(dc, &client, p->theme.bg);
    std::wstring status = W(p->status[p->current]);
    std::wstring count = std::to_wstring(p->view.size()) + L" listed";
    if (!p->ready) status = L"waiting for the update check...";
    if (p->view.empty() && (status.empty() || status[0] == L'0')) {
        switch (p->current) {
        case kViewFavorites: status = L"No favorites yet: select a server, click FAVORITE."; break;
        case kViewRecent: status = L"Servers you join from here appear here."; break;
        case kViewSteam: status = L"No Steam games right now: host one yourself."; break;
        case kViewLan: status = L"No servers on your local network."; break;
        default: break;
        }
    }
    DrawTextAt(dc, count, {S(18 + kViewCount * 110 + 8), S(8), client.right - S(24), S(26)}, p->theme.smallFont, kAccent,
               DT_RIGHT | DT_SINGLELINE);
    DrawTextAt(dc, status, {S(18 + kViewCount * 110 + 8), S(24), client.right - S(24), S(42)}, p->theme.smallFont, kDim,
               DT_RIGHT | DT_SINGLELINE | DT_END_ELLIPSIS);
    EndPaint(hwnd, &ps);
}

LRESULT OnNotify(NMHDR* nm) {
    if (nm->hwndFrom == p->list) {
        switch (nm->code) {
        case LVN_GETDISPINFOW: {
            auto* di = reinterpret_cast<NMLVDISPINFOW*>(nm);
            if (!(di->item.mask & LVIF_TEXT) || di->item.iItem >= static_cast<int>(p->view.size())) return 0;
            const Server* s = Row(p->view[di->item.iItem]);
            if (!s) return 0;
            static std::wstring buf;
            buf = CellText(*s, di->item.iSubItem);
            lstrcpynW(di->item.pszText, buf.c_str(), di->item.cchTextMax);
            return 0;
        }
        case LVN_ITEMCHANGED:
            UpdateButtons();
            return 0;
        case LVN_ITEMACTIVATE:  // double-click or Enter (NM_DBLCLK too would start the game twice)
            if (const Server* s = Selected()) {
                Server copy = *s;
                Join(copy);
            }
            return 0;
        case NM_RCLICK: {
            POINT pt;
            GetCursorPos(&pt);
            ContextMenu(pt.x, pt.y);
            return 0;
        }
        case LVN_COLUMNCLICK: {
            int col = reinterpret_cast<NMLISTVIEW*>(nm)->iSubItem;
            if (p->sortChosen && p->sortCol == col) {
                p->sortAsc = !p->sortAsc;
            } else {
                p->sortCol = col;
                p->sortAsc = col == kColName || col == kColMap || col == kColType || col == kColPing || col == kColVia;
            }
            p->sortChosen = true;
            Rebuild();
            return 0;
        }
        case NM_CUSTOMDRAW: {
            auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(nm);
            if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
            if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                size_t i = cd->nmcd.dwItemSpec;
                const Server* s = i < p->view.size() ? Row(p->view[i]) : nullptr;
                cd->clrTextBk = (i % 2) ? kRow : kBg;
                cd->clrText = kText;
                // Draw the selection ourselves, so it stays visible when a button has the focus.
                if (ListView_GetItemState(p->list, static_cast<int>(i), LVIS_SELECTED) & LVIS_SELECTED) {
                    cd->nmcd.uItemState &= ~(CDIS_SELECTED | CDIS_FOCUS);
                    cd->clrTextBk = RGB(86, 94, 52);  // clearly olive, readable with the normal text colour
                    return CDRF_NEWFONT;
                }
                if (s) {
                    if (!s->responded || (s->maxClients > 0 && s->clients >= s->maxClients)) cd->clrText = kDim;
                    else if (!s->friendName.empty()) cd->clrText = kFriend;
                }
                return CDRF_NEWFONT;
            }
            return CDRF_DODEFAULT;
        }
        }
    }
    return 0;
}

LRESULT CALLBACK PageProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT:
        PaintPage(hwnd);
        return 0;
    case WM_ERASEBKGND:
        return 1;
    case WM_DRAWITEM: {
        const auto* d = reinterpret_cast<const DRAWITEMSTRUCT*>(lp);
        if (d->CtlType == ODT_COMBOBOX) DrawFilterItem(d);
        else DrawButton(d);
        return TRUE;
    }
    case WM_MEASUREITEM: {
        auto* m = reinterpret_cast<MEASUREITEMSTRUCT*>(lp);
        if (m->CtlType == ODT_COMBOBOX) {
            m->itemHeight = S(20);
            return TRUE;
        }
        break;
    }
    case WM_CTLCOLOREDIT:
    case WM_CTLCOLORLISTBOX:
        SetTextColor(reinterpret_cast<HDC>(wp), kText);
        SetBkColor(reinterpret_cast<HDC>(wp), kPanel);
        return reinterpret_cast<LRESULT>(p->theme.edit);
    case WM_NOTIFY:
        return OnNotify(reinterpret_cast<NMHDR*>(lp));
    case WM_TIMER:
        if (wp == kTimerRebuild && p->dirty) Rebuild();
        return 0;
    case WM_COMMAND: {
        const int id = LOWORD(wp);
        if (id >= kIdView && id < kIdView + kViewCount) {
            ShowView(id - kIdView);
            return 0;
        }
        if (id >= kIdFilter && id < kIdFilter + kFilterCount) {
            if (HIWORD(wp) == CBN_SELCHANGE) {
                const int f = id - kIdFilter;
                const int sel = static_cast<int>(SendMessageW(p->filters[f], CB_GETCURSEL, 0, 0));
                const auto& choices = p->filterDefs[f].choices;
                p->filterValue[f] = sel >= 0 && sel < static_cast<int>(choices.size()) ? choices[sel].value : "";
                IniSet({{std::string("filter_") + p->filterDefs[f].key, p->filterValue[f]}});
                Rebuild();
            }
            return 0;
        }
        switch (id) {
        case kIdSearch:
            if (HIWORD(wp) == EN_CHANGE) Rebuild();
            return 0;
        case kIdHideEmpty:
        case kIdHideFull:
        case kIdHidePassword: {
            HWND b = reinterpret_cast<HWND>(lp);
            SetOn(b, !IsOn(b));
            IniSet({{"hide_empty", IsOn(p->hideEmpty) ? "1" : "0"},
                    {"hide_full", IsOn(p->hideFull) ? "1" : "0"},
                    {"hide_password", IsOn(p->hidePassword) ? "1" : "0"}});
            Rebuild();
            return 0;
        }
        case kIdJoin:
            if (const Server* s = Selected()) {
                Server copy = *s;
                Join(copy);
            }
            return 0;
        case kIdHost:
            Host();
            return 0;
        case kIdFavorite:
            if (const Server* s = Selected()) {
                Server copy = *s;
                ToggleFavorite(copy);
            }
            return 0;
        case kIdAddress:
            JoinAddress();
            return 0;
        case kIdRefresh:
            if (p->ready) Refresh(p->current);
            Rebuild();
            return 0;
        }
        break;
    }
    case kMsgServer:
    case kMsgSteamServer:
        Merge(reinterpret_cast<Server*>(lp));
        return 0;
    case kMsgStatus: {
        auto* s = reinterpret_cast<std::string*>(lp);
        const unsigned job = static_cast<unsigned>(wp);
        if (job == p->jobInternet) SetStatus(kViewInternet, *s);
        if (job == p->jobLan) SetStatus(kViewLan, *s);
        if (job == p->jobQuery) {
            SetStatus(kViewFavorites, "");
            SetStatus(kViewRecent, "");
        }
        delete s;
        p->dirty = true;
        return 0;
    }
    case kMsgSteamStatus: {
        auto* s = reinterpret_cast<std::string*>(lp);
        SetStatus(kViewSteam, *s);
        delete s;
        p->dirty = true;
        return 0;
    }
    case WM_DESTROY:
        KillTimer(hwnd, kTimerRebuild);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

}  // namespace

SIZE PreferredSize() { return SIZE{900, 560}; }

HWND Create(HWND parent, const Theme& theme, const Hooks& hooks, int x, int y, int w, int h) {
    static Page page;
    p = &page;
    p->theme = theme;
    p->hooks = hooks;
    p->myGames = util::MyGamesDir();
    p->favorites = serverproto::ParseSaved(util::ReadTextFile(FavPath()));
    p->recent = serverproto::ParseSaved(util::ReadTextFile(RecentPath()));

    INITCOMMONCONTROLSEX icc{sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES};
    InitCommonControlsEx(&icc);
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = PageProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = theme.bg;
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    wc.lpfnWndProc = FormProc;
    wc.lpszClassName = kFormClass;
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(WS_EX_CONTROLPARENT, kClass, L"", WS_CHILD | WS_CLIPCHILDREN, x, y, w, h, parent,
                                nullptr, inst, nullptr);
    p->hwnd = hwnd;
    p->engine = std::make_unique<browser::Engine>(hwnd, kMsgServer, kMsgStatus);
    const int W96 = MulDiv(w, 96, theme.dpi), H96 = MulDiv(h, 96, theme.dpi);

    for (int i = 0; i < kViewCount; ++i)
        p->viewButtons[i] = MakeButton(hwnd, kViewNames[i], kIdView + i, 18 + i * 110, 6, 106, 34, kTab);

    p->search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL, S(24), S(50),
                                S(280), S(26), hwnd, reinterpret_cast<HMENU>(kIdSearch), inst, nullptr);
    SendMessageW(p->search, WM_SETFONT, reinterpret_cast<WPARAM>(theme.text), TRUE);
    SendMessageW(p->search, EM_SETCUEBANNER, TRUE, reinterpret_cast<LPARAM>(L"Search by name, map or game type"));
    p->hideEmpty = MakeButton(hwnd, L"Hide empty", kIdHideEmpty, 324, 51, 140, 24,
                              kCheck | (IniValue("hide_empty", "0") == "1" ? kOn : 0));
    p->hideFull = MakeButton(hwnd, L"Hide full", kIdHideFull, 474, 51, 140, 24,
                             kCheck | (IniValue("hide_full", "0") == "1" ? kOn : 0));
    p->hidePassword = MakeButton(hwnd, L"Hide password-protected", kIdHidePassword, 624, 51, 220, 24,
                                 kCheck | (IniValue("hide_password", "0") == "1" ? kOn : 0));

    p->filterDefs = MakeFilters();
    int fx = 24;
    for (int i = 0; i < kFilterCount; ++i) {
        const FilterDef& d = p->filterDefs[i];
        HWND c = CreateWindowExW(0, WC_COMBOBOXW, L"",
                                 WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL | CBS_DROPDOWNLIST |
                                     CBS_OWNERDRAWFIXED | CBS_HASSTRINGS, S(fx), S(84),
                                 S(d.width), S(320), hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(kIdFilter + i)),
                                 inst, nullptr);
        SendMessageW(c, WM_SETFONT, reinterpret_cast<WPARAM>(theme.smallFont), TRUE);
        EnableDarkControls(c);
        SendMessageW(c, CB_SETDROPPEDWIDTH, S(std::max(d.width, 190)), 0);
        SetWindowTheme(c, L"DarkMode_CFD", nullptr);
        const std::string saved = IniValue((std::string("filter_") + d.key).c_str(), "");
        int sel = 0;
        for (size_t k = 0; k < d.choices.size(); ++k) {
            SendMessageW(c, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(d.choices[k].label.c_str()));
            if (d.choices[k].value == saved) sel = static_cast<int>(k);
        }
        SendMessageW(c, CB_SETCURSEL, sel, 0);
        p->filterValue[i] = d.choices[sel].value;
        p->filters[i] = c;
        fx += d.width + 8;
    }

    const int listTop = kListTop, listBottom = H96 - 64;
    p->list = CreateWindowExW(0, WC_LISTVIEWW, L"",
                              WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_OWNERDATA |
                                  LVS_SHOWSELALWAYS,
                              S(24), S(listTop), S(W96 - 48), S(listBottom - listTop), hwnd,
                              reinterpret_cast<HMENU>(kIdList), inst, nullptr);
    ListView_SetExtendedListViewStyle(p->list, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
    SendMessageW(p->list, WM_SETFONT, reinterpret_cast<WPARAM>(theme.text), TRUE);
    EnableDarkControls(p->list);
    SetWindowTheme(p->list, L"DarkMode_Explorer", nullptr);
    SetWindowSubclass(p->list, ListSubclass, 1, 0);
    SetWindowTheme(ListView_GetHeader(p->list), L"DarkMode_ItemsView", nullptr);
    ListView_SetBkColor(p->list, kBg);
    ListView_SetTextBkColor(p->list, kBg);
    ListView_SetTextColor(p->list, kText);
    struct {
        const wchar_t* name;
        int width;
        int fmt;
    } cols[kColCount] = {{L"★", 30, LVCFMT_CENTER},  {L"Server", 296, LVCFMT_LEFT}, {L"Map", 110, LVCFMT_LEFT},
                         {L"Game type", 150, LVCFMT_LEFT}, {L"Players", 70, LVCFMT_RIGHT}, {L"Ping", 60, LVCFMT_RIGHT},
                         {L"Via", 110, LVCFMT_LEFT}};
    for (int i = 0; i < kColCount; ++i) {
        LVCOLUMNW c{};
        c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT | LVCF_SUBITEM;
        c.pszText = const_cast<wchar_t*>(cols[i].name);
        c.cx = S(cols[i].width);
        c.fmt = cols[i].fmt;
        c.iSubItem = i;
        ListView_InsertColumn(p->list, i, &c);
    }

    const int by = H96 - 54;
    p->joinButton = MakeButton(hwnd, L"JOIN", kIdJoin, 24, by, 170, 44, kPrimary);
    p->hostButton = MakeButton(hwnd, L"HOST", kIdHost, 204, by, 140, 44, 0);
    p->favButton = MakeButton(hwnd, L"FAVORITE", kIdFavorite, 354, by, 150, 44, 0);
    p->addressButton = MakeButton(hwnd, L"ADDRESS...", kIdAddress, 514, by, 130, 44, 0);
    p->refreshButton = MakeButton(hwnd, L"REFRESH", kIdRefresh, W96 - 24 - 150, by, 150, 44, 0);

    std::string v = IniValue("view", "internet");
    int view = kViewInternet;
    for (int i = 0; i < kViewCount; ++i)
        if (v == kViewKeys[i]) view = i;
    SetTimer(hwnd, kTimerRebuild, 300, nullptr);
    ShowView(view);
    return hwnd;
}

void Resize(int w, int h) {
    if (!p) return;
    SetWindowPos(p->hwnd, nullptr, 0, 0, w, h, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    const int W96 = MulDiv(w, 96, p->theme.dpi), H96 = MulDiv(h, 96, p->theme.dpi);
    const int listTop = kListTop, by = H96 - 54;
    SetWindowPos(p->list, nullptr, S(24), S(listTop), S(W96 - 48), S(by - 10 - listTop), SWP_NOZORDER | SWP_NOACTIVATE);
    const struct {
        HWND b;
        int x, w;
    } row[] = {{p->joinButton, 24, 170}, {p->hostButton, 204, 140}, {p->favButton, 354, 150},
               {p->addressButton, 514, 130}, {p->refreshButton, W96 - 24 - 150, 150}};
    for (const auto& r : row) SetWindowPos(r.b, nullptr, S(r.x), S(by), S(r.w), S(44), SWP_NOZORDER | SWP_NOACTIVATE);
    FitColumns();
    InvalidateRect(p->hwnd, nullptr, TRUE);
}

bool SavedWindow(int* w, int* h, bool* maximized) {
    if (!p) return false;
    *w = std::atoi(IniValue("window_w", "0").c_str());
    *h = std::atoi(IniValue("window_h", "0").c_str());
    *maximized = IniValue("window_max", "0") == "1";
    return *w > 0 && *h > 0;
}

void SaveWindow(int w, int h, bool maximized) {
    if (!p) return;
    IniSet({{"window_w", std::to_string(w)}, {"window_h", std::to_string(h)}, {"window_max", maximized ? "1" : "0"}});
}

void OnReady() {
    if (!p || p->ready) return;
    p->ready = true;
    std::wstring dll = p->hooks.steamDll ? p->hooks.steamDll() : std::wstring();
    if (!dll.empty()) {
        steamlobby::Start(dll, p->hwnd, kMsgSteamServer, kMsgSteamStatus);
        p->steamStarted = true;
        SetStatus(kViewSteam, "connecting to Steam...");
    } else {
        SetStatus(kViewSteam, "steam_api.dll not found in the data file");
    }
    QuerySaved();
    if (IsWindowVisible(p->hwnd)) Refresh(p->current);
    UpdateButtons();
    InvalidateRect(p->hwnd, nullptr, FALSE);
}

void OnShown() {
    if (!p) return;
    if (p->ready && !p->loaded[p->current]) Refresh(p->current);
    SetFocus(p->list);
}

void Shutdown() {
    steamlobby::Stop();
}

}  // namespace serverstab
