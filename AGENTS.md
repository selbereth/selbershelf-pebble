# Agent instructions: selbershelf-pebble

The Pebble watchapp for Selbershelf (the Audiobookshelf fork). It starts the book played most recently, pauses it, skips, changes the
volume and speed, and shows the book, chapter and progress. The phone app is a separate repo:
`audiobookshelf-app` (package `com.selbereth.audiobookshelf`, debug `com.selbereth.audiobookshelf.debug`).
Never commit or push unless asked. Never run `ssh`.

## The watch only sends commands and shows what the phone sends

- The watch sends a command (a button press, a list choice) and draws the state the phone sends back. It makes no decision about
  playback, lists, speed or what is saved. Do not put phone logic in `src/c/main.c`.
- The meaning of every message is in the phone repo: `utils/pebble/protocol.js` (keys, commands, states, the UUID) and the core
  (`utils/core/modules/pebble.js`, with the shared logic in `utils/pebble/hub.js`). A change of meaning starts there, then the watch
  follows.
- A command the watch sends must already exist in `protocol.js` (`CMD`) and in the core. The core has no chapter command and no
  boost command. `utils/pebble/regression.test.js` asserts the exact command list, so the watch cannot send one that the core does
  not know.

## Branches

Work goes straight into `main`; no feature branch is required. A change that also touches the phone app is committed in both repos
together. Do not push or merge unless the user has asked in this session.

## What must stay in sync with the phone app

Change both repos together for each of these:

- **UUID**: `package.json` `uuid` = `WATCHAPP_UUID` in `utils/pebble/protocol.js` and `PebbleProtocol.kt`.
- **Message keys**: `package.json` `pebble.messageKeys` = `KEY` in `protocol.js` (the ids 0 to 19). `main.c` reads them as
  `MESSAGE_KEY_<name>`, generated at build time. After changing `messageKeys`, run `pebble clean` before `pebble build`.
- **Command and state numbers**: the `#define CMD_*` and `STATE_*` in `src/c/main.c` = `CMD` and `STATE` in `protocol.js`.
- **Android app ids**: `pebble.companionApp.android.apps`. The Pebble app uses the **first installed** one, so the debug id is listed first.

Phone side, for reference: `android/app/src/main/java/com/audiobookshelf/app/pebble/` (`PebbleListenerService.kt`, `PebbleHost.kt`,
`CorePebble.kt`, `PebbleProtocol.kt`). The phone's `AndroidManifest.xml` binds `PebbleListenerService` to the action
`io.rebble.pebblekit2.RECEIVE_DATA_FROM_WATCH`. `README.md` in this repo has the user-facing description.

## Working on it

- Watch screen: status, book, chapter (`17/88 name`), time (`1:23 / 8:10`), progress bar. Select plays or pauses (a spinner replaces the
  icon while a book starts). Up and Down skip; holding them changes the volume (the arrow becomes + or -). Hold Select opens the menu;
  in the speed screen Up and Down change the speed by 0.1. The header of `src/c/main.c` describes the buttons.
- Icons are 24x24 white shapes on transparent (black ones are invisible on the action bar).
- The phone sends a status on its own whenever the player changes (it polls once a second while the watchapp is open).
- The phone sends lists in pages (`MAX_ROWS` 30 in `main.c`); the watch waits up to `LIST_ANSWER_MS` for the server.
- `pebble send-app-message --uint 1=2 4=5025 --string 2="Title"` acts as the phone: put all keys of one type after ONE flag (a repeated
  flag keeps only the last), numeric keys only.
- Build with the `pebble` tool and the ARM toolchain on PATH.
- A real watch is paired through the Pebble (Core Devices) app on a phone. Install with `ANDROID_SERIAL=<serial> pebble install --adb`, only
  when the user asks for the physical phone. It often fails once with "Connection to remote host was lost" right after the phone app was
  reinstalled: retry, then close and reopen the watchapp.

## Build, emulator and pairing

This repo is the watchapp (C, targets emery, basalt, diorite, flint). Run it in the Pebble emulator on macOS arm64. The recipes below were
verified 2026-10-12 (basalt, and emery and diorite for the screens); they were not re-run for this update. Flint has not been run.

One-time setup (ask the user first: it downloads a few hundred MB):
```sh
brew install node libpng uv
uv tool install pebble-tool --python 3.13   # 3.10-3.13 only; 3.14 unsupported; 3.11 fails with "SRE module mismatch"
pebble sdk install latest                   # 4.33.1 at the time of writing
curl -LsSf https://github.com/coredevices/PebbleOS-SDK/releases/latest/download/pebbleos-sdk-installer.sh -o installer.sh
sh installer.sh --defaults                  # read installer.sh first; installs the PebbleOS SDK
```
The PebbleOS SDK supplies `qemu-pebble` (the emulator) and the ARM compiler; `pebble sdk install` alone does not. Do not use the
Homebrew `pebble/pebble-sdk` tap: its `pebble-qemu` formula is from 2016 and Intel-only.

Every shell:
```sh
export PATH="<pebble tool folder>:$PATH"          # the pebble command
. <PebbleOS SDK folder>/env.sh             # qemu-pebble and arm-none-eabi-gcc
pebble build                     # writes build/pebble.pbw
pebble install --emulator basalt              # also emery, diorite, flint
pebble screenshot --no-open --emulator basalt "$TMPDIR/shot.png"   # then Read the PNG
pebble emu-button click select --emulator basalt
pebble logs --emulator basalt
pebble kill && pebble wipe                    # emulator stuck, stale app, or "TimeoutError" on install
```

- Emulator keys: Q back, W up, S select, X down. Add `--vnc` when there is no display.
- Without a phone the app shows "No answer. Is the Pebble app connected and Audiobookshelf installed?". That is the app working without
  the Android companion, not a crash.
- The JS companion (`pkjs`) is not used by this app: there is no `src/pkjs`, so the messages go to the Android app.
- To act as the phone without the Android side: `pebble send-app-message --emulator emery --uint 1=<state 0-4> --string 2="<title>"`.
  `pebble emu-button click <up|select|down>` works only in this mode: it restarts `pypkjs`, which takes the one Pebble connection.
- If `qemu-pebble` is "not found" in a shell that did not source `env.sh`: `export PEBBLE_QEMU_PATH=<PebbleOS SDK folder>/qemu/bin/qemu-pebble`.

### Pairing the Pebble emulator with an Android emulator

This runs the whole chain: watch app (Pebble emulator) -> Core Devices app (Android emulator) -> `PebbleListenerService` in the debug
app. The Core Devices app is not on F-Droid, and the Play Store on the emulator needs a Google sign-in, so build it from source:
`git clone https://github.com/coredevices/mobileapp` (a full clone, so the `git describe` version works), copy
`androidApp/src/google-services-dummy.json` to `google-services.json`, put `sdk.dir=...` in `local.properties`, then
`JAVA_HOME=<openjdk@21> ./gradlew :androidApp:assembleDebug` (about 10 minutes, downloads Android platform 37) and
`adb -s <emulator> install -r androidApp/build/outputs/apk/debug/androidApp-debug.apk`. Run `./gradlew --stop` afterwards: the
daemons make the emulator report "System UI isn't responding".
```sh
E=<emulator serial>; A=$ANDROID_HOME/platform-tools/adb
pebble install --emulator basalt                 # starts qemu-pebble and pypkjs; note the first tcp:: port of qemu-pebble
pkill -f pypkjs                                  # the Pebble protocol port takes ONE client; pypkjs holds it otherwise
$A -s $E reverse tcp:<port> tcp:<port>
$A -s $E shell am broadcast -a coredevices.coreapp.SET_SETTING -n coredevices.coreapp/coredevices.coreapp.debug.SetSettingReceiver --es key hasSeenWatchOnboarding --ez value true
$A -s $E shell am broadcast -a coredevices.coreapp.ADD_QEMU_WATCH -n coredevices.coreapp/coredevices.coreapp.debug.QemuSetupReceiver --es host 127.0.0.1 --ei port <port>
export PATH="$ANDROID_HOME/platform-tools:$PATH"; pebble install --adb      # installs through the Core app; also pebble screenshot --adb --no-open <png>
```
- `<port>` is the first `-serial tcp::NNNNN` of `qemu-pebble` (`ps -o args= -p $(pgrep qemu-pebble)`); the second is the console.
- Verified 2026-10-12: install through the Core app, the screenshot shows "Paused / a book title", and the log tag
  `PebbleListenerService` shows `Sent status 1`. Not verified: a button press from the emulator window (`pebble emu-button` has no `--adb`)
  and playback starting from the watch.
