#pragma once

#include <string>

namespace update {

// Fetches the latest mod manifest from GitHub and appends changed mod files to the .dat.
// Never blocks the game for long: every network step times out after a few seconds,
// and any failure leaves the .dat as it was.
void CheckAndApply(const std::wstring& datPath, const std::wstring& myGames);

}  // namespace update
