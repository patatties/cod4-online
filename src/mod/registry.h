#pragma once

#include <string>

namespace registry {

// Answers the game's registry reads (CD-key, install path) from the profile folder.
bool Install(const std::wstring& homeDir, const std::wstring& installPath);

bool HasCdKey();

}  // namespace registry
