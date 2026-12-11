#pragma once

#include <string>

namespace cdkey {

// The CD-key lives in MyGames\cdkey.dat, encrypted per Windows user with DPAPI.
std::string Load(const std::wstring& myGames);
bool Save(const std::wstring& myGames, const std::string& key);

// Uppercase, keep letters and digits only ("ABCD-EFGH..." -> "ABCDEFGH...").
std::string Normalise(const std::string& key);

}  // namespace cdkey
