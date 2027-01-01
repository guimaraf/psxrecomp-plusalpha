# Player files

The player's files go to folders beside the executable, never to the folder root
(the cache of verified disc hashes stays in the user profile):

| Folder | Files |
|---|---|
| `config/` | `settings.toml`, `input.ini`, `keybinds.ini`, `config.ini`, `launcher-window.ini`, `mods.toml` (Mods tab choices), `bios.cfg`, `disc.cfg`, `netplay_secret` (online account), `netplay_lan_lobby.txt`, `moderation.ini` (ignored and blocked players) |
| `saves/` | Memory cards and save states, when `game.toml` names this folder, and `gametime.save` on Windows |
| `logs/` | `psx_last_run_report.json`, `psx_crash.txt`, `psx_cps_exit_trace.json`, `psx_freeze_heartbeat_<pid>.json`, `psx_freeze_dump_*.json` |

`netplay_secret` identifies the player's online account. It must never be in a
package or a bug report.

## Files from earlier versions

`organize_player_files()` runs at the start of `main()`, before any setting is
read. It creates the three folders and moves what earlier versions left in the
root. `mods/state.toml` becomes `config/mods.toml`. When both places have the
file, the one in the new folder is used and the old one is left alone. Of the
heartbeats and the freeze dumps, the five newest of each are kept.

Relative paths inside `settings.toml`, `bios.cfg` and `disc.cfg` are still
relative to the game folder, not to `config/`.

If `logs/` cannot be created, reports go to the working directory.

## Folder names with accents

The Windows executable carries `runtime/utf8.manifest`, which makes narrow paths
UTF-8 (Windows 10 1903 or later). Without it, `fopen(path.string())` fails in a
folder such as `C:\Users\João`.
