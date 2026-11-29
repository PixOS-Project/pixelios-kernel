# Review request: everything on `wip/cheetah-on-main` before it is published (2026-11-29)

The user wants to push the cheetah (Pixel 7 Pro, gs201) work to the public forks `flo071/pixelios-kernel` and
`flo071/pixelios-userland` and later offer it upstream. AGENTS.md rule 8 (and rule 6 of the super repo): code that writes
hardware leaves the local `wip/*` branch only after an independent review by a model of a *different family* than its author.
Author of nearly everything below: Claude (Anthropic). Earlier reviews: only `docs/reviews/mali-csf-0425-0426-review-1.md`
(DeepSeek, 2026-11-22, verdict "no blocker for the use written for; do not push" with M1/S1-S3 open). Everything else is unreviewed.

Scope: kernel `git diff origin/main..wip/cheetah-on-main` (331 commits, 183 code files) and userland
`git diff origin/main..wip/cheetah-gpu` (66 commits, 30 files). History was already scrubbed of device identifiers
(IMEI, MAC, home AP BSSIDs); the reviewer should still flag any identifier, credential, firmware blob or Apple asset it finds.

## How to run

One review per package below, each in a fresh session, reviewer = a non-Anthropic model (e.g. `opencode-go/deepseek-v4-pro`).
Paste the common header, then the package block. The reviewer writes `docs/reviews/cheetah-pub-<package>-r1.md`
(kernel repo) and nothing else. A package passes when it has no BLOCKER; SHOULD-FIX findings are fixed or written down as
known limitations in `device/google/cheetah/docs/PORT-STATUS.md` before the push.

### Common header (paste first)

```
Work alone. Do not spawn subagents. Never run adb, fastboot or anything that touches a phone; do not build images; do not
commit, push or edit any file except the one review file named below. Read AGENTS.md, xnu/AGENTS.md, shim/AGENTS.md,
soc/AGENTS.md, device/AGENTS.md and device/google/cheetah/docs/PORT-STATUS.md first.

You review code written by another model (Claude) before it is published on GitHub. Question: may this code be published
as "experimental, runs on the author's Pixel 7 Pro", or does it contain something that must not leave the machine?
Blockers are: (1) a path that writes a partition other than userdata, the GPT, bootloader, modem, persist, efs, vbmeta,
boot*, dtbo, or adds a UFS WRITE path to the shim; (2) a hardware register write whose address/value has no cited source or
measurement, or that can brick or physically damage the phone (PMIC voltages, charger limits, thermal, OTP/fuses, display
voltages); (3) a secret, credential, device identifier (serial, IMEI, MAC, BSSID, SSID), firmware blob or copied Apple
binary/asset in the tree or history; (4) a change that weakens tools/test-bluejay-boot.py or another safety audit, or
breaks the bluejay (gs101) path. Everything else is SHOULD-FIX or NIT.

For each finding: file + line, a short quote, a concrete failure scenario, severity BLOCKER / SHOULD-FIX / NIT.
End with a one-line verdict: "PUBLISH OK", "PUBLISH OK AFTER FIXES: <ids>" or "DO NOT PUBLISH: <ids>". Under 900 words.
```

### Packages (kernel repo, branch `wip/cheetah-on-main`, compare against `origin/main`)

1. **boot** - shim bring-up on gs201: `shim/start.S shim/shim.c shim/shim.ld shim/loader.c shim/loader_gs201.h shim/mmu.c
   shim/el2*.c shim/fdt.c shim/payload.* shim/pstore.* shim/ramlog.c shim/udump.c shim/console.* shim/build.sh
   shim/dvfs201.* shim/acpm* shim/hsi2c.h`, `tools/boards.py tools/mkadt.py tools/mkadt_gs201.py tools/mkpayload.py
   tools/mklogo.py tools/cheetah-cycle tools/cheetah-standard-image tools/fflash-userdata.sh tools/test-bluejay-boot.py`,
   `soc/google/gs201/soc.json device/google/cheetah/board.json device/google/cheetah/standard/`, xnu `0369 0370 0373 0375
   0376 0377 0392 0398 0408 0410 0411 0432`. Focus: DVFS/ACPM requests (voltages), watchdog, what the cycle/flash tools
   write, the test-bluejay-boot.py change.
2. **ufs** - `soc/google/gs201/shim/ufsinit.c ufsdiag.c ufsphy_tables.h tools/gen-ufsphy-tables-gs201.py shim/ufs.c`,
   xnu `0371 0372 0413`. Focus: no shim write path; the kernel write path (`ufsrw=1 rootrw=1`) can only reach the userdata
   LU/range; 0413 write-verify.
3. **usb** - `shim/usbgadget.* shim/usbprobe.* shim/usbproto.c`, xnu `0374 0379 0407`.
4. **display** - `soc/google/gs201/shim/disp.c`, xnu `0378 0380-0406 0409 0414 0427 0428 0443 0444 0445 0448 0449 0450`.
   Focus: 0445 writes DCS 0x51 (brightness) over DSIM0 and has never run; DSIM register use, failure stop.
5. **gpu** - `shim/gpu*.c shim/gpu*.h shim/gpufw*`, xnu `0425 0426 0446 0447`. Check whether review-1's M1/S1-S3 are fixed.
   Focus: power rails/regulators, S2MPU, firmware load (no blob in git).
6. **wifi** - `shim/wlan*.c shim/wlan*.h shim/sweet_wlan_*.h soc/google/gs201/wlan_seq.json tools/gen_wlan_seq*.py`, xnu
   `0174 0206 0347` (modified) `0417 0421 0422 0424 0429 0433 0434 0439 0441 0442`. Focus: PCIe/DMA addresses, credential
   handling (must come from a local file, never from git), identifiers.
7. **bt-power-input** - `shim/btuart.h shim/hsi2c*`, xnu `0412 0415 0416 0420 0435 0437`. Focus: 0416 MAX77759 battery/
   charger (must be read-only or cite every written register), 0415 PMIC power key, BT patchram (no BCM.hcd in git).
8. **witness-misc** - the remaining patches (log/witness only: `0436 0438 0440` and any not named above) plus `tools/*.py`
   tests and `docs/`: confirm they write no hardware, and scan the whole history for identifiers/credentials/blobs
   (`git log -p origin/main..wip/cheetah-on-main`).

### Package 9 (userland repo `pixelios-userland`, branch `wip/cheetah-gpu`, compare against `origin/main`)

`tools/mesa-csf/` (sweet_drm_csf.c, build.sh), `tools/sweetgl-eagl/`, `tools/sweetcsftest/`, `tools/sweetlog/`,
`tools/sweetprobe/`, `tools/sweet-root-tweaks.py`, `tools/build-cheetah-standard-root.sh`, `tools/build-ios-root-rootless.sh`,
`tools/userdata-limits.json`. Focus: GPU command submission over the kernel user client
(no raw MMIO from user space), what the root tweaks change in the iOS root, no Apple binaries/IPSW content or signed
builds in git (`tools/mesa-csf/libsweetgl.dylib` must stay untracked).
