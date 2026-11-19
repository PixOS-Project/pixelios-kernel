# Cheetah: Wi-Fi / Bluetooth research, 2026-11-19

Desk research only. No device access and no code yet. Tags: *read from source* (RS), *from DTS*, *from repo doc*, *guess*.

## Sources
- google-modules/soc/gs pantah `057ab18a9cc0` (SG) and bluejay `2040787`
- devices/google/pantah `f72c062f` and devices/google/gs201 `606d4345`
- bluetooth/broadcom `07ab6e37`
- Linux v6.12 `btbcm.c` / `hci_bcm.c`
- Strings from the cheetah factory `vendor.img`; not extracted to the repo
- The D22AP ADT

## Chip
- **BCM4389 for Wi-Fi and BT.** pantah `BUILD.bazel:116` (bcmdhd4389), DTS l.12625 (wlan, ch-num 1), DTS l.5827 (BT
  "goog,nitrous"). (RS / DTS)
- **Firmware names:** Wi-Fi `fw_bcmdhd.bin`; BT `BTFW_B.hcd` / `BTFW_D.hcd` (vendor.img strings). The firmware pin in
  0128 is bluejay's and must be re-pinned for cheetah (guess: the bytes differ).

## Wi-Fi: PCIe
- **Same instance as bluejay** (DTS l.12585-12632, iomem.txt:41-56):
  - `pcie@14520000`, ch 1, 1 lane, Gen2.
  - Unchanged: DBI 0x14800000, CFG 0x60FFE000, MEM 0x60000000, PMA 0x14550000, PCS 0x14540000, SYSREG 0x14420000.
  - New: UDBG 0x14560000.
- **Differences** (DTS; pinctrl-gs201.c SG):
  - PMU is the syscon 0x18060000, so the PHY isolation word is 0x18063EC4.
  - WLAN_EN gph2-4 (pinctrl@14440000). PERST gph2-0, CLKREQ gph2-1, DEV_WAKE gph2-5.
  - HOST_WAKE gpa6-1 (0x180E0000).
  - PHY rails are S2MPG13 LDO3S/LDO18S, both always-on.
  - `use-sysmmu` is true.
- **Driver code** (RS): rc.c, rc.h and common.h are byte-identical to bluejay. `pcie-exynos-gs201-rc-cal.c` has the
  same structure as the gs101 cal, but different values: 151 vs 133 writes, extra PCS rows, about 30 UDBG debug writes,
  and a check of 6 PMA reset values.
- **Porting:** the shim `wlanlink.c` table can be ported with a new `soc/google/gs201/wlan_seq.json`, plus allowlist /
  PMU / GPIO changes and widening the SOC_GS101 gates (guess for the exact effort).

## Bluetooth: UART
- **UART** (vendor HAL `UartPort=/dev/ttySAC18`; DTS l.7273-7298):
  - `serial@181B0000` (USI18), sysreg 0x180204E4.
  - Pins gpa3-0..3 function 2.
- **GPIOs** (DTS l.5827-5837; pinctrl-gs201.c:122):
  - BT_REG_ON gpp16-2, DEV_WAKE gpp16-3 (pinctrl@10840000 + 0x200).
  - HOST_WAKE gpa6-6.
- **Power-up** (nitrous.c:615-646, RS): REG_ON low, 30 ms, REG_ON high, DEV_WAKE high, then 10-20 ms.
- **HCI** (Linux btbcm.c:278,318 and hci_bcm.c:1311, RS):
  1. 115200 baud.
  2. HCI_Reset `01 03 0C 00`, expect `04 0E 04 01 03 0C 00`.
  3. Read_Local_Version `01 01 10 00`.
  4. Patchram: 0xFC2E, then records.
  5. Baud change: 0xFC18.
  - That BCM4389 follows this flow is a guess.
- **iOS D22AP ADT** (parsed, RS): `arm-io/uart1/bluetooth`, compatible `bluetooth,n88`, 3,000,000 baud, Broadcom-class
  chip. This is the same transport family (guess).

## Plan (shortest visible results)
1. **[read-only] Shim probe:**
   - BT: UART18 registers, sysreg USI mode, gpa3 / gpp16 / gpa6 pin state.
   - Wi-Fi: PMU 0x18063EC4, gph2 pin state, CMU_HSI2 0x14400800.
2. **[write, review + user confirmation] BT HCI:** HCI reset and version read from the shim. Teardown: REG_ON low.
3. **[write, review + user confirmation] Wi-Fi:** gs201 `wlan_seq.json`, link up to L0, then read endpoint config
   (expect 14E4:4441), as bluejay A1-A5.

## Observed: state after ABL
*Observed on hardware* (shim `WLBT_STATE=1`, `logs/cycle-20261119T193303Z.log`). All reads returned without a fault.

| Block | Values | Meaning |
|---|---|---|
| gph2 (Wi-Fi) | CON 0, DAT 0x2, PUD 0x00111101 | All pins inputs, PERST/WLAN_EN low (pin 1 CLKREQ high): **Wi-Fi off** |
| gpa6 | CON 0, DAT 0 | Host-wake inputs low |
| gpp16 | CON 0x33, DAT 0x3 | Pins 0/1 function 3 (other users), BT_REG_ON (2) and DEV_WAKE (3) inputs: **BT off** |
| gpa3 (UART18 pins) | CON 0 | Not muxed to UART |
| USI18 sysreg | 0x180204E4 = 0 | No USI mode set (0x180204E8 = 2) |
| UART18 | Registers 0x00-0x38 all 0; USI_CON 0xC4 = 1 (USI in reset); USI_OPTION 0xC8 = 1; 0xCC = 0x02010202 | Registers readable (clock on), never set up |
| PMU 0x18063EC4 | 0 | PCIe PHY isolation word, plain read works |
| CMU_HSI2 0x14400800 | 0xF1000000 | |

**Conclusion:** ABL leaves both radios unpowered and unconfigured. Any BT or Wi-Fi bring-up starts from zero (pin mux, USI
mode, GPIO power, clocks).

**UART18 clock** (RS, cal-if/gs201):
- It is the APM's USI0 UART clock: DT `<0x74 0x0b>` = MUX_APM_FUNC and `<0x74 0x0e>` = DOUT_CLK_APM_USI0_UART (gs201.h:15-20).
- CMU_APM 0x18000000: MUX 0x1000 (OSCCLK_APM / FUNCSRC / PAD), FUNCSRC 0x1004 (PLL_ALV 787 MHz /2 /4 /16), DIV 0x180c.
- These are read in the next probe (WLBT_STATE with cmu_apm).

**UART18 clock, measured** (*observed on hardware*, `logs/cycle-20261119T194647Z.log`, CMU_APM 0x18000000):

| Register | Offset | Value | Decoded |
|---|---|---|---|
| MUX APM_FUNC | 0x1000 | 0x1 | FUNCSRC |
| FUNCSRC | 0x1004 | 0x0 | PLL_ALV_DIV2 |
| GATE APM_FUNC | 0x2084 | 0x00200000 | CG_VAL set, auto |
| DIV USI0_UART | 0x180c | 0x1 | DIVRATIO 1 → /2 |
| IPCLK gate | 0x209c | 0x00200000 | on |
| PCLK gate | 0x20a0 | 0x00200000 | on |
| RSTNSYNC gate | 0x20f8 | 0x00200000 | on |
| QCH | 0x3064 | 0x003F0002 | |

So the UART clock is PLL_ALV 787 MHz (RS: FIXEDRATE, cmucal-node.c:3557) / 2 / 2 = **196.75 MHz**. The arithmetic is
read from source plus the measured selects; the PLL rate itself is not measured.

**Correction.** The UART18 IP clock is DOUT_CLK_APM_USI**1**_UART: DT id 0x0e = CLK_APM_BASE 10 + 4, gs201.h:20. Its
divider is at 0x1814. The 0x180c value read above belongs to USI0.

## Observed: Bluetooth HCI over UART18 (BT_HCI step)
*Observed on hardware* 2026-11-19, shim `BT_HCI=1` (commit d814306), `logs/cycle-20261119T200032Z.log`.

**Clock.** CMU_APM: mux 1, funcsrc 0, div1814 = 1, all gates on. That gives a UART clock of 197,000,000 Hz (ALV/2 394
MHz / 2, cal FIXEDRATE). Divisor for 115200 baud: UBRDIV 0x69, UFRACVAL 0xE.

**Writes, all read back as written:**
1. USI18 mode 0 → 1.
2. gpa3 PUD 0x1111 → 0, CON 0 → 0x2222.
3. UART set up (UCON 0xF3C5, RTS/CTS on).
4. gpp16 pins 2/3 set to output low (CON 0x33 → 0x1133, PUD 0x1100 → 0).
5. 30 ms later REG_ON high, then DEV_WAKE high, then a 200 ms wait.

**Result:**
- HCI_Reset: Command Complete, status 0.
- Read_Local_Version: status 0, HCI version 0x0A (5.1), HCI revision 0x2000, LMP version 0x0A, LMP subversion 0x6209,
  manufacturer 0x000F (Broadcom).
- So the BCM4389 Bluetooth core is alive and talks H4 at 115200 8N1 with flow control, with no firmware download.
- No byte arrived before the first command. UMSTAT was 0x11 after power-on (bit 0 CTS set: the chip asserts RTS).
  BT host-wake (gpa6) stayed 0.

**Restore.** REG_ON and DEV_WAKE low, gpp16, gpa3 and the USI mode back to their recorded values, UART back into USI
reset. All read back as recorded.

**Next for BT (not started):**
1. Patchram download of `BTFW_*.hcd` from the user's own vendor image, kept outside git.
2. Baud change (0xFC18).
3. The XNU side: UART driver, ADT node, bluetoothd transport. Long road; see the iOS notes above.
