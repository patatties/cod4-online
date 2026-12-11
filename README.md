# cod4-online

Call of Duty 4: Modern Warfare 1.7 als **één `.exe` met één `.dat`**: dubbelklikken en spelen, zonder installatie.

- **Stateless:** profielen, instellingen, CD-key, gedownloade servermods en logs staan in
  `Documents\My Games\Call of Duty 4 - Modern Warfare`.
- **Steam-lobby en serverbrowser** via `steam_api` met Spacewar (AppID 480), standaard via de Steam-relay (geen port forwarding).
- **Online met CD-key** op bestaande publieke servers.
- **Auto-update:** de exe controleert bij elke start deze repo en werkt zichzelf en de `.dat` incrementeel bij.
- **Versienummer** klein in het main menu, voor troubleshooting.

Deze repo bevat alleen modbestanden (mod-DLL, scripts, menu's, QoL-updates) en bouwscripts. Geen `.exe`'s en geen
spelbestanden van Activision: iedereen bouwt zijn `.exe` en `.dat` uit zijn eigen, legaal gekochte exemplaar.
De auto-update haalt alleen modbestanden uit deze repo.

Status: in ontwikkeling (versie in `VERSION`).

## Bouwen

Nodig: CMake en MinGW-w64 voor 32-bit (bijvoorbeeld WinLibs i686), of op Linux `g++-mingw-w64-i686`.

```powershell
powershell -ExecutionPolicy Bypass -File tools\build.ps1
```

Linux (cross-compile):

```sh
cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=cmake-mingw32.cmake -DCMAKE_BUILD_TYPE=Release && cmake --build build
```

## De .dat maken

1. Zet een geïnstalleerde CoD4 1.7-map klaar (DVD plus patches, of je Steam-versie).
2. Zet de mod-bestanden in `dist\mod\`: `d3d9.dll` uit de build en een 32-bit `steam_api.dll` (Steamworks SDK 1.51 of nieuwer).
3. Maak de .dat naast de exe:

```powershell
& "dist\CoD4 MW 1.7.exe" --pack "D:\CoD4-install" "dist\mod"
```

Geef de exe het icoon van je eigen `iw3mp.exe` (het icoon zelf staat niet in deze repo):

```powershell
& "dist\CoD4 MW 1.7.exe" --brand "D:\CoD4-install\iw3mp.exe" "out\CoD4 MW 1.7.exe"
```

Daarna is `CoD4 MW 1.7.exe` plus `CoD4 MW 1.7.dat` alles wat je nodig hebt.

## Hoe het werkt

- De exe pakt alleen `iw3mp.exe` en de DLL's uit naar `My Games\...\cache`. De `.iwd`, `.ff` en `.bik` blijven in de .dat.
- De mod laadt als `d3d9.dll` en stuurt Direct3D door naar Windows. Hij leest spelbestanden rechtstreeks uit de .dat en zet alle schrijfacties (profielen, config, downloads) in `My Games`. De CD-key komt versleuteld in `My Games\cdkey.dat`, niet in het register.
- **Steam (Spacewar 480):** start je een server, dan maakt de mod een Steam-lobby aan. Vrienden zien "Join game" in Steam. Steam-games verschijnen in de serverbrowser onder **Local**. Het verkeer loopt via de Steam-relay, dus port forwarding is niet nodig.
- **Online:** de tab Internet werkt zoals altijd met je eigen CD-key.
