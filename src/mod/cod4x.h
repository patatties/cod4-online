#pragma once

#include <string>

namespace cod4x {

// Loads the official CoD4x client DLL (downloaded by the launcher from the CoD4x GitHub
// releases, SHA-256 checked) so CoD4x servers can be joined. Its save path, normally
// %LOCALAPPDATA%\CallofDuty4MW, is moved into My Games. Must run before the game's WinMain.
bool Load(const std::wstring& dllPath, const std::wstring& home);

// "CoD4x 21.8" when loaded, empty otherwise.
std::wstring Label();

}  // namespace cod4x
