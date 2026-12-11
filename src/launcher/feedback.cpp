// Feedback and logs to the project's Discord channel through a webhook.
#include "feedback.h"

#include <windows.h>
#include <winhttp.h>

#include <cstdio>

#include "../common/util.h"

namespace feedback {
namespace {

std::wstring g_url =
    L"https://discord.com/api/webhooks/1580896118156304509/"
    L"bFs_fXFQ3ra7eYIPb2fuxvj-Zdg5buqu8iQvv9r-RpZ2Z7xmE9YJ4UWbIrjjZfXnqQi0";

constexpr uint64_t kTailBytes = 1024 * 1024;

std::string JsonEscape(const std::string& s) {
    std::string out;
    for (unsigned char c : s) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) {
                char buf[8];
                std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                out += buf;
            } else {
                out += static_cast<char>(c);
            }
        }
    }
    return out;
}

// Copies the last kTailBytes of a file.
bool CopyTail(const std::wstring& from, const std::wstring& to) {
    HANDLE in = CreateFileW(from.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING, 0,
                            nullptr);
    if (in == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    GetFileSizeEx(in, &size);
    LARGE_INTEGER start{};
    start.QuadPart = size.QuadPart > static_cast<LONGLONG>(kTailBytes) ? size.QuadPart - kTailBytes : 0;
    SetFilePointerEx(in, start, nullptr, FILE_BEGIN);
    std::string buf(static_cast<size_t>(size.QuadPart - start.QuadPart), '\0');
    DWORD got = 0;
    bool ok = buf.empty() || ReadFile(in, buf.data(), static_cast<DWORD>(buf.size()), &got, nullptr);
    CloseHandle(in);
    buf.resize(got);
    return ok && util::WriteTextFile(to, buf);
}

}  // namespace

std::wstring WebhookUrl() { return g_url; }

void SetWebhookUrl(const std::string& url) {
    if (url.rfind("https://discord.com/api/webhooks/", 0) == 0 && url.size() < 300 &&
        url.find_first_of(" \"<>") == std::string::npos)
        g_url = util::Widen(url);
}

std::vector<std::pair<std::wstring, uint64_t>> LogFiles(const std::wstring& myGames) {
    std::vector<std::pair<std::wstring, uint64_t>> out;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((myGames + L"\\logs\\*.log").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        uint64_t size = (static_cast<uint64_t>(fd.nFileSizeHigh) << 32) | fd.nFileSizeLow;
        out.emplace_back(fd.cFileName, size < kTailBytes ? size : kTailBytes);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return out;
}

bool ZipLogs(const std::wstring& myGames, const std::wstring& zipPath) {
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const std::wstring stage = std::wstring(tmp) + L"cod4online-feedback";
    util::CreateDirs(stage);
    for (const auto& f : LogFiles(myGames)) CopyTail(myGames + L"\\logs\\" + f.first, stage + L"\\" + f.first);
    DeleteFileW(zipPath.c_str());
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    const std::wstring tar = std::wstring(sys) + L"\\tar.exe";
    std::wstring cmd = L"\"" + tar + L"\" -a -c -f \"" + zipPath + L"\" -C \"" + stage + L"\" .";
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
    for (const auto& f : LogFiles(myGames)) DeleteFileW((stage + L"\\" + f.first).c_str());
    RemoveDirectoryW(stage.c_str());
    return code == 0 && util::FileExists(zipPath);
}

bool Send(const std::string& text, const std::wstring& zipPath, std::string* err) {
    URL_COMPONENTS uc{};
    uc.dwStructSize = sizeof(uc);
    wchar_t host[128], path[512];
    uc.lpszHostName = host;
    uc.dwHostNameLength = 128;
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = 512;
    if (!WinHttpCrackUrl(g_url.c_str(), 0, 0, &uc)) {
        *err = "ongeldige webhook";
        return false;
    }
    std::string content = text.size() > 1800 ? text.substr(0, 1800) + "..." : text;
    const std::string boundary = "----cod4online7d1f3a9c";
    std::string body;
    body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"payload_json\"\r\n"
            "Content-Type: application/json\r\n\r\n";
    body += "{\"username\":\"cod4-online feedback\",\"allowed_mentions\":{\"parse\":[]},\"content\":\"" +
            JsonEscape(content) + "\"}\r\n";
    if (!zipPath.empty()) {
        std::string zip = util::ReadTextFile(zipPath);
        if (zip.size() > 9 * 1024 * 1024) {
            *err = "logs te groot";
            return false;
        }
        body += "--" + boundary + "\r\nContent-Disposition: form-data; name=\"files[0]\"; filename=\"logs.zip\"\r\n"
                "Content-Type: application/zip\r\n\r\n" + zip + "\r\n";
    }
    body += "--" + boundary + "--\r\n";

    HINTERNET session = WinHttpOpen(L"cod4-online-feedback", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME,
                                    WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session)
        session = WinHttpOpen(L"cod4-online-feedback", WINHTTP_ACCESS_TYPE_DEFAULT_PROXY, WINHTTP_NO_PROXY_NAME,
                              WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) {
        *err = "geen netwerk";
        return false;
    }
    WinHttpSetTimeouts(session, 5000, 5000, 60000, 30000);
    HINTERNET conn = WinHttpConnect(session, std::wstring(host, uc.dwHostNameLength).c_str(), uc.nPort, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"POST", std::wstring(path, uc.dwUrlPathLength).c_str(), nullptr,
                                              WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                         : nullptr;
    std::wstring headers = L"Content-Type: multipart/form-data; boundary=" + util::Widen(boundary);
    DWORD status = 0;
    if (req && WinHttpSendRequest(req, headers.c_str(), static_cast<DWORD>(-1), body.data(),
                                  static_cast<DWORD>(body.size()), static_cast<DWORD>(body.size()), 0) &&
        WinHttpReceiveResponse(req, nullptr)) {
        DWORD len = sizeof(status);
        WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX,
                            &status, &len, WINHTTP_NO_HEADER_INDEX);
    }
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    const bool ok = status >= 200 && status < 300;
    if (!ok) *err = status ? "Discord gaf code " + std::to_string(status) : std::string("geen verbinding met Discord");
    util::Log(L"launcher", ok ? "feedback verstuurd" : "feedback versturen mislukt: " + *err);
    return ok;
}

}  // namespace feedback
