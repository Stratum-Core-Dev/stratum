# STRATUM v1.0.0 — Open Formats & CLI Reference

## 1. `.stratum` Profile Format

Plain UTF-8 INI-like manifest describing virtual mount roots, Copy-on-Write overwrite directories, and priority-ordered mod layers (**top = highest priority**).

```ini
# STRATUM Multi-Engine Profile (my_profile)
# engine=fallout4
# game_name=Fallout 4

[root]
virtual=D:\SteamLibrary\steamapps\common\Fallout 4
overwrite=D:\STRATUM\profiles\my_profile\overwrite\Root
isolate=0

[root]
virtual=D:\SteamLibrary\steamapps\common\Fallout 4\Data
overwrite=D:\STRATUM\profiles\my_profile\overwrite\Data
fork_overwrite=D:\STRATUM\profiles\my_profile\overwrite\ForkData
isolate=0
# --- USER FORK STRATA (Anti-Rule-11 Protected) ---
fork_layer=D:\STRATUM\profiles\my_profile\user_fork\My_Custom_Armor
#disabled_fork_layer=D:\STRATUM\profiles\my_profile\user_fork\Optional_Patch
# --- BASE PACK STRATA (Managed by StratumPack) ---
layer=D:\STRATUM\mods\Base_Textures
#disabled_layer=D:\STRATUM\mods\Optional_Weather

[root]
virtual=C:\Users\Player\Documents\My Games\Fallout4
overwrite=D:\STRATUM\profiles\my_profile\profile\Documents
isolate=1

[root]
virtual=C:\Users\Player\AppData\Local\Fallout4
overwrite=D:\STRATUM\profiles\my_profile\profile\AppData
isolate=1
```

- `isolate=1`: Completely shields the real host directory (e.g. `Documents`, `AppData`) so writes and directory listings stay strictly inside the profile sandbox.
- `fork_layer=` / `fork_overwrite=`: Preserved automatically across `StratumPack apply-delta` updates; muted cleanly via `StratumRun --clean-base` (which also activates the `_CleanTest` Save Shield).

---

## 2. Open Multi-Engine Catalog (`engines/catalog.json`)

Add any new PC game without recompiling STRATUM by appending an object to `engines/catalog.json`:

```json
{
  "id": "mygame",
  "displayName": "My RPG Game",
  "shortTag": "MRPG",
  "engineFamily": "Unreal Engine 5",
  "steamAppId": 1234560,
  "gogGameId": "",
  "mainExeRel": "Game\\Binaries\\Win64\\MyGame.exe",
  "seExeRel": "",
  "scriptExtenderName": "UE4SS",
  "modsMountRel": "Game\\Content\\Paks\\~mods",
  "loadOrderFormat": "pak_alpha",
  "docsVirtSuffix": "Documents\\My Games\\MyGame",
  "appDataVirtSuffix": "MyGame\\Saved",
  "crashParsers": ["stratum_abort"]
}
```

- Set `"modsMountRel": ""` for games whose mods mount directly over the Game Root directory (like Cyberpunk 2077 REDengine 4).

---

## 3. Shareable Profile Code (`STRATUM-1-<TAG>-<SHORT4>-<B64URL>`)

- Header: `STRATUM-1-<GAME_TAG>-<SHORT_ID>-<BASE64URL>`
- Binary envelope: `[version: u8 = 1][flags: u8 (0=raw, 1=XPRESS_HUFF)][rawLen: u32 LE][sha256_32: u32 LE][payload...]`
- `sha256_32` is computed over `[flags || uncompressed_json || payload_bytes]`, preventing both corruption and trailing-bit malleability.

---

## 4. Native CLI Binaries

```powershell
# Launch any executable inside a STRATUM VFS sandbox
StratumRun.exe [--quiet] [--wait-tree] [--clean-base] <profile.stratum> <StratumVFS_x64.dll> <target.exe> [args...]

# Compile a modpack into a deduplicated CAS repository
StratumPack.exe compile --name MyPack --version 1.0 --game "<GameDir>" --mods "<ModsDir>" --out "<OutRepo>" [--manifest-only] [--lzms]

# Install a compiled modpack (0-byte NTFS hardlinks for raw assets)
StratumPack.exe install --repo "<RepoDir>" --target "<InstallDir>" --game "<GameDir>" --hardlink

# Verify SHA-256 integrity and self-heal corrupted/missing files from CAS
StratumPack.exe verify --target "<InstallDir>" --game "<GameDir>" [--repair --repo "<RepoDir>"]

# Generate and apply atomic binary deltas (v1.0 -> v2.0, preserves saves + User Fork!)
StratumPack.exe diff --old "<v1_manifest.json>" --new "<v2_manifest.json>" --repo "<v2_repo>" --out "<delta_dir>"
StratumPack.exe apply-delta --delta "<delta_dir>" --target "<InstallDir>" --game "<GameDir>" --hardlink

# Manage User Fork layers from CLI
StratumPack.exe fork-add --profile "<file.stratum>" --mod "<ModDir>" [--copy]
StratumPack.exe fork-list --profile "<file.stratum>"
```
