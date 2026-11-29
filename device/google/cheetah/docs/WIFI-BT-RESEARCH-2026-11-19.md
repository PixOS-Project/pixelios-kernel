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

## Wi-Fi stage 2/3 on gs201 (desk work, 2026-11-19/20)

Scope: everything bluejay ran after A5 (S28 to S36, `--wlan-hold`, the `/sweet-wlan` ADT node, the firmware container,
xnu `sweetwlan=1..6`), ported to cheetah. **Nothing here has run on a cheetah.** Tags as above (RS, DTS, observed, guess).
Code: `tools/gen_wlan_seq.py --soc gs201` (`g_chip_rows`, `g_chip_teardown`), `shim/wlanlink.c`, `shim/shim.c`,
`shim/build.sh --wlan-hold`, `tools/mkadt.py --sweet-wlan`, `tools/pack_wlanfw.py`, `tools/mkpayload.py --wlanfw`,
`xnu/patches/0184-cheetah-wlan-gs201.patch`.

### Why the chip side carries over (RS / observed)
- S28 to S36 talk only to the endpoint and to iATU region 1: CFG window, MEM window, ATU (DBI + 0x300000).
  On gs201 these are the same addresses (soc.json `wlan`, pcie_1 of the captured DTS), and rc.c / rc.h are byte-identical
  to bluejay's (RS, sha in the table's `sources_sha256_16`).
- The endpoint is the same chip: 14E4:4441, subsystem 4389/14E4, BAR0/BAR2 type 0x4 (observed, run
  cycle-20261119T214112Z rows 327, 338, 331, 333).
- So the gs201 table takes the gs101 rows of S28 to S36 **unchanged in kind, block, offset, mask, value, delay, polls and
  order** (the gs101 table is a pinned source of the gs201 table). `tools/test_wlan_seq_gs201.py` checks this row by row.
- Tags were redone per row. A value the cheetah S26/S27 run read keeps `observed`, citing that run and row; every other
  bluejay observation becomes `guess`, and its row stays a one-shot gate (a different gs201 value stops the run first).

### Per step
| Step | Carries over? | gs201 difference | Citation |
|---|---|---|---|
| S28 BAR sizing + assignment | yes | **+2 one-shot gates:** BAR0 read-back == 0xFFFF0004 (64 KiB), BAR2 == 0xFFC00004 (4 MiB). S29's region-1 limit and the ADT `tcm` depend on them. | Preconditions BAR0/BAR2 = 4, high = 0: observed, cheetah run rows 331-334. Sizes: bluejay w3a-n28c (guess on gs201). |
| S29 region 1, BAR0 window, Command MEM | yes | none | Command 0, cfg 0x80 = 0x18001000, 0x88 = 0x00080080, LNKSTA 0x1011, region-1 reset values: observed, cheetah rows 328, 357, 359, 364, 387-393. rc.c region-1 order RS. |
| S30 chip id | yes | none | 0x4389 gate RS (bcmdevs.h). The full word 0x10034389 (S31) is a bluejay value: guess, gated. |
| S31 eromptr / clk / caps | yes | none | eromptr 0x18105000 is a bluejay value: guess, gated (S32 refuses to move the window otherwise). |
| S32 EROM dump | yes | none | Stops at the EOT (bluejay dword 217). The EOT position on gs201 is unobserved; the last row refuses without an EOT. |
| S33 PMU / CA7 / SYS_MEM state | yes | none | Core pages from the bluejay EROM: guess, enforced by `cfg_ok` / `mem_ok`. pmurev 0x28 and CA7 RESET_CTL = 1 are gates. |
| S34 SRPWR | yes, plus srp | The request row is **skipped** (no write) when powerctl shows bits 17 + 9 (srp 1/2). | bluejay w3a-n34 read 0x00030300, which `memw_ok` refuses (PowerDomain id 0). Ported from origin/main f5afe6a (bluejay's fix). |
| S35 SYS_MEM reset + bank | yes, plus srp | The bankidx write and its wait are **skipped** when coreinfo shows ROM banks (srp 3). | bluejay w3a-n35 read 0x115 (nrb 8). Ported from origin/main c454dba. |
| S36 ARM CA7 halt | yes | none | `_ai_core_reset` CPUHALT, RS (aiutils.c via the gs101 table). |

- The srp code is under `#ifdef WLAN_SEQ_SRP`. `boards.py` defines that macro only for a table that has srp rows.
- The teardown head T01-T12 (S32/S29/S28) is gs101's, in the same order.
- On cheetah, T03-T12 restore values that are observed (cheetah run rows 328, 331-334, 357, 387-393).
  T01 restores 0x18000000, the value S29 itself writes.
- Size: 1458 rows, 52 teardown rows, sha 36609de5b235c6da. S00-S27 are unchanged; only their teardown ids moved by 12.

### --wlan-hold (shim)
- Same design as bluejay (origin/main ed95fd4, 094b44f, 42584d0; reviews 21 and 22). The hold step is S30 for both SoCs.
- The code is compiled only into a `-DWLAN_HOLD` image. There, `wlan_link_run(h)` is the hold run, and its only caller
  is `wlan_link_hold`.
- A plain `--wlan-link` object stays byte-identical. Checked: bluejay `--wlan-link=36`, `wlanlink.o`, Image and
  `shim.elf` hashes unchanged.
- shim.c: `wlan_link_hold` is called in the boot-XNU section before `loader_boot`, and `wlan_link_release` runs if
  `loader_boot` returns.
- The cheetah pre-boot `(void)wlan_link_run()` site and the bluejay WLAN section are compiled out of a hold image.
- Build: `--wlan-hold` needs `--boot-xnu` and forces N = 30.

### ADT /sweet-wlan (`tools/mkadt.py --sweet-wlan`, opt-in)
- With the flag off, the default ADT of every board is unchanged.
- Values come from soc.json `wlan`. New gs201 keys (RS, notes.wlan):
  - `tcm_pa` 0x60400000: the S28 BAR2 address, inside the MEM range 0x60000000 + 0xff0000 (DTS l. 12601).
  - `tcm_bytes` 0x400000: gated by S28 (bluejay value).
  - `atu_r2_off` 0x400: rc.h:302-308.
- compatible is `google,gs201-bcm4389-pcie`.

### Firmware container
- How the DHD picks the NVRAM (RS: bcmdhd4389 pantah `dhd_custom_google.c:251-509`):
  - It reads `/chosen/plat` stage/major/minor. Stage 6 is MP, so the revision is "MP1.0".
  - It reads `/chosen/config` sku "GP4BC". The `sku_table` maps that to "ROW".
  - It tries `bcmdhd.cal_MP1.0_ROW`, then `_MP1.0`, then `_ROW` (and the chip-version names), then the plain name.
  - Values from DTS l. 6578-6603.
- vendor.img holds only `bcmdhd.cal` and the `_EVT1.0/_EVT1.1/_PROTO1.0/_PROTO1.1` variants. So on this phone the
  **plain `bcmdhd.cal`** is used (27237 B, crc32 0x6caa3e11).
- CLM: `bcmdhd_clm.blob` (18348 B; dhd.h:521 default path).
- FW: `fw_bcmdhd.bin` 1764018 B, crc32 0x1153ccff. This equals the pin in 0128.
- Container (outside git): `~/pixelios-artifacts/cheetah-fw/wlanfw-cheetah.bin`, 1809680 B.

### XNU levels (patches 0121, 0124-0128 + new 0184)
- 0184 (RS): a node with compatible `google,gs201-bcm4389-pcie` takes the PHY isolation word from the ADT `pmu-iso`
  (one aligned 4-byte word). No gs201 constant is typed in the patch.
- reg/cfg/atu/elbi/tcm/atu-r2-off stay pinned to the gs101 values. They are equal on gs201 (soc.json/DTS).
- A gs101 node takes the unchanged path.

| Level | On cheetah | Notes |
|---|---|---|
| 1 | carries over | Read-only. Needs the hold state: L0, ATU r0/r1, Command MEM, BAR0 0x60000004. On gs201 these are the same table rows. |
| 2 | carries over | Plus the D11 wrappers 0x18121000-0x18123000: a bluejay EROM fact, pinned in 0121, so the run stops if different. |
| 3 | carries over | ATU region 2 over BAR2 0x60400000/4 MiB: needs the S28 gate (tcm) and the ADT `tcm` / `atu-r2-off` (now present for cheetah). |
| 4 | carries over | Firmware image copy: the FW pin is identical. |
| 5 | **blocked (OPEN)** | 0127 refuses an NVRAM input longer than SWW_NV_VARS_MAX 27068 B (bluejay's cal was 27062 B). Cheetah's plain `bcmdhd.cal` is 27237 B, so W11 prints "no usable NVRAM entry" and stops. |
| 6 | blocked by 5 | |

### OPEN
1. Everything above is unobserved on gs201: the chip identities, the EROM layout, the BAR sizes, the S34/S35 words,
   and the hold.
2. Level 5/6 NVRAM bound. Fix options, each needing its own review: (a) a new patch that sizes the input bound for
   27237 B (processed size about 23.8 KB, which fits the vars budget, guess); (b) strip full-line `#` comments on the host,
   but only after checking that `swl_nv_process` / DHD `process_nvram_vars` give identical output.
3. The gs101 soc.json on this branch has no `tcm*` keys. A bluejay `--sweet-wlan` ADT has no `tcm`, so levels 3+ are
   refused on bluejay (origin/main has the keys).
4. The base name of the cal file comes from the vendor listing. `CONFIG_BCMDHD_NVRAM_PATH` / `DHD_NVRAM_NAME` are build
   defines outside the refs.
5. The OPEN list of the S00-S27 section still applies (EL3 RMW, TCXO, rails, SysMMU, UDBG, gs201 object audit).
6. No independent review yet of: the srp skips, hold, `g_chip_rows`, 0184, and the audit changes in
   `tools/test-bluejay-boot.py`. Those changes are: new pins, the hold/srp needles, and the gs201 `wlan_link_run` site.
   That site had broken the bluejay build audit since bb2e7e4 and is now accepted only in its exact form. All of this
   stays on wip (AGENTS rule 8).

## Observed: S28-S36 on cheetah (2026-11-19)

**Run 1: watchdog reset.** The first `--wlan-link=36` run (`logs/cycle-20261119T231036Z.log`) went through S32 and then the
phone reset.
- A `WLAN_LINK_SLOWLOG` run (200 ms per line, `-231533Z`) reset earlier, mid-S28. So the cause is time, not a step: ABL's
  CL0 watchdog stays armed in WDT_ARMED builds and the long table outlasts its period.
- Fix (6e408d3): `ramlog_line` pets the watchdog on every logged line, gs201 WDT_ARMED builds only (WTCNT := WTDAT, the
  kp_pet write). A hang still stops the lines and resets.

**Run 2, with the fix** (`logs/cycle-20261119T232745Z.log`): `reached=S36 stopped=none restore=ok`.

| Step | Result |
|---|---|
| S28 | BAR sizing: BAR0 0xFFFF0004 (64 KiB), BAR2 0xFFC00004 (4 MiB) |
| S30 | Chip id word **0x10034389** (BCM4389 rev 3) |
| S31 | Window 0x18105000; clk_ctl_st 0x02010240 (same as bluejay) |
| S32 | EROM walked to EOT (0x0000000F) |
| S33 | PMU / ARM CA7 wrapper / SYS_MEM wrapper reads ok |
| S34 | `skip: SRPWR request, domain 1 already up (no write)` (powerctl 0x00030300) |
| S35 | SYS_MEM reset + sizing; ROM banks present, so bankidx write skipped (coreinfo 0x00000115, bankinfo 0x0F00039F) |
| S36 | ARM CA7 halt ok |

## Observed: XNU sweet-wlan levels 1-6 on cheetah (2026-11-19/20)
Setup for every level:
- Kernel with 0183 + 0184; ADT `mkadt --sweet-wlan`.
- Shim `--wlan-hold` (`LINK summary reached=S30 stopped=none restore=held`).
- `sweetwdt_stop=90`.
- All runs returned to fastboot.

| Level | Log | Result |
|---|---|---|
| 1 | `cycle-20261119T233646Z` | EROM cores (ARM CA7 0x847, SYS_MEM 0x849 rev 9, PMU 0x827 rev 40, ...). PMU pmucontrol 0x180, caps 0xc4565f28, status 0x412a, min 0x060800ed, max 0x0e4fffff. ARM/SYS_MEM wrappers in reset. "stage 1 done level 1" |
| 2 | `-234241Z` | Wrapper reads extended. "stage 1 done level 2" |
| 3 | `-234836Z` | Run A: 21 RAM banks of 0x20000 → RAM 0x2a0000, ram_end 0x4a0000; CA7 halted (ioctl 0x21); BAR2 mapped. "stage 3 level 3 done" |
| 4 | `-235432Z` | Run B: firmware image written in 27 chunks, each chunk CRC equal to the source; whole read-back CRC **0x1153ccff**, 441005 words |
| 5 | `cycle-20261120T000159Z` | Run C: NVRAM vars 23852 B at bp 0x49a2d0, token 0xe8b4174b, rTLV 0xfeedc0de, all read back |
| 6 | `-000754Z` | Run D: backplane 0 was 0xba3ef000, set to the image's first word **0xbbbef214**, read back |

**NVRAM fit.** Cheetah's `bcmdhd.cal` (27237 B) exceeds the input bound of 0127 (SWW_NV_VARS_MAX 27068). The container
therefore uses a copy with column-0 `#` comment lines and empty lines removed (23848 B; kept outside git at
`~/pixelios-artifacts/cheetah-fw/bcmdhd.cal.stripped`). A Python port of `swl_nv_process` / `swl_nv_dhd` (patch 0127 lines
248-315) gives byte-identical processed output for both files (varsz 23849, checked 2026-11-20). DHD drops exactly those
lines itself.

**Where this leaves us.** Cheetah is now at bluejay's furthest point. Neither device has released the ARM core yet (W-C3:
firmware alive, shared-info and console ring).

## Level 7 design (patch 0185, 2026-11-20; unreviewed, not run)
Boot-arg `sweetwlan=7` = level 6 (W0..W14) plus W15 (release) and W16 (read-only alive check). Code: `xnu/patches/0185-cheetah-wlan-alive.patch`
(`bsd/dev/sweet_wlan_wr.h` rows W15/W16 and six new `swl_wt[]` tuples, new pure header `bsd/dev/sweet_wlan_alive.h`, `sweet_wlan.c` lets level 7 through).
Host test: `shim/wlan_alive_host_test.c` (header extracted from the patch by `shim/build.sh`).

References (read from source): `R` = `~/pixelios-artifacts/refs/wlan-l7/` (outside git, `SOURCE.txt`) = Google bcmdhd `bcm4389`, branch
`android-gs-bluejay-5.10-android13` @ `865527eecf362ea50a1191057bf295a648f807fe`. Its `dhd_pcie.c` has sha256 prefix `20c572fed3265e2c`, the same pin as
research 37's `D` in `soc/google/gs101/wlan_seq.json`, so research 37/40 line numbers carry over. `pci_regs.h` = `refs/wlan-gs201/pci_regs.h`.

### Steps
| Row | What | Source |
|---|---|---|
| W0-W14 | Unchanged (level 6). | patches 0124-0128, 0184 |
| between W14 and W15 | No write. For a CA7, DHD writes the reset vector and then releases the core directly. It does not clear the last RAM word again; that word holds the length token, and DHD's poll treats the token as "not yet". | `R/dhd_pcie.c:10226-10227`, `:10343-10344`, `:13639` |
| W15 pre | Read cfg Command. Unless the low half is `0x0002` (memory decode on, `PCI_COMMAND_MASTER 0x4` clear), stop with nothing released. Log the CA7 IOCTL and RESET_CTL. | `pci_regs.h:42-43` |
| W15 | `_ai_core_reset(bits 0, resetbits 0)` on the CA7 wrapper `0x18120000`, with the same waits as the W6 halt (`swl_core_reset`). The writes are RESET_CTL := 1, IOCTL := `0x3` (FGC \| CLOCK_EN), RESET_CTL := 0, IOCTL := `0x1` (CLOCK_EN), which clears CPUHALT. | `R/dhd_pcie.c:10343-10344` (`si_core_reset(sih,0,0)`), `R/aiutils.c:1241-1317`, `R/include_hndsoc.h:266-267`, `R/include_aidmp.h:362` |
| W15 tuples | Four run-5 `SWT_ONCE` tuples, chained by `pred1` and starting after `SWT_RESET0`. The first needs old RESET_CTL = 0 and companion IOCTL = `0x21` (W6's halt). Restore group CA: a stop inside W15 puts the CA7 back into reset. | `swl_wt[]` |
| W16 poll | Up to 200 reads of the last RAM word (`ram_end - 4` = `0x49fffc`), 10 ms apart (2 s), with the link/EP preconditions (including Command `0x0002`) re-read before each read. Keep polling while the word is 0 or the token. All-ones means dead. Any other value is the shared address. | `R/dhd_pcie.c:593-599` (Linux build: `MAX_READ_TIMEOUT` 2 s), `:13604`, `:13613`, `:13637-13652` |
| W16 address check | Accepted only if 4-aligned and `[addr, addr + 0x54)` lies in `[0x200000, ram_end - 4)`. Otherwise stop `why=shared address` with no read through the address. DHD's check is `addr < ram_base` or `addr > shaddr` invalid; ours is stricter (CR-20). | `R/dhd_pcie.c:13695-13696` |
| W16 struct | Read 21 words (`0x00..0x50`) and log: flags, with the protocol version `flags & 0xFF`, DHD's compatibility rule (5, 6, 7 or `<= 7`), ASSERT_BUILT `0x100`, ASSERT `0x200` and TRAP `0x400`; then trap_addr, assert_exp/file/line, console_addr `0x14`, msgtrace, fwid `0x1C`, dma_rxoffset `0x24`, rings_info `0x30` and flags2 `0x50`. | `R/include_bcmpcie.h:358-406`, `:54-57`, `:281-282`, `:35-38`; `R/dhd_pcie.h:38`; `R/dhd_pcie.c:13569-13587`, `:13743-13759` |
| W16 console | `hnd_cons_t` at console_addr: `log.buf +0x8`, `log.buf_size +0xC`, `log.idx +0x10`. The 7-word header must lie in RAM. Refused unless `0 < size <= 16 KiB`, `[buf, buf+size)` lies in RAM, and `idx <= size`. Five polls 500 ms apart. Each poll re-reads the header; a moved buffer or size is refused. It prints `last..idx`, or on wrap-around `last..size` then `0..idx` (DHD's `last` starts at 0). Lines end at `\n` or at 190 characters; `\r` is dropped; bytes outside 0x20..0x7E become `.`; at most 8192 bytes are printed, the rest are counted as dropped. Each line is printed as `SWEET WLAN: fw\| <text>`. | `R/include_hnd_cons.h:60-88` (`buf` is uint32 under `BCMDONGLEHOST`, `R/Kbuild:95`), `:41,45,57` (largest LOG_BUF_LEN); `R/dhd_pcie.c:4703-4793`; `R/dhd_pcie.h:55` |
| W16 trap | If TRAP is set, read `trap_t` at trap_addr (range-checked, `0x50` bytes) and log type, epc, cpsr, spsr, lr, pc. TRAP or ASSERT gives the `firmware trap` stop, after the console has been printed. | `R/include_hnd_armtrap.h:41-52`, `R/dhd_pcie.c:5108-5111` |
| W16 timeout | Log CA7 IOCTL/RESET_CTL (read-only; the BAR0 window is still on the wrapper), then stop with `why=timeout`. | `R/dhd_pcie.c:13697-13706` |
| W16 windows | The reads go through BAR2. Below `0x400000` they use window 0; at or above it they use window `0x400000` (cfg 0x84). Window moves go through two reusable run-5 tuples (`SWT_W84_TAIL_E` old 0, `SWT_W84_ZERO_E` old `0x400000`), and each move re-reads the preconditions. The move to the tail window arms the restore of cfg 0x84 to 0. W16 ends with cfg 0x84 = 0. The existing run-2 read ranges already cover these BAR2 reads (no new `swl_rt[]` row). | `R/dhd_pcie.c:6149`, `6193-6197`, `6232` |

`x->done` became 64-bit because the table now has 34 tuples. The glue (`sw3_wr`) is unchanged: the CA7 wrapper IOCTL/RESET_CTL and the cfg 0x84 values
0 / `0x400000` were already in its store set.

### Bus master decision (read from source)
- S29 writes Command := `0x0002`, MEMORY only. MASTER is deliberately not set (gs201 table row 446, same as gs101 row 400). XNU's `swl_pre_ep` requires
  `Command & 0xFFFF == 0x0002`. `swl_wpre()` re-reads it before every store, every 64 KiB image chunk and (new) every W16 poll, and W15 checks it once more. So
  **bus mastering is OFF** during level 7, and stays off.
- DHD enables it at probe (`R/dhd_pcie_linux.c:1950` `pci_set_master`). That is a deliberate deviation here. With BME = 0, a PCIe function must not
  issue memory requests (guess from the PCIe spec, not in refs). The firmware therefore cannot DMA into host memory, and it cannot send an MSI, which is
  a memory write. MSI was never enabled either.
- Whether the firmware DMAs before the host programs rings: not settled from source (we have no firmware source). Host-side ring and scratch addresses in
  pciedev_shared are written by the host in DHD (`dhd_bus_init` path), and we write none, so the firmware has no host address to target (guess). BME off
  makes this question moot for safety.

### Outcomes and their log lines
- Alive: `SWEET WLAN: W16 last RAM word <addr> after N polls ...`, then `W16 shared ... flags ... (version V, dhd compatible 1 ...)`, then
  `W16 console ... (ok)`, then `SWEET WLAN: fw| ...` lines, then `W16 console idx .., B bytes printed, D dropped (ok)`, and finally
  `SWEET WLAN: stage 3 level 7 done alive shared=<addr> polls=N version=V flags=.. flags2=.. fwid=.. console=.. cons=ok|none|refused|read-failed bytes=B dropped=D`.
- Timeout: `W16 no shared address in time: CA7 ioctl .. reset_ctl ..`, then `W16 STOP: timeout`, then `restore space 1 win 0 off 0x84 := 0 ok`, and finally
  `SWEET WLAN: stage 3 level 7 stopped at W16 why=timeout last=<token> polls=200 shared=0 flags=0 restore=ok`.
- Trap or assert: the console lines and `W16 trap type .. epc .. lr .. pc ..`, then `stage 3 level 7 stopped at W16 why=firmware trap ... shared=<addr> flags=<.. 0x400 ..>`.
- Garbage pointer: `W16 shared address <x> refused (kind 3 ...)`, then `stopped at W16 why=shared address`.
- Failure inside the release: `W15 STOP: ...`, then `restore ... off 0x800 := 0x1` (CA7 back into reset), then `stopped at W15 why=...`.
- Any earlier stop (W0-W14) prints the same `stage 3 level 7 stopped at W<n> why=...` line.

### Leaving the chip as it is
After the summary line the CA7 keeps running (or sits in reset after a W15 stop). No re-halt: it would add four more wrapper writes, and with BME off
a running firmware cannot reach host memory. The run then ends in a watchdog reset. Whether that reset drops WLAN_EN or PMU power to the chip has
not been checked (OPEN 4). A re-halt would only be better if a later run in the same boot touched the chip again, and nothing does.

### OPEN
1. Not run on hardware. Level 6 is the last observed state (`-000754Z`).
2. 2 s is DHD's Linux timeout. A first-boot firmware might need longer (brcmfmac uses 5 s, research 37 s.7). A timeout run should be repeated once with
   `SWW_ALIVE_POLLS` 500 (still at most 5 s) before concluding anything.
3. MULTIBP: DHD requests SRPWR again in `dhdpcie_readshared` (`R/dhd_pcie.c:13609-13611`). We do not: W3 showed domain 1 already up (read-only), and it
   is not re-read after the release (deviation).
4. Does the watchdog reset at the end of the run power the BCM4389 off (WLAN_EN low, PMU reset)? Not checked. Check the WLAN_EN GPIO state at the next
   shim start (`--wlan-probe` read) before trusting a "fresh chip" assumption.
5. The firmware could change PCIe state while it runs (ASPM/L1, BAR or window registers). `swl_wpre()` stops on any precondition change; the cfg 0x84
   restore still runs then (`swl_restore` skips only BAR0 groups when a precondition fails).
6. The pciedev_shared layout comes from the host header (the firmware build is not in refs). If version != 7, offsets above `0x1C` may differ (guess);
   only the summary line uses them.
7. The console `buf` field width assumes a 32-bit dongle pointer (CA7, `BCMDONGLEHOST` host view). A 64-bit layout would show up as a refused console.
8. Needs an independent review before it leaves `wip/*` (AGENTS rule 8); the review must use a different model family.

## Observed: level 7, firmware ALIVE (2026-11-20)
**First run** (0185 only, `logs/cycle-20261120T003325Z.log`) stopped at W15. Right after the release the CA7 wrapper read
RESET_ST 0x1 with IOCTL 0x1 / RESET_CTL 0. The CA7 was put back into reset (`restore=ok`).
- Patch 0186: for W15 only, a nonzero RESET_ST is now logged instead of being a stop, because DHD never checks it after the
  final IOCTL.

**Second run** (0185 + 0186, kernel built 2026-11-20, `logs/cycle-20261120T004051Z.log`), *observed on hardware*:
- W15: RESET_ST read 0 this time, so the earlier 0x1 was transient. "CA7 released (CPUHALT clear)".
- W16: after 59 polls (~0.6 s) the last RAM word changed from the token to **0x3cf02c**, the pciedev_shared address.
  - flags 0x70050107 (protocol version 7, assert built, no assert, no trap), flags2 0x40943041, fwid 0x68777be5
  - console 0x47fef8, rings_info 0x40c870
- Firmware console: ring 8192 B, 1399 bytes read, 0 dropped. Excerpt:
  - `RTE (PCIE-MSGBUF) 20.101.91 (wlan=r1098710 c1 release2) on BCM4389 r3 @ 29.985/160.501/1002.823MHz`
  - `pciemsgbuf0: Broadcom PCIE MSGBUF driver`
  - `wl0/wl1/wl2: Broadcom BCM4389 802.11 Wireless Controller 20.101.91`
  - Slice0 5G, Slice1 2G, Slice2 2G+5G
  - `Firmware boot took 616596 us`, `ThreadX v5.6 initialized`
- Summary line: `stage 3 level 7 done alive shared=0x3cf02c polls=59 version=7 ... cons=ok bytes=1399 dropped=0`.
- Bus master stayed off throughout (EP command 0x100002).

So the BCM4389 firmware boots on cheetah under XNU, completing W-C3 ("firmware alive"). Neither device had reached this
before.

**Next:** the msgbuf protocol (rings_info at 0x40c870). This needs host DMA buffers, so bus master on plus the PCIe SysMMU /
S2MPU question for gs201 (`use-sysmmu = true`), then the IOCTL path (e.g. "ver", "cur_etheraddr"), then events / scan.
