# cheetah Wi-Fi (Settings join) and Bluetooth: state and plan (2026-11-27)

Desk research (read-only, nothing run on the phone) for two user goals: Wi-Fi joined from the iOS Settings app instead of the
credential blob baked into the payload, and Bluetooth in iOS. `X/` = the patched XNU tree `bsd/dev/`
(`~/pixelios-artifacts/localbuild/work/repo/xnu/bsd/dev/`). Tags: [source file:line], [observed log:line], [guess].

## Wi-Fi

### Today

- Credentials: the 128-byte `WLANCRED` blob from the ADT (`tools/mkwlancred.py`, `mkpayload.py --wlancred`); the kernel derives the PMK
  (PBKDF2) and wipes the blob [source X/sweet_wlan_cred.h:3-12, X/sweet_wlan.c:3379-3449].
- Boot join: kernel scan (L23), join (L24), host WPA2 4-way (L25); firmware supplicant off (`sup_wpa 0`) [source X/sweet_wlan_join_fw.h:128-133].
- The keep thread (`sweetwlankeep=1`) exists only after that boot join; it re-joins by itself after an AP loss
  [observed logs/w28b-20261120T235635Z.log:391664-391992].
- iOS sees a "kept" radio: joined, SSID/BSSID/channel/RSSI from the firmware, ASSOC_DONE posted [source X/sweet_wlan_a80211.c:222-254];
  WPA2-PSK after 0422; DHCP lease on en0 [SESSION-2026-11-21.md].
- Scan from Settings works: Set 10 starts a live passive all-channel scan, ~3.98 s, 27-31 records, Get 11 list
  [source X/sweet_wlan_a80211.c:154-172; observed w28b log:490500-490945].

### What wifid asks (w28b, counts from `a80211 req type` lines)

Set 383 (len 4104) 6621x refused (EOPNOTSUPP); Get 103 201x (0, or 6 = not joined); Get 11 84x; Get 19, 254, 1, 12, 9, 2, 51, 27, 106, 6
answered; Get 14, 29, 115, 207, 353, 386, 387 and Set 25, 365, 389 refused. Later cycle logs add refused Get 13, 15, 18, 57, 5, 8, 96, 97,
423, Set 51, Set 419. **Set 20 (ASSOCIATE) and Set 22 (DISASSOCIATE) appear in no log** [observed, grep over logs/*.log].

- Set 20 decoder exists (592-byte request, passphrase or PMK, WPA2-PSK only) [source X/sweet_wlan_sta.h:314-346, 523], but the kept
  radio accepts only the boot SSID and refuses others [source X/sweet_wlan_radio.h:442-467]; leave/off unsupported [:470-476, :302-305].
- Likely blocker for Set 20 ever being sent: Get 12 card capabilities are all zero [source X/sweet_wlan_sta.h:273]; per research 26
  (second-hand ios-flame RE) Apple80211 builds no join without the WPA2 bit [source docs/research/26-wifi-iowifi-requirements.md:40]. [guess]

### Gaps, in order

1. Card caps bits for WPA2-PSK in Get 12 (host-only, ~20 lines). **Blocked on a source for the bit numbers** (RE-A L6 / flame P0123 are
   not in this tree); not to be guessed.
2. Answer Get 13 / 15 / 207 as flame did (host-only, ~100 lines) [research 26:40].
3. Join verb in keep mode: Set 20 for a new SSID -> PMK (`swj_pmk_from_passphrase`, X/sweet_wlan_join.h:253), join payload
   (`swj_join_cmds`, X/sweet_wlan.c:3416), RSN IE from the scan list, re-arm `swl25_rj` (X/sweet_wlan_l25_hs.h:1458-1498, :1625).
   Drives firmware writes: review + local wip (rule 8).
4. Report the result to iOS (switched variant of `swr_kept_up`, X/sweet_wlan_radio.h:592; Get 21 codes) (host, small).
5. Disassociate / switch network: no DISASSOC row in the allowlist [source X/sweet_wlan_l25_wl.h:57-62]; firmware write, review.
6. Boot without a credential blob: keep mode armed after "scan done, not joined" (largest; review).
7. tx stall after 16 frames: make `sweetwlantxage` default on cheetah or fix the cause (below).
8. Later: open networks, WPA3-SAE, Set 383.

Checkable without the human: wifid behaviour after 1-2 (does Set 20 appear), a boot-arg self-test that pushes the blob's own SSID/PMK
through the new join path, host unit tests. Needs the human: Settings, password entry, visual check, any userdata flash.

### tx stops after 16 frames (without `sweetwlantxage`)

Known [SESSION-2026-11-21.md]: firmware `d_txframe` = en0 tx count (frames go out); flow-ring read index stays 2 in host and chip memory
while rings 0/1 advance; 1-3 tx statuses per boot, then none; host_cap, UWB coex and firmware version ruled out. Hypotheses: H1 firmware
holds packets after tx; H2 AMPDU switch changes the status path; H3 our ring-3 read index never reaches the chip; H4 gs201 PCIe/IOMMU
difference (weakened: chip writes for rings 0/1 land). Log-only plan: one read-only patch dumping the whole read-index array (host and
chip copy), ring-3 write index and items 0-8 every 10 s; firmware console ring around the first en0 frames; `counters` iovar only 2-3
times (every 10 s trips the ring-0 store judge after ~2 min). `ampdu_tx 0` is a firmware write: review first.

## Bluetooth

- bluejay's stack (patches 0189-0360) scans, pairs and connects (headset paired by hand) [source README.md:19-25]. On gs201 patch 0420
  turns it off because the UART backend `sweet_bt_uart.c` is the gs101 UART16 [observed logs/cycle-20261127T153800Z.log:319
  "BT GAP: Bluetooth transport is the gs101 UART16; not ported on gs201"]; the cheetah root drops `com.apple.bluetoothd`
  [source pixelios-userland tools/sweet-root-tweaks.py:366-372].
- iOS side (from the bluejay patch headers): `marconi-bt`/`bluetooth` IODeviceTree node, kernel controls `com.apple.uart.bluetooth` /
  `com.apple.uart.sk.bluetooth` + Skywalk channel, `/dev/btwake|btpoweroff|btreset`; the kernel downloads `BCM.hcd` itself
  (0xfc2e, 0xfc4c records, 0xfc4e) [source xnu/patches/0189, 0213, 0215, 0228, 0286 headers].
- The shim already proved the gs201 path: USI18 at sysreg 0x180204E4, gpa3 (0x180D0060) func 2, UART18 0x181B0000 115200 8N1 RTS/CTS,
  gpp16 (0x10840200) REG_ON pin 2 / DEV_WAKE pin 3, CMU_APM USI1 gates 0x20ac/0x20b0/0x2100; HCI_Reset 0, Read_Local_Version HCI 5.1,
  LMP subversion 0x6209, Broadcom [source shim/shim.c:1374-1572, 1400-1404, 1479-1482; WIFI-BT-RESEARCH-2026-11-19.md:103-125].
  Note: WIFI-BT-RESEARCH-2026-11-19.md:100 lists the USI0 gates (0x209c/0x20a0/0x20f8); USI1's are the shim's.
- Firmware on hand: `cheetah-fw/firmware/brcm/BCM.hcd` (+ BTFW_B/D.hcd); the vendor HAL names `BCM.hcd` and `/dev/ttySAC18`
  [binary strings: cheetah-fw/vendor.img]. The kernel pins bluejay's sha256 and chip id 0xaa [source sweet_bt_uart.c:1366, 1445].

Plan: (1) gs201 address table for the backend, generated from soc.json, with host and mutation tests (writes GPIO/UART/USI: local wip);
(2) cheetah firmware pin + chip id once measured; (3) independent review; (4) read-only XNU witness of CMU_APM / gpa3 / gpp16 / UART18;
(5) human-present run with the stack on; (6) root without the bluetoothd drop (userdata flash, human); (7) log run: bluetoothd on
Skywalk; (8) human: Settings toggle, scan, pair; (9) optional 4 Mbaud download. Open: REG_ON state across a watchdog reset.

## Measurements 2026-11-27 (autonomous boot runs, log only)

- Run w30 (`cycle-20261127T155156Z.log`): today's kernel (GPU stack, DVFS, 0428) with the Wi-Fi command line of RUNBOOK.md: join,
  host 4-way, DHCP lease (`configd en0 add address 192.168.0.x`); no regression from the GPU work.
- Run w31 (`cycle-20261127T160530Z.log`, patch 0429 `sweetwlanidx=1`, read-only): the DMA index arrays every 10 s while traffic ran
  (tx 0 -> 1353 frames, lease 192.168.0.x). Excerpt:

  ```
  idx tx=540  flow host rd/wr 62/30 txcpl host rd 3 | h2dW 24 833 30 .. h2dR 23 833 2 .. d2hW 8 3 580 0 d2hR 8 3 580 0
  idx tx=1353 flow host rd/wr 43/11 txcpl host rd 3 | h2dW 126 768 11 .. h2dR 126 768 2 .. d2hW 46 3 526 0 d2hR 46 3 526 0
  ```

  - H2D slot 0 (control) and slot 1 (rxpost): the dongle's read index follows the host's write index. [observed]
  - H2D slot 2 (the flow ring, flowid 2 / ring 5): host write index moves (wraps at 64), the dongle's read index stays **2** for the
    whole run although every frame is transmitted. [observed]
  - D2H slot 1 (tx completion ring 3): the dongle's write index stays **3** (one status per boot); slots 0 and 2 (control, rx) move.
    [observed]
  - Host read cursors equal the dongle's write indices (d2hR = d2hW), so H3 (our index updates not reaching the chip) is **ruled out**
    for the completion side. [observed]
  - So the dongle consumes the flow ring but reports neither its read index nor tx completions: it behaves as if it held every packet
    after transmit (H1), or uses a reporting path the host did not negotiate. [guess]
- Checked against bcmdhd (refs/wlan-l7, bcm4389 android-gs-bluejay-5.10-android13): our host_cap 0x10823407 = API 7 | HOSTRDY |
  DS_NO_OOB_DW | DS_INBAND_DW | EXTENDED_TRAP_DATA | UR_FW_NO_TRAP | EDL_RING (no IDMA, no IFRM, no TXSTATUS_METADATA, no
  PKT_TXSTATUS) [include_bcmpcie.h:440-466]. The H2D_D11_TX_STATUS flags2 bit only switches DHD's packet logging
  [dhd_pcie.c:15403-15415, dhd_msgbuf.c:8046] and is the same on bluejay, whose dongle does report statuses.
- Next (needs review before running): compare the bluejay and cheetah shared-area flags / ring_info words side by side (read-only, both
  boards), then candidate firmware-side switches (`ampdu_tx 0`, a txpost flag) as reviewed one-step experiments.

## Settings join: card caps test (w32, 2026-11-27 night, user present)

- Patch 0433 (`sweetwlancaps=1|2`): Get 12 answers WPA2-PSK capability bits with the numbers of itlwm `apple80211_var.h:545-566`
  (TKIP 1, AES_CCM 3, PMGT 6, SHSLOT 9, SHPREAMBLE 10, TKIPMIC 12, WPA1 13, WPA2 14, WPA 15, WME 17). Mode 1 = bitmap at byte 0 of the
  13-byte buffer (RE-A L6 layout), mode 2 = u32 version + bitmap (itlwm layout).
- w32 (`cycle-20261127T220758Z.log`, Wi-Fi command line + `sweetwlancaps=1`): the user tapped another network in Settings and entered a
  password; for the first time wifid sent **Set 22 (DISASSOCIATE, len 8)** and **Set 20 (ASSOCIATE, len 592)**; both were refused by the
  kept radio (`WIFI GAP: leave not supported`, `join of another network refused: only the boot-run link is kept`), and Settings showed
  "Unable to join the network". Get 12 was asked 12 times with len 13. [observed] So gap 1 is closed with mode 1; mode 2 was not needed.
- Next: gap 3/5 (join verb for a new SSID and disassociate in keep mode): firmware writes, review before any run.

## Settings join: switch through the re-join machine (patch 0434, w33, 2026-11-27 night, unattended)

- Review waived by the user for now (2026-11-27), unattended boot tests allowed; local wip only.
- Patch 0434: Set 22 is noted (no radio action); Set 20 for another network, or any join after Set 22, is handed to the keep thread when the
  network's RSN IE (scan list, else the kept target record) has the PSK AKM. The keep thread derives the PMK (passphrase PBKDF2, or the
  request's PMK, or the kept PMK for the same SSID), builds a wildcard-BSSID join payload and restarts the patch 0282 re-join machine with it;
  UP posts ASSOC_DONE with the new SSID, en0 is link off while it runs. `sweetwlanswtest=N` sends the kept network through the same path
  after N s (no key: kept PMK).
- w33 (`cycle-20261127T222240Z.log`, Wi-Fi command line + `sweetwlancaps=1 sweetwlanswtest=40`): `join switch handed to the keep thread:
  same network, key kind 0, rsne 26 B` -> request taken -> attempt 1 failed (`link lost while joining`: the old association's DISASSOC
  event 11 came before its LINK-down tail) -> attempt 2 joined, host 4-way, `keep rejoin UP after 2 attempts, 5645 ms` -> iOS told
  (ASSOC_DONE, en0 link on) -> `configd en0 add address 192.168.0.x`, traffic continued (tx 843 -> 1766). [observed]
- Open: a real other network from Settings with a typed passphrase (needs the user); attempt 1 always fails on the old association's
  DISASSOC event (could be classed as the expected tail too); 64-hex PSK keys and open networks are refused.

## Bluetooth on gs201: UART18 port (patch 0435, runs b1, b2, s2, 2026-11-27 night, unattended)

- Review waived by the user for now; local wip only. Patch 0435 makes the sweet_bt_uart.c addresses a runtime table (gs101 values unchanged)
  and picks the gs201 table on cheetah (facts from the shim's proven BT_HCI step, see above); sweetbt / sweetbtpatchram need an explicit 1
  on gs201; patchram is refused on gs201 (the embedded image is bluejay's BCM.hcd; cheetah's sha256 is c42039b3...).
- b1 (`cycle-20261127T223027Z.log`): gates on, clock mux 1 / funcsrc 0 / div 1 = 197 MHz, pads and GPIOs set, but the baud step still
  used the gs101 clock decode (refused) -> fixed in sbu_clk_rate.
- b2 (`cycle-20261127T224130Z.log`): `BT UART: baud 115200 UBRDIV 105 UFRACVAL 14 (actual 115204)`, `backend up (uart18 115200 8N1)`. [observed]
- s2 (`cycle-20261127T225005Z.log`, + probe of the single gs201 clock, `sweetbtleprobe=1`): `chip answered HCI Reset (rx 7 bytes, uart
  error flags 0)`, then the whole LE matrix answered `status=0000 (success)` except 0x204a (`command disallowed`, as on bluejay's ROM). [observed]
- Next: cheetah BCM.hcd patchram (embed with tools/bcm-hcd-stack --any-sha256, parameterise build/rev pins), then a root with bluetoothd
  (userdata flash: the human), then Settings.
- b3 (`cycle-20261127T230231Z.log`, patch 0437 + a local stack with cheetah's BCM.hcd via `tools/bcm-hcd-stack --sha256 c42039b3...`,
  `sweetbtpatchram=1`): download mode 0xfc2e ok, 3061 records / 469677 bytes streamed with 0 rx errors, launch ok, then `chip id=0xaa
  build=203 (rev word cb 00)`, read-local-version ok, read-bd-addr ok, LE feature steps ok. The patched controller answers like bluejay's
  (build 203, rev 0x20cb). [observed] Kernel side of Bluetooth is complete; next is a root with bluetoothd (userdata flash: the human).

## Ready for the next human session (2026-11-28 night)

- Root `~/pixelios-artifacts/ios-root-cheetah-25.img` (sha256 6a130835...): built with `PIXOS_BOARD=cheetah PIXOS_CHEETAH_BT=1`
  (pixelios-userland 6f2c061, keeps com.apple.bluetoothd; 9 instead of 10 launchd jobs removed), `check-ios-root.py --board cheetah`:
  PASS 15 checks. NOT flashed: the human flashes userdata (`tools/fflash-userdata.sh`, reason: BT + idle-load fix).
- Boot image `~/pixelios-artifacts/scratch/img-r25/shim-boot-avb.img`: kernel with cheetah's BCM.hcd embedded (local stack, firmware outside
  git), best GPU args + `sweetcpu_bigfirst=4 sweetbt=1 sweetbtpatchram=1`, `sweetwdt_stop=1500` for the slow first boot after a flash.
- Expected: bluetoothd runs, mediaserverd stops flooding launchd (~1.2 cores back), Settings > Bluetooth can be tried.

## Human session 2026-11-28 (root 25 flashed 08:47Z) and the BT transport

- Flash: root 25 via `tools/fflash-userdata.sh` (user OK; the formal gate waived by the user for this flash, `PREFLIGHT_GATE_WAIVER`).
- Overlay gotcha [observed]: a ramdisk overlay that carries `System/Library/xpc/launchd.plist` replaces the root's whole job list. overlay47
  (GPU work) was made before root 25 and has no com.apple.bluetoothd job, so the first boot (`cycle-20261128T085532Z.log`) ran without
  bluetoothd. overlay48 = overlay47 + root 25's bluetoothd job (read with tools/hfs_read.py).
- r25x (`cycle-20261128T090703Z.log`, overlay48, Wi-Fi command line): bluetoothd runs; idle load gone: mediaserverd ~1 s CPU after 4 min
  (287 s in the run without bluetoothd), launchd 10 s (296 s). [observed] Tearing seen by the user on the first boot after the flash, gone on
  this boot (the first boot had tesync waits avg 6.1 ms instead of ~0.1 ms: phase lock lost under the first-boot load) [observed / guess for the cause].
- Wi-Fi: the user joined another network with a typed passphrase from Settings: `join switch handed to the keep thread: another network,
  key kind 2` -> attempt 1 failed (`link lost while joining`, the old AP's DISASSOC) -> attempt 2 up, `configd en0 add address 10.x.x.x`. [observed]
  Patch 0441 notes that first DISASSOC of a switch as the old link's leave.
- Status bar showed 1 bar while Settings showed full bars; the keep thread read -39 dBm; Get 16 was asked twice per boot, no RSSI event was
  ever posted. Our Get 16 puts the value at +8, which is `rssi_unit` in itlwm's apple80211_rssi_data; Get 17 answered noise 0 dBm.
  Patch 0439 (`sweetwlanrssi=1|2`) tests the layout and posts APPLE80211_M_RSSI_CHANGED (39). Needs the user's eyes on the status bar.
- Bluetooth: with bluetoothd alone, Settings showed Off + spinner: stock BlueTool (com.apple.BlueTool, `/usr/sbin/BlueTool -R`) looped
  with "Device not open yet" and bluetoothd never opened the transport. Main's answer is pixos-bluetool (pixelios-userland `bluetool/`,
  root tweak `PIXOS_BLUETOOL_BIN`). Built here with the theos clang/ld and signed with theos `ldid -S` (no rcodesign on this host), put
  into overlay49 at `/usr/local/libexec/pixos-bluetool` with the com.apple.BlueTool job's ProgramArguments changed (as tweak_bluetool does).
- bt1 (`cycle-20261128T093550Z.log`, overlay49): `pixos-bluetool: control opened after 23 retries` (the kernel bring-up holds the UART
  ~45 s; the first request timed out after 25 s and bluetoothd asked again), `hci_rev=0x20cb`, btaddress written and read back, scripts
  boot/init result 0; bluetoothd `IOAOSSKYSETCHANNELSPEC`, `connected: UART RX now goes to the channel`, `Update Dynamic Store with
  state On`. The user: Bluetooth is on in Settings and devices are found. [observed]
- Safari: page loads (progress bar, the app banner renders) but the page content stays black; no large format-0 surface reached backboardd
  this time, com.apple.WebKit.GPU sends IOSurface selector 44 (accepted, reply zeroed). Witness patch 0440 (`sweetsurfweb=1`).

## Afternoon 2026-11-28 (unattended)

- Wi-Fi switch: sf2/sw2/sw3 showed the switch self-test (same network) failing the 4-way: `M3 RSNE 26 B 30180100000fac040100000fac04
  0200000fac02000fac088000 vs expected 22 B 30140100000fac040100000fac040100000fac020c00` (patch 0442 witness). The AP is WPA2/WPA3
  transition (AKM PSK + SAE, MFPC); the "expected" RSNE was our own association RSNE taken from the kept record. After a failed 4-way every
  later attempt failed on DISASSOC reason 8 (our own leave). Patches 0441 v2 (reason 8 = own leave, tail accepted) and 0442 (scan records win
  over the kept record, same-network switch keeps the boot RSN IEs, other networks join the BSSID whose RSN IE is used).
  sw4 (`cycle-20261128T111041Z.log`): `join request 1 taken (key kind 0, rsne 0 B)` -> `keep rejoin UP` on attempt 1, address back. [observed]
- Status-bar RSSI: patch 0439 mode 1 posts RSSI_CHANGED (39) and answers Get 16/17 in itlwm's layout; not yet looked at by the user.
- Safari black page (sf1-sf9; the scripted tap first hit Wallet at 566,2175 — Safari is the 2nd dock icon, 541,2910 in panel coordinates):
  com.apple.WebKit.GPU creates the page tiles (1125x1536 'w30r', several 'b3a8') and write-unlocks them, but the kernel view of every one
  is all zero (0440 sampler: `kernel view nonzero 0/4096`), while a MobileSafari surface has content (580/4096). [observed] So WebKit's GPU
  process draws nothing into its surfaces; the black page is not a compositor or cache issue. Likely cause [guess]: its drawing path needs
  Metal (none on this port). Next: find a WebKit preference that keeps DOM rendering out of the GPU process / off accelerated drawing.
  libsweetgl 02d0e4b (seed-based clean of CPU-written 'w30r'/'b3a8'/large surfaces) stays: correct, but not this bug.
- Note for scripted runs: `sweetnull=` REPLACES the default list (backboardd,SpringBoard); always include both.

## Root 26 (standard) flashed 2026-11-28 14:47Z

- Flash with the user's explicit gate waiver (the formal gate stopped in its affected-tests pre-check: test_mkdevoverlay.py wants
  ~/pixelios-artifacts/standard-root.txt, absent on this host).
- First boot (`cycle-20261128T145141Z.log`, `tools/cheetah-standard-image --wdt 1500`, no overlay): SpringBoard, pixos-bluetool, en0 address,
  patchram done, bluetoothd state On. The user paired a phone over Bluetooth (status "connected") and AirPods connect too. [observed] Tearing again on this first
  boot after the flash (tesync: 7251 of 7920 copies without a wait, frame-during-copy 2), as on the first boot after the root 25 flash.
- Safari on root 26 (`cycle-20261128T152020Z.log`, user: page still black): WebKit.GPU still creates 'w30r'/'b3a8' IOSurface tiles and leaves
  them empty, so `WebKitDebugAcceleratedDrawingEnabled=false` in .GlobalPreferences did not reach WebKit (Bitmap backing would not be an
  IOSurface). [observed] Open: which defaults domain MobileSafari's WKPreferences read on iOS 16.7, or MobileGestalt HasExtendedColorDisplay.

## Evening 2026-11-28: Safari fixed (sRGB), root 27 standard, stutter and brightness

- Safari: the D22AP /product artwork-display-gamut 'P3' makes MobileGestalt report an extended-colour display; WebKit then draws 10-bit
  'w30r'/'b3a8' tiles that its GPU process leaves empty on this port. With 'sRGB' (mkadt PIXOS_ADT_GAMUT, cheetah default since 40255bf)
  WebKit draws BGRA tiles (`kernel view nonzero 4096/4096`) and Safari shows pages (run g1 `cycle-20261128T153702Z.log`, user-confirmed).
  [observed] Side effect: CA's display surfaces become BGRA too; libsweetgl f2ff327 feeds them to the panel twin, xnu 0443 lets only the
  creator register a twin (SpringBoard's full-screen BGRA surfaces overflowed the 8-slot table, run g2). A dyld interpose of
  IOSurfaceCreate does not see CA's creates (run g3).
- Root 27 (sha 11564a6e, flashed 17:0xZ, user OK + gate waiver): new libsweetgl, no overlay needed; boot 2 (`cycle-20261128T172731Z.log`):
  tearing gone, resolution good, Safari loads, Wi-Fi bars in the status bar now match Settings. [observed, user]
- Stutter: user feels it; SWEET FPS median 20/s in that boot (P3 root 26 boot: 60/s, not comparable activity). STALL-ANIM gaps are almost all
  "other" (outside GL), backboardd CPU only 2-7%. Found and fixed one per-frame cost: libsweetgl's seed_clean witness locked and sampled
  the >4 MB sRGB display surfaces on every attach (fde39b1). Scripted swipes (sweetscript) produced no measurable animation (likely still
  on the lock screen): the next stutter measurement needs the user's own swipes.
- Brightness: backboardd/SpringBoard match IOPropertyMatch backlight-control and IODeviceTree:/backlight. Witness stage: xnu 0444
  SweetBacklight (sweetbacklight=1) + the D22AP /backlight node (mkadt, cheetah): `-> SweetBacklight` found by both. [observed] The panel
  is samsung,s6e3hc4 on DSIM0 0x1C2C0000; we send no DSI packet yet. The DCS 0x51 writer is a new hardware writer: user OK needed first.

## Late evening 2026-11-28: stutter profiling and fixes

Measured with the user's own swipes (SWEETGL_STALL=1,SWEETGL_FLUSHT=1 via tools/cheetah-standard-image --sweetenv-add; PACE windows with
>= 30 animated frames averaged; libsweetgl from an overlay on root 27):

| image | change | fps | late | per draw |
|---|---|---|---|---|
| C/D (`cycle-20261128T202755Z`, `T211136Z`) | root 27 baseline; Mesa b_ndebug=true made no difference | ~35 | 42% | 87 us |
| E (`T214415Z`, profiling run) | same + sweetpcsamp=2 | 33 | 32% | 101 us |
| F (`T215756Z`) | xnu 0446 (csf_wait polls 50 us for 2 ms) + sweet_drm_csf keeps BO mappings (userland cafd6ae) | 43-49 | 25-27% | 55-61 us |
| G2 (`T223505Z`) | + xnu 0447 v2 (CSF totals for the 0343 present gate) + sweetfb_gate=1 + SWEETGL_REALFLUSH=2 | ~42 | 34% | 65 us |
| G3 (`T224*`) | + sweet_drm_csf skips same-queue CPU sync waits | GPU queue fatal (CS fatal 0x40 loop), UI froze: reverted to opt-in (6810d15) |

- Profiles (PC sampler, kernel stacks symbolised with llvm-symbolizer-21 on the kernel dSYM): before F, backboardd's kernel time was
  csf_wait's 1 ms delay (11.5%), page faults (14%), FlushPoC in submit/vm_map, per-frame IOConnect unmap/map. After F the faults dropped to
  ~5%; ~60% of kernel samples are now real waits for the GPU: sweet_drm_csf's run_syncs waits on the CPU for every GROUP_SUBMIT's wait
  sync ops (Mesa chains each job to the previous one), so CPU and GPU never overlap, with or without the non-blocking glFlush.
- G (0447 v1, csf.lock taken under the framebuffer lock): the kernel log stopped for good mid-boot while the UI ran (the user felt it
  smoother than any run before); H (same kernel, no gate) logged normally; v2 reads lock-free and G2 logged normally.
- 0447 side effect: sweet_mali_seq_peek now answers on gs201, so SweetFramebuffer's sweetfb_skip logic (present skip when nothing changed)
  sees GPU seqnos for the first time on cheetah.
- Next: (1) standard root 28 + kernel with 0446 (and the keep-map libsweetgl); (2) understand which dependencies Mesa expresses in the wait
  sync ops before any CPU wait is dropped (G3); (3) the remaining per-frame "other" (~10-13 ms outside GL).
- Brightness: SweetBacklight (0444) is found by backboardd but CoreBrightness never writes and backboardd stalls ~5 s per frame while it
  is published (runs bm2/uxA): keep sweetbacklight off. 0445 (DCS 0x51 over DSIM0) is built, never run, needs the user's OK.
- Interactive images now use --wdt 300 (user request).

## Boot screen 2026-11-29 (user request: one continuous boot logo)

- Before: shim text -> black -> progress bar -> black -> Apple logo -> black -> rest of the bar (pieces in black rectangles) -> black ->
  Apple logo -> lock screen; plus a white stripe where the boot bar is after the power button.
- Causes and fixes:
  - backboardd switches the display off/on several times in the first 30 s of boot -> xnu 0448 ignores display-off in a 30 s window
    after the first display-on (sweetfb_bootoff=N, 0 = off); run bt2: four boot-time offs ignored.
  - the kernel progress meter (video_console.c) drew straight into the panel framebuffer and was never stopped (white stripe) -> 0448
    stops it on the first display-on; 0450 sweetnoprogress=1 keeps it from starting at all (launchd's sysctl and the kernel's own
    vc_progress_set).
  - partial boot-UI updates were copied hard (sweetfb_alpha=0) -> standard sweetfb_alpha=1 (full-screen frames use the panel twin).
  - AppleCLCD::start cleared the whole panel -> 0449 clears only outside the scaled screen.
  - the shim drew its log -> PANEL_QUIET build (default in tools/cheetah-standard-image; --panel-log restores the text), the console
    starts without a framebuffer.
- Result (user, run bq2): Google logo (bootloader splash) -> iOS Apple logo -> lock screen. [observed]
- Optional, not default: BOOT_LOGO_PNG=<ProgressUI apple-logo@3x~iphone.png> makes the shim draw iOS' logo (tools/mklogo.py, local IPSW
  asset); iOS' own logo then sits higher than the centred one (position not matched).
- Side finding: the USB log occasionally stops for good during the Wi-Fi bring-up burst (~7930 lines, "G2 store d4e payload" lines),
  seen in runs uxG and bt1 with different kernels/args; the system keeps running. Open bug in the USB log transport.
