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
