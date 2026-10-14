# Agent instructions: selbershelf-pebble

The Pebble watchapp for Selbershelf, a fork of the Audiobookshelf mobile app. It starts the book played most recently, pauses it,
skips, changes the volume and shows the chapter and progress. It controls the phone app, which lives in a separate repo:
`audiobookshelf-app` (package `com.selbereth.audiobookshelf`). Never commit or push unless asked. Never run `ssh`.

## Branches

**Every feature and every bug fix is done on its own branch and merged into `main`. Never commit the work straight to `main`.** Before the
first edit: `git switch main`, then `git switch -c <short-name>` (for example `fix-spinner` or `feature-volume`). Commit on that branch,
check it (build, emulator), then `git switch main && git merge --no-ff <short-name>`. One branch per feature or fix, not one for a whole
session. Only the merge commits go directly on `main`. A change that also touches the phone app needs a branch with the same name in
`audiobookshelf-app`. Do not push or merge without the user having asked for it in this session.

## What must stay in sync with the phone app

The phone side is `android/app/src/main/java/com/audiobookshelf/app/pebble/` in the app repo (`PebbleListenerService`,
`PebbleController`, `PebbleProtocol`). Change both repos together: the UUID (`package.json` and `WATCHAPP_UUID`), the message keys
(`pebble.messageKeys` and `KEY_*`), the command and state numbers (`#define`s in `src/c/main.c` and `CMD_*` / `STATE_*`) and the
Android app ids (`pebble.companionApp.android.apps`: the Pebble app uses the **first installed** one, so the debug id is listed first).
README.md has the user-facing description.

## Working on it

- Watch screen: status, book, chapter (`17/88 name`), time (`1:23 / 8:10`), progress bar. Select plays or pauses (a spinner replaces the
  icon while a book starts), Up and Down skip, holding them changes the volume (the arrow becomes + or -). Icons are 24x24 white shapes on
  transparent (black ones are invisible on the action bar).
- The phone sends a status on its own whenever the player changes (it polls once a second while the watchapp is open).
- `pebble send-app-message --uint 1=2 4=5025 --string 2="Title"` acts as the phone: put all keys of one type after ONE flag (a repeated
  flag keeps only the last), numeric keys only.
- Install on a real watch through the Pebble (Core) app on the Pixel over USB: `ANDROID_SERIAL=<serial> pebble install --adb`. It
  often fails once with "Connection to remote host was lost" right after the phone app was reinstalled: retry. Close and reopen the
  watchapp after the phone app is replaced.
- Message keys are generated at build time: after changing `messageKeys` run `pebble clean` before `pebble build`.
- Build with the `pebble` tool and the ARM toolchain on PATH.

## Build, emulator and pairing

This repo is the watchapp (C, targets emery, basalt, diorite, flint). Run it in the emulator on macOS arm64. Verified
2026-10-12 with basalt.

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
- The emulator has no phone, so the app shows "No answer. Is the Pebble app connected and Audiobookshelf installed?". That is
  the app working without the Android companion, not a crash. Playback control needs a real watch paired to the Pixel or
  emulator-5554 running the phone app (repo `audiobookshelf-app`).
- Run on 2026-10-12: emery, diorite and basalt (screens, icons, all five states, button commands, the no-answer timeout). Flint has not
  been run. The JS companion (`pkjs`) is not used by this app.
- To act as the phone without the Android side: `pebble send-app-message --emulator emery --uint 1=<state 0-4> --string 2="<title>"`
  (the tool wants the numeric keys, State is 1 and Title is 2). `pebble emu-button click <up|select|down>` works only in this mode:
  it restarts `pypkjs`, which takes the one Pebble connection, so it cannot be used while the Core app is paired.
- If `qemu-pebble` is "not found" in a shell that did not source `env.sh`: `export PEBBLE_QEMU_PATH=<PebbleOS SDK folder>/qemu/bin/qemu-pebble`.

### Pairing the Pebble emulator with the Android emulator (verified 2026-10-12)

This runs the whole chain: watch app (Pebble emulator) -> Core Devices app (Android emulator) -> `PebbleListenerService` in the
debug app. The Core Devices app is not on F-Droid, and the Play Store on the emulator needs a Google sign-in, so build it from
source: `git clone https://github.com/coredevices/mobileapp` (a full clone, so the `git describe` version works), copy
`androidApp/src/google-services-dummy.json` to `google-services.json`, put `sdk.dir=...` in `local.properties`, then
`JAVA_HOME=<openjdk@21> ./gradlew :androidApp:assembleDebug` (about 10 minutes, downloads Android platform 37) and
`adb -s emulator-5554 install -r androidApp/build/outputs/apk/debug/androidApp-debug.apk`. Run `./gradlew --stop` afterwards: the
daemons make the emulator report "System UI isn't responding".
```sh
E=emulator-5554; A=$ANDROID_HOME/platform-tools/adb
pebble install --emulator basalt                 # starts qemu-pebble and pypkjs; note the first tcp:: port of qemu-pebble
pkill -f pypkjs                                  # the Pebble protocol port takes ONE client; pypkjs holds it otherwise
$A -s $E reverse tcp:<port> tcp:<port>
$A -s $E shell am broadcast -a coredevices.coreapp.SET_SETTING -n coredevices.coreapp/coredevices.coreapp.debug.SetSettingReceiver --es key hasSeenWatchOnboarding --ez value true
$A -s $E shell am broadcast -a coredevices.coreapp.ADD_QEMU_WATCH -n coredevices.coreapp/coredevices.coreapp.debug.QemuSetupReceiver --es host 127.0.0.1 --ei port <port>
export PATH="$ANDROID_HOME/platform-tools:$PATH"; pebble install --adb      # installs through the Core app; also pebble screenshot --adb --no-open <png>
```
- `<port>` is the first `-serial tcp::NNNNN` of `qemu-pebble` (`ps -o args= -p $(pgrep qemu-pebble)`); the second is the console.
- Verified: install through the Core app, screenshot shows "Paused / a book title", log tag `PebbleListenerService` shows
  `Sent status 1`. Not verified: a button press (`pebble emu-button` has no `--adb`; press S in the emulator window) and playback
  start from the watch.
