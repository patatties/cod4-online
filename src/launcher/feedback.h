#pragma once

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace feedback {

// Where feedback goes: a Discord webhook (public on purpose; it can only post messages).
// The release manifest can replace it with a "feedback <url>" line.
std::wstring WebhookUrl();
void SetWebhookUrl(const std::string& url);

// The log files that "send logs" would include: name and size in bytes.
std::vector<std::pair<std::wstring, uint64_t>> LogFiles(const std::wstring& myGames);

// Zips the logs (the last 1 MB of each, so the zip stays far below Discord's upload limit).
bool ZipLogs(const std::wstring& myGames, const std::wstring& zipPath);

// Posts the message (and the zip, when given) to the webhook. err gets a short reason.
bool Send(const std::string& text, const std::wstring& zipPath, std::string* err);

}  // namespace feedback
