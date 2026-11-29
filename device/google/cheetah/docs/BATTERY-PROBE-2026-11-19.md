# Cheetah: battery / charger read-out (shim BATT_READ), 2026-11-19

## Bus
*Observed on hardware* (shim `I2C_STATE=1`, `logs/cycle-20261119T143138Z.log`): hsi2c@10D60000 (USI13, PERIC1) is left by
ABL in auto mode and idle, so it can be used without init:
- **CMU:** mux 0x10, div 0, gates 0x00200000, QCH 0x003F0002.
- **USI and pins:** USI mode 4 (I2C); gpp25 CON 0x22 (function 2).
- **Controller:** CTL 0x48, FIFO_CTL 0x00080083, CONF 0x980110FF (AUTO_MODE), AUTO_CONF 0x00030001,
  TRANS_STATUS 0x00080001 (idle), USI_CON 0.

## Transaction
*Read from source*: `shim/hsi2c.h` follows Linux `exynos5_i2c_xfer_msg`:
1. Write the register byte with no STOP.
2. Read N bytes after a repeated start, with STOP.
3. Poll to completion.

It writes only controller registers. Nothing is ever written to a chip register. CHG_INT 0xB0/0xB1 (read-to-clear) are
never read. Host test: `shim/hsi2c_host_test.c`.

## Measurement
*Observed on hardware* (shim `BATT_READ=1`, `logs/cycle-20261119T175052Z.log`). USB was plugged in for the whole window;
the user unplugged it only later, in iOS. 10 rounds 2 s apart, all stable:

| Item | Raw | Decoded |
|---|---|---|
| PMIC 0x66 reg 0x00 | 0x3B | MAX77759 ID |
| FG 0x36 DevName (0x21) | 0x6200 | M5 gauge |
| TaskPeriod (0x3C) | 0x2D00 | capacity LSB ×2 (read from source, see below) |
| Status (0x00) | 0x2000 | Bst (bit 3) = 0 → battery present |
| RepSOC (0x06) | 0x63xx | 99 % |
| RepCap (0x05) | 0x0824 | 2084 raw → 4168 mAh with ×2 |
| FullCapRep (0x35) | 0x0837 | 2103 raw → 4206 mAh with ×2 |
| VCell (0x09) | ~0xD7xx | 4302–4304 mV |
| Current / AvgCurrent (0x0A/0x0B) | 0xFFF1–0xFFFE | −0 to −5 mA at 312.5 µA/LSB |
| Temp (0x08) | 0x1AA8 | 26.6 °C |
| TTE / TTF (0x11/0x20) | 0xFFFF | unknown (gauge reports no estimate) |
| Charger 0xB4 CHG_INT_OK | 0xCD | CHGIN_OK (bit 6) = 1, WCIN_OK (bit 5) = 0 |
| 0xB6 DTLS01 | 0xB4 | CHG_DTLS = 4 → done |
| 0xB7 DTLS02 | 0x20 | CHGIN_STS (bit 5) = 1 |

So the state is: USB power present, charging done, battery at 99 %, current near zero. This is consistent with a full
battery on a charger.

## Open (guess until measured)
- **Units.** The capacity ×2 and the 312.5 µA current LSB depend on the sense resistor. With them, 4206 mAh full is
  plausible for the 5000 mAh-class battery, but it is not proven. A discharge run under load (current clearly negative)
  and a charging run from < 90 % are needed to check the sign and scale of the current.
- **Unplugged state.** Not measured yet. Expected: CHGIN_OK = 0, CHG_DTLS = 8 (off), negative current.
- **iOS.** The battery icon in iOS still comes from the static fallback (`SWEET BATTERY: static fallback, 100% 4200mV
  external=1 charging=0`), so it does not change on unplug (observed by the user).

## iOS driver (patch 0183)
- **Code.** `bsd/dev/sweet_max77759.c` does the reads. `bsd/dev/sweet_hsi2c.h` is a verbatim copy of `shim/hsi2c.h`; the
  gate checks that they are identical. `bsd/dev/sweet_max77759.h` decodes the values and is host-tested in
  `shim/max77759_host_test.c` with the values above - on the original, unpublished branch `wip/cheetah-usb-wdt`; that test and
  the identity check were not carried onto main yet (publication review 2026-11-29, bt-power-input S1).
- **iOS side.** SweetBattery polls every 5 s when the ADT has `/sweet-battery` (board.json `battery`, cheetah only).
- **Writes.** Same as the probe: only allowlisted HSI2C controller registers, never a chip register.
- **Failures.** 8 failed samples in a row fall back to the static source.
- **Shown percentage.** While the charger reports done (CHG_DTLS 4) the driver shows 100 %, as Android does. Otherwise it
  shows RepSOC.

*Observed on hardware* (2026-11-19, kernel sha256 10d3346c…, `logs/cycle-20261119T190109Z.log`):
- **Log.** `SWEET BATTERY: MAX77759 PMIC id 0x3b, fuel gauge DevName 0x6200 …`, then `100% 4280mV 0mA 25.82C full 4206mAh
  external=1 charging=0 full=1 chg_dtls=4`.
- **Unplug / replug (user).** Unplugging USB in iOS: the battery icon shows 95 % with no charging bolt. Plugging it back
  in brings the bolt back. The USB log ends at unplug, so the transition lines were not captured.
- **Not yet checked:** the charging state (CHG_DTLS 0–3) and the sign and scale of the current under real charge or
  discharge. This needs a run with the battery below the recharge threshold.
