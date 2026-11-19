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

## Wi-Fi PCIe link-up on gs201: the bluejay `--wlan-link` chain ported (desk work, 2026-11-19)

Scope: the bluejay milestones A1-A5 (docs/WIFI-COVERAGE.md): link L0, link report, iATU layout, CFG0 region and endpoint id, endpoint config dump. That is steps S00 to S27 of the
table. **Nothing here has run on a cheetah.** Tags: *RS* = read from source, *DTS* = the captured DT (`device/google/cheetah/hardware/kernel-devicetree.dts`), *observed* (with the run),
*guess*.

**Sources.** Copies in `~/pixelios-artifacts/refs/wlan-gs201/` (not in git). Its `SOURCE.txt` lists the commits:
- soc/gs pantah `057ab18a9cc0`: dwc-whi, pinctrl, pd_el3, el3_mon.h, exynos-smc.h
- devices/google/gs201 `606d4345`: `dts/`
- devices/google/pantah `f72c062f`
- common android14-6.1 `b07b626e`: dwc generic, `pci_regs.h`, `exynos-pinctrl.h`
- bcmdhd bcm4389 pantah `1366c40e`: `dhd_custom_google.c`, `dhd.h`, `include/pcicfg.h`

The table is `soc/google/gs201/wlan_seq.json`. It is generated by `tools/gen_wlan_seq.py --soc gs201`. The table's `deviations` and `open` keys repeat the lists below.

### What is the same (RS)
- `pcie-exynos-rc.c`, `pcie-exynos-rc.h` and `pcie-exynos-common.h` are byte-identical between pantah and bluejay. Their sha256/16 values are 46adfc69735aa815, 06915759330e1afc and 99c5a3cad6c0c8f5, the same hashes the gs101 table pins.
- So these steps are the same sequence, cited from the same rc.c lines: PHY isolation call, I/A (S14), lock waits (S15), soft resets (S16-S18), DBI EQ off (S19), PERST high (S20), L1/QCH/NAK options (S21), LTSSM (S23), and the cfg0 viewport (S26).
- DT facts the rc.c paths depend on (DTS, `pcie@14520000` l. 12585-12632): num-lanes 1, use-ia "true", ip-ver 0x984500, ep-device-type 1 (EP_BCM_WIFI per gs201-common.dtsi:374), max-link-speed 2, pcie-clk-num = phy-clk-num = 0. The generator checks each one.
- Same addresses (DTS l. 12611 = gs201-pcie.dtsi:76-83): ELBI, PMA, PCS, DBI, CFG, I/A. ATU = DBI + 0x300000. MEM = 0x60000000 (ranges, l. 12601).
- WLAN_EN high, then 200 ms: `dhd_custom_google.c:601`, `:566`, `dhd.h:3137`. The file is byte-identical to bluejay's (3f552ec8cb1957e2).

### What differs, stage by stage

**Rails (RS/DTS).** pcie_1 vreg1/vreg2 are S2MPG13 LDO3S/LDO18S (gs201-common.dtsi:376-377). Both are always-on.
- No table step, as on bluejay.
- `--wlan-rails` (S2MPG10, ACPM) stays gs101-only. The gs201 rail state is unread (OPEN).

**WLAN_EN (RS/DTS).**
- gs201: gph2-4 (`pcie,wlan-gpio = <&gph2 4 0x1>`, gs201-common.dtsi:375; wl_reg_on gs201-cloudripper-wlan.dtsi:51; DTS l. 12621/12629, phandle 0x190 = gph2, l. 15656-15660). bluejay: gpp14-2.
- WLAN_EN is in the PERST bank, so the WLAN_EN rows are GPH2 rows. wlanlink.c's GPH2 pin set grows by exactly pin 4 (`WLAN_GPH2_EN_PINS`; 0 on gs101). There is no GPP14 block.
- gph2-2 and gph2-3 are the GPS mcu-resp and nstandby pins (gs201-common-gps.dtsi:35, 37, 66-80). gph2-5 is DEV_WAKE. The allowlist and the host test keep all three untouchable.
- Linux order: `gpio_direction_output(wlan_gpio, 0)` (rc.c:1994), then dhd_wlan_power(1).

**PERST, CLKREQ, pinctrl (RS/DTS).**
- PERST gph2-0 and CLKREQ gph2-1 (function 2) are as on bluejay. The bank layout is pinctrl-gs201.c bank_type_6 (:59-62); gph2 is at offset 0x0 (:148).
- Pad values come from gs201-pinctrl.dtsi:344-358 and are cross-checked against the compiled DTS nodes:
  - pcie1_clkreq: pud 3, drv 0, con-pdn 3, pud-pdn 3.
  - pcie1_perst: pud 0, drv 0, con-pdn 3, pud-pdn 0.
  - GS101_PIN_DRV_2_5_MA is 0 in the gs201 tree's gs101-pinctrl.h. The PERST pud/pud-pdn rows are new (the gs101 node has none).
- New on gs201: S00 gates the pin 0/1 pad fields against the observed start values. The teardown writes exactly those back (CR-17).
  - Observed values, run cycle-20261119T193303Z: PUD 0x00111101, DRV 0, CONPDN 0xAAA, PUDPDN 0x00111111.
- Not applied, as on bluejay (review M1): the cfg_wlanen pad fields, wlan_host_wake (gpa6-1, ALIVE pinctrl) and wlan_dev_wake (gph2-5). All three are in pinctrl-0 (gs201-cloudripper-wlan.dtsi:45).

**PMU PHY isolation (RS).**
- How Linux writes it: `exynos_pcie_phy_isolation()` = `rmw_priv_reg(pmu_alive_pa + pmu_offset, PCIE_PHY_CONTROL_MASK, val)` (rc.c:393-407).
  - That is an SMC: `SMC_CMD_PRIV_REG` 0x82000504 with option RMW 2, mask and value (exynos-pd_el3.c:66-77, exynos-smc.h:45, exynos-el3_mon.h:23).
  - A plain regmap write happens only as the fallback when the SMC returns nonzero (rc.c:404-406).
  - Not `exynos_pmu_update`.
- Address: pmu_alive_pa = the syscon reg start, 0x18060000 (rc.c:1968-1979; gs201.dtsi:496-498; DTS l. 5032-5035). Plus pmu-offset 0x3ec4 (gs201-pcie.dtsi:116, DTS l. 12616): **0x18063EC4, bit 0** (rc.h:120; BYPASS = 1, common.h:52).
- **The difference:** gs201 has no `use-phy-isol-en` (not in the DTS node, not in any gs201/pantah dtsi).
  - So `use_phy_isol_con` is false (rc.c:1934-1947), and rc_poweron and rc_poweroff skip their calls (rc.c:3388-3389, 3667-3669).
  - Linux releases the isolation once at probe, in `exynos_pcie_rc_resumed_phydown()` (rc.c:2686, called at rc.c:5345). It leaves it released.
  - It isolates again only in suspend_noirq with the link down (rc.c:5445).
- The table keeps S05 as the same audited EL3 RMW helper (wlansmc.c; x1 = WLAN_PMU_PCIE1_ISO = 0x18063EC4, checked in the disassembly of the cheetah `wlansmc_link.o`). The teardown clear restores the observed start state 0.
- Deviation: Linux releases the isolation at probe, before WLAN_EN. The table releases it after WLAN_EN and the 200 ms wait, as on bluejay (guess: harmless; bluejay ran this order, run w3a-n23).
- Observed: plain MMIO read 0 (run cycle-20261119T193303Z).

**Clocks (RS/DTS).**
- No clk-framework clocks (pcie-clk-num = phy-clk-num = 0). S06 is the same empty step.
- resumed_phydown also checks PMU+0x3C10 (TCXO) and clears CMU_HSI2 0x14400800 bit 28 (rc.c:2688-2711). That is not in the table, as on bluejay (OPEN).
  - 0x14400800 read 0xF1000000 on cheetah, so bit 28 is set (observed, run cycle-20261119T193303Z).
- use-sysmmu = "true": rc_poweron calls `pcie_sysmmu_enable()` (rc.c:3416-3418). Not replayed (deviation). It guards endpoint DMA, which A1-A5 never start (guess: link training does not need it).

**PHY cal (RS, `pcie-exynos-gs201-rc-cal.c`, CAL ver 210802).**
- phy_all_pwrdn_clear also writes PCS +0x184 := 0 (:106), so the PCS block probe moves to S08 (it reads PCS 0x184, which Linux reads in phy_all_pwrdn :70).
- phy_all_pwrdn (teardown) also clears PCS 0x184 bits 0xB0 (:70-72).
- phy_config:
  - It starts with a check of 6 PMA reset values (reset_table :124-131, loop :146-151; Linux only logs a mismatch). Decision: **6 one-shot gate rows in S10**, whole-word compare as Linux does. A mismatch stops the run before the first PHY config write and tears down.
  - New PMA values: S12 has 137 rows against gs101's 114.
  - An unconditional `for (i = 0; i < 2; i++)` loop (:323-332) also writes the lane-1 registers 0x13CC-0x13E4. They are unrolled.
  - New PCS rows: 0x154 0x700D5, 0x150 0x300FF, 0x170 0x40, 0x008 bits 4/5, 0x190 0x100B0808.
  - Extras: 0x5D0 RMW (bit 4 set, bit 3 clear) plus its dev_dbg read (logged), and 0xBF4 := 4 (AFC restart).
- **The 28 `exynos_udbg_write()` writes (:394-427) are left out** (deviation). They configure a debug trace/dump unit at UDBG 0x14560000 (guess: not part of link bring-up). The UDBG block is not in the allowlist.

**Link training, DBI, ATU, CFG (RS).**
- S14-S23 and S24-S27 read and write the same offsets as gs101. S22 is skipped the same way, with the same blocker.
- The S26 teardown writes the iATU region-0 reset values observed on bluejay (run w3a-n25). On gs201 they are unobserved. So S25 ends with 7 one-shot gates on exactly those values: S26 starts only if they hold, and the teardown then writes back what was read.
- The endpoint answer (14E4:4441) is expected, not observed.

**Size.** 394 rows (244 writes) and 40 teardown rows. The default N is 19 (PERST never raised). The last step is 27.

### Shim and build
- `soc/google/gs201/soc.json` gets a `wlan` block: 14 keys, each cited in `notes.wlan`. `not_derived` now lists only the gs101-only wlan keys.
- `shim/wlanlink.c`:
  - The SoC gate is gs101 or gs201.
  - `WLAN_EN_OWN_BANK` / `WLAN_GPH2_EN_PINS` select the WLAN_EN form from the generated macros.
  - The GPP14 branch is compiled only on gs101.
  - The gs101 objects and the bluejay `--wlan-link=27` Image are byte-identical to before.
  - The audit pins were updated (w32_allowed text, base_of sha). There are 3 new source mutants.
- `shim/wlansmc.c`: the gate adds gs201, but only for the `--wlan-link` variant. `--wlan-smc-read`, `--wlan-iso`, `--wlan-en` (wlanen.c, GPP14), `--wlan-rails` and the level-1/2 wlanprobe stay gs101-only.
- `shim/build.sh`: `--wlan-link` is accepted on gs101 and gs201. The N bound comes from the SoC table.
- New host test: `shim/wlanlink_gs201_host_test.c` (fake gs201 SoC, N = 7 to 27). New unit test: `tools/test_wlan_seq_gs201.py`.
- Build: `tools/pix build cheetah --avb --usb-gadget --wlan-link=N`, or `shim/build.sh --board cheetah --avb --usb-gadget --wlan-link=N`.

### OPEN (not in the table, or unverified)
1. EL3 on gs201: its answer to SMC_CMD_PRIV_REG READ/RMW of 0x18063EC4 is unobserved. wlansmc refuses unless the SMC READ equals the MMIO word.
2. TCXO PMU+0x3C10 and CMU_HSI2 0x14400800 bit 28 (resumed_phydown). Not replayed. PMU+0x3C10 is unread on gs201.
3. The S2MPG13 LDO3S/LDO18S rail state is unread.
4. The SysMMU enable is not replayed.
5. The UDBG debug writes are left out.
6. The iATU reset values on gs201 are gated, not observed.
7. S28 and later (BAR sizing, region 1, BAR0 window, backplane) are not ported. Their gs101 rows rest on bluejay observations.
8. The object audits of `tools/test-bluejay-boot.py` run on gs101 builds only. The cheetah `wlanlink.o` / `wlansmc_link.o` are checked only by the host test and by hand (disassembly). A gs201 object audit is missing.
9. The gs201 writer code has had no independent review (AGENTS rule 8).

## Observed: Wi-Fi link table on cheetah
*Observed on hardware* 2026-11-19, `--wlan-link=7` (commit after b0db48e), `logs/cycle-20261119T205958Z.log`.

| Step | Read-back |
|---|---|
| S00 gates | Passed, matching the WLBT_STATE start values |
| S01-S02 | PERST/WLAN_EN outputs low (rd 0x00010001) |
| S03 | WLAN_EN high: gph2 DAT 0x12 (pins 1 and 4) |
| S04 | 200 ms wait |
| S05 | EL3 SMC RMW releases the PHY isolation: 0x18063EC4 reads 0x1. So EL3 accepts the gs201 PMU address. |
| S07 | PERST/CLKREQ/WLAN_EN pinctrl "active" (rd 0x00010021) |

Summary `reached=S07 stopped=none restore=ok`. iOS booted normally afterwards.

- **Firmware.** The cheetah vendor image (cp3a.261005.002.a1) ships `fw_bcmdhd.bin` with length 1764018 and CRC32
  0x1153ccff. That is the same firmware the bluejay XNU path pins in 0128. The copy is kept in
  `~/pixelios-artifacts/cheetah-fw` (outside git).
- **`aoc.bin`** is not in vendor.img; only `etc/aoc/*.dat` is there.

**Steps 19 / 23 / 27** (*observed on hardware* 2026-11-19, `logs/cycle-20261119T211341Z.log`, `-212724Z.log`,
`-214112Z.log`). Every run ended `stopped=none restore=ok`, and iOS booted normally after each.

| Step | Result | Read-back |
|---|---|---|
| S19 | PHY configured; the 6 PMA reset-value gates passed | 0xA5A5144D |
| S23 | **Link up** (LTSSM 0x11 = L0, as on bluejay) | 0x0300A711 |
| S24 | Link report | ends 0x03009511 |
| S25 | iATU region-0 reset values gated and held | |
| S26 | CFG0 outbound; endpoint ID word **0x444114E4** (vendor 14E4, device 4441), class word 0x02800003 | |
| S27 | Endpoint config dump (63 rows) | |

S27 detail: BAR0/BAR2 = 0x4 (64-bit memory BARs, unassigned), subsystem **0x4389 / 0x14E4**, capability chain starting at
0x48 (0x58, 0x68, 0xAC follow). These are the same values as bluejay's A5.

So cheetah has reached the bluejay A1-A5 milestones. Next is A6 (BAR assignment, first CFG writes) and the firmware path
of patches 0121-0132 (re-checked against gs201: the firmware pin is identical).
