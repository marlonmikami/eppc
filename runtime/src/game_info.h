/* The game this port is built for: every game-specific name and number the
 * runtime and the scripts need, in one place. For another game, change these.
 *
 * Only runtime files that need them include this header (never the generated
 * code, so editing it rebuilds a handful of files). The build and extraction
 * scripts read the same lines (tools/game_info.py), so keep the
 * `#define NAME "value"` / `#define NAME 0x...u` form. */
#ifndef EP_GAME_INFO_H
#define EP_GAME_INFO_H

#define GAME_TITLE        "Eternal Poison"        /* window title */
#define GAME_PORT_NAME    "Eternal Poison Recomp" /* window title, log, settings file header, dialogs */
#define GAME_PORT_VERSION "1.0.0-beta.3"          /* the port's version: settings menu (About), game.log */
#define GAME_SERIAL       "SLUS-21779"            /* disc serial (GS dumps) */
#ifndef GAME_ELF   /* a build for another disc sets it (CMake EP_GAME_ELF) */
#define GAME_ELF          "SLUS_217.79"           /* the game's executable on the disc */
#endif
#define GAME_ELF_SHA1     "62c2fb3a8480f35f52ea2e6276bb063ed53cb9e0"   /* the retail executable the port is built against */
#define GAME_CRC          0x2BE55519u             /* PCSX2's CRC of the executable (GS dump header, PCSX2 patches) */
#define GAME_WINDOW_CLASS "PS2PortWindow"         /* Win32 window class */
#define GAME_EXE          "Eternal Poison Recomp.exe"   /* the program's file name (CMake OUTPUT_NAME, tools/setup.py) */
#define GAME_LAUNCHER_EXE "Eternal Poison Recomp.exe"   /* the package's top program: builds the game if needed, then starts it (runtime/launcher; CMake: <build>/launcher/; tools/make_package.py) */

#endif
