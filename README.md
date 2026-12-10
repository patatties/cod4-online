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
