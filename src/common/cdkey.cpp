#include "cdkey.h"

#include <windows.h>
#include <wincrypt.h>

#include "util.h"

namespace cdkey {

std::string Load(const std::wstring& myGames) {
    std::string blob = util::ReadTextFile(myGames + L"\\cdkey.dat");
    if (blob.empty()) return {};
    DATA_BLOB in{static_cast<DWORD>(blob.size()), reinterpret_cast<BYTE*>(blob.data())}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::string key(reinterpret_cast<char*>(out.pbData), out.cbData);
    LocalFree(out.pbData);
    return key;
}

bool Save(const std::wstring& myGames, const std::string& key) {
    DATA_BLOB in{static_cast<DWORD>(key.size()), reinterpret_cast<BYTE*>(const_cast<char*>(key.data()))}, out{};
    if (!CryptProtectData(&in, L"cod4-online cd-key", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out))
        return false;
    bool ok = util::WriteTextFile(myGames + L"\\cdkey.dat",
                                  std::string(reinterpret_cast<char*>(out.pbData), out.cbData));
    LocalFree(out.pbData);
    return ok;
}

std::string Normalise(const std::string& key) {
    std::string out;
    for (char c : key) {
        if (c >= 'a' && c <= 'z') c = static_cast<char>(c - 'a' + 'A');
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) out.push_back(c);
    }
    return out;
}

}  // namespace cdkey
