# cheetah (Pixel 7 Pro) standard state

The user asked on 2026-11-28 that the state that works on the phone becomes the default. This directory and two scripts define that
state. Everything here is local wip (AGENTS.md rule 8); the BT firmware, the Wi-Fi credentials and the GPU/Wi-Fi firmware stay outside git.

## What the standard contains

| Area | How it is set | Evidence (2026-11-27/28) |
|---|---|---|
| GPU UI | `sweetcsf=4`, `sweetsurf_rowalign=0`, `sweetfb_tesync=1`, libsweetgl with LIVECOPY / panel twin / Mesa shader cache | SESSION-2026-11-26.md |
| Scheduler | `sweetcpu_bigfirst=4` (patch 0432) | late frames 66% -> ~35-43% |
| Bluetooth | `sweetbt=1 sweetbtpatchram=1`, local hcd kernel (cheetah BCM.hcd), root keeps bluetoothd, pixos-bluetool replaces BlueTool | bt1: Settings > Bluetooth on, devices found |
| Idle load | bluetoothd present, so mediaserverd stops flooding launchd | r25x: mediaserverd ~1 s CPU vs 287 s |
| Wi-Fi | boot join + kept en0, Settings join/switch (0433/0434/0441/0442) | human run: switch to another network; sw4: attempt 1 succeeds |
| Status-bar RSSI | `sweetwlanrssi=1` (0439) | not yet checked by the user |
| Safari | root: `WebKitDebugAcceleratedDrawingEnabled=false` | test only: the WebKit GPU process writes nothing into its IOSurface tiles (sf9) |

## Build

- Root (pixelios-userland): `tools/build-cheetah-standard-root.sh OUT.img`. Root 26 (sha256
  ed9e73cb..., `check-ios-root.py --board cheetah`: 19 checks, 0 failed) is the first one. Only the human flashes it, with
  `tools/fflash-userdata.sh IMG --yes-erase-userdata --board cheetah --reason "..."`. The first boot after a flash is slow (~10-20 min).
- Boot image (this repo): `tools/cheetah-standard-image --out DIR` boots into iOS and stays there (for the human).
  `--wdt N` builds an unattended cycle image for `tools/cheetah-cycle`.
  The command line is `device/google/cheetah/standard/boot-args.txt`. With the standard root no dev overlay is needed, and none should be used at boot: an
  overlay that carries `launchd.plist` replaces the root's whole job list (overlay47 hid bluetoothd on 2026-11-28).
- For scripted diagnostics, `--extra "sweetnull=backboardd,SpringBoard,..."` adds to the defaults. sweetnull REPLACES its default list,
  so always name backboardd and SpringBoard again.
- **The image carries your Wi-Fi passphrase.** Unless built with `--no-wifi`, the boot image embeds the credentials from the
  repo's gitignored Wi-Fi settings file (see `tools/cheetah-standard-image --help`; `shim/out/` is gitignored too). Treat every built image as a secret: never upload or share it.
- Review state: see `device/google/cheetah/docs/PORT-STATUS.md`, section "Publication review 2026-11-29" (no blocker; open items listed there).
