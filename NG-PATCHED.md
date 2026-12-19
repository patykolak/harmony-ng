# Harmony-NG 4.0.0 + patykolak's patches

This branch is the build running on my Harmony Hub and Harmony Elite: Harmony-NG 4.0.0
(`c35276bc`, the official v4.0.0 bundle of 18 Dec 2026) with the patches below. The Hub and the
Elite both run Linux 6.18.65.

| Patch | Commit | Proposed upstream |
|---|---|---|
| IR from the Elite's own emitter: `controlPort` bit 3 (`8` remote only, `9` Hub + remote), `RF_MSG_IR_CODE` 0x38 / `RF_MSG_IR_PLAY` 0x39, `caps3` 0x01 | `daeee767`, fixes `a9e55a76`, `956f42c7` | iranl/harmony-ng#682, driver bug #786 |
| Command states on the remote's buttons: API 13.4 `commands`, `RF_MSG_UI_STATE`, `caps3` 0x02 | `ba3d675c` | discussion iranl/harmony-ng#351 |
| Now playing band on the activity screen: API 13.4 `title` / `artist`, `RF_MSG_NOW_PLAYING` 0x3A, `caps3` 0x04 | `7553511e` | iranl/harmony-ng#787 |

The Home Assistant side is in `patykolak/ha-harmony-ng`, branch `ng-patched` (integration 0.1.18
with command states, now playing and a 0.25 s coalescing).

The same features, rebased on upstream `main` for pull requests, are the branches
`feat/remote-ir` → `feat/command-states` → `feat/now-playing` (each on the one before).

## Notes

- `remote_ui` sends an IR pattern in one `write()`: on Linux 6.18 a second queued buffer never starts
  (#786).
- Do not use the Hub's online update: it replaces the patched binaries. Build this branch and
  deploy it with `build/deploy_hub.py` (Hub) and `deploy_remote.py` (remote, over USB).
- A custom icon is recoloured by `remote_ui` where it is near black (r+g+b < 100); logos for
  favourites keep their darkest pixels at about RGB 40.
- Restart the remote from Settings, System, Reboot Remote. Holding Off on battery switches it off.
