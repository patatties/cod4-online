// Small byte patches in iw3mp.exe 1.7 (build 568). Each patch checks the original bytes
// first, so another exe version is left alone.
#include "patches.h"

#include <windows.h>

#include <cstring>
#include <string>

#include "../common/util.h"

namespace patches {
namespace {

bool Patch(uintptr_t at, const unsigned char* expect, size_t n, const unsigned char* with, size_t m,
           const char* what) {
    auto* p = reinterpret_cast<unsigned char*>(at);
    if (std::memcmp(p, expect, n) != 0) {
        util::Log(L"mod", std::string("patch overgeslagen (andere exe-versie?): ") + what);
        return false;
    }
    DWORD old;
    VirtualProtect(p, m, PAGE_EXECUTE_READWRITE, &old);
    std::memcpy(p, with, m);
    VirtualProtect(p, m, old, &old);
    FlushInstructionCache(GetCurrentProcess(), p, m);
    util::Log(L"mod", std::string("patch toegepast: ") + what);
    return true;
}

}  // namespace

void Apply() {
    // PunkBuster no longer exists. Skip the "MPUI_NOPUNKBUSTER" popup and console error when
    // its client/server init fails; PunkBuster simply stays off, as when the init failed before.
    //   5776c1: test al,al / jne +0A / mov eax,"MPUI_NOPUNKBUSTER"   -> jmp +0A
    //   5776d4: test al,al / jne +19 / push "Unable to initialize..." -> jmp +19
    static const unsigned char kClient[] = {0x84, 0xC0, 0x75, 0x0A, 0xB8, 0xCC, 0x2E, 0x6D, 0x00};
    static const unsigned char kServer[] = {0x84, 0xC0, 0x75, 0x19, 0x68, 0xA0, 0x52, 0x6F, 0x00};
    static const unsigned char kJmp[] = {0xEB};
    if (std::memcmp(reinterpret_cast<void*>(0x5776C1), kClient, sizeof(kClient)) == 0 &&
        std::memcmp(reinterpret_cast<void*>(0x5776D4), kServer, sizeof(kServer)) == 0) {
        Patch(0x5776C3, kClient + 2, 1, kJmp, 1, "geen PunkBuster-melding (client)");
        Patch(0x5776D6, kServer + 2, 1, kJmp, 1, "geen PunkBuster-melding (server)");
    } else {
        util::Log(L"mod", "PunkBuster-patch overgeslagen: onbekende iw3mp.exe");
    }
}

}  // namespace patches
