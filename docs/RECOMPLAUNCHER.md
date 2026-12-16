# RecompLauncher support (2026-12-12)

[RecompLauncher](https://recomplauncher.com) installs recomps from their GitHub releases, sets
them up from the player's disc ("Easy Setup"), shows their settings on the game's page and
backs up their saves. Its rules: https://github.com/elripalda/RecompLauncher/tree/main/docs
(DEVELOPERS.md; the checklist: https://recomplauncher.com/sdk-files/recomplauncher-agent.md).

## What we ship

- `recomplauncher.json` (repo root; tools/make_package.py puts it at the top of the package, so
  every release zip has it). Validated against the launcher's schema (recomplauncher.schema.json
  in their docs folder; 0 errors, 2026-12-12). Keep it in step with game.ini keys
  (runtime/src/config.c) when settings are added or renamed.
  - `inputs.game`: the .iso, checked by serial (`ids: SLUS-21779`; the undub has the same).
    No `dumps`: no Redump size / CRC32 verified for it.
  - `prepare`: `Eternal Poison Recomp.exe --prepare --iso=<image>`, `keeps_copy` (an update
    rebuilds from game/data without the disc), `done`: game/<GAME_EXE> and port_version.txt.
  - Button Prompts has no Nintendo choice until those pictures ship (add it back then; the
    game's own menu offers it by itself once mods/prompts_nintendo is there).
  - `start`: the launcher exe, no arguments. `saves`, `folders` (game, saves, logs, screenshots,
    mods) and three folder buttons; `config` game.ini (INI, `Section/key`); twelve settings in
    Video / Gameplay / Advanced; `system`: Windows 10, D3D11 feature level 11_0.
- The release zip is named `...-<version>-Windows-x64.zip` (RecompLauncher picks downloads by
  system and processor in the name).

## What the launcher exe does for it (runtime/launcher/launcher.c)

- `--prepare [--iso=<image>]`: the setup without a window. stdout: `progress 0.42 text` lines,
  `progress 1 Already built` when the game is current, `wrong-input game <why>` (exit 1) when
  the disc is wrong, otherwise the reason last (exit 1). game/setup.log as before.
- With `RECOMPLAUNCHER=1` (set for the game and the step): it waits for the game and returns its
  exit code (RecompLauncher follows the process for play time and the save backup), and keeps
  setup/ (333 MB) instead of deleting it, so updates can rebuild.
- The game ignores `[Video] shader_cache` under `RECOMPLAUNCHER=1` (it writes to
  %LOCALAPPDATA%, outside the game's folder).
- Big Picture mode (`RECOMPLAUNCHER_MODE=bigpicture`) always starts fullscreen (gfx.c); the
  desktop mode follows `[Video] fullscreen` (on by default).
- `RECOMPLAUNCHER_PAD` is no longer used (2026-12-15): the button prompts' default, Auto,
  follows the controller the game itself sees (host_pad.c). Until then, a first start with
  `RECOMPLAUNCHER_PAD=xbox` turned the Xbox prompts on.
- Without these, nothing changed for players who start the exe themselves.

Checked 2026-12-12 on a package (build/rl_test, deleted): the Japanese disc refused with
`wrong-input`, the USA disc built (81 s), a second run "Already built", an update without the
disc rebuilt from game/data, and the game started with `RECOMPLAUNCHER=1` was waited for.
Not tried: RecompLauncher itself, Linux / Steam Deck through Proton (the setup runs Python and
clang there; untested).

## Not done (their "Recomp Standards")

- CHD disc images (only .iso is read; libchdr, BSD): medium.
- One data folder (`RECOMPLAUNCHER_DATA` / `{data}`): everything is written in game/ inside the
  install, which the rules allow; moving it is a bigger change and a saves move.
- Linux / Mac builds; Recomp Achievements.
- Listing: the port is not in their catalog yet (submit at https://recomplauncher.com/submit).
