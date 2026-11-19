# Pixel 7 Pro (cheetah) Synaptics TouchComm touch: research notes

Date: 2026-11-18. Every statement below was **read from source** through public Gitiles pages, unless it is marked
**unverified** or **guess**. Nothing here was **observed on hardware**.

## Sources and how they were read

Line numbers are **not available**. The WebFetch tool turns Gitiles HTML into text without line numbers, so citations
give the file and the function or enum name instead. Before code relies on a fact, re-read it with
`git clone` + `grep -n`.

- **[DRV]** Synaptics TCM2 driver used by pantah (Pixel 7 / 7 Pro):
  `https://android.googlesource.com/kernel/google-modules/touch/synaptics_touch/+/b0daec73af9d8c9acbc7ad51833f1cebf8e9b4aa/`
  This commit was the HEAD of branch `android-gs-pantah-5.10-android14` on 2026-11-18. The driver files are at the repo
  root (`syna_tcm2.c`, `syna_tcm2.h`, `syna_tcm2_platform.h`, `syna_tcm2_platform_spi.c`). The TouchComm core is in `tcm/`.
  - `[DRV]tcm/synaptics_touchcom_core_dev.h`, `[DRV]tcm/synaptics_touchcom_core_v1.c`, `[DRV]tcm/synaptics_touchcom_core_v2.c`,
    `[DRV]tcm/synaptics_touchcom_func_base.c`, `[DRV]tcm/synaptics_touchcom_func_touch.c`, `[DRV]tcm/synaptics_touchcom_func_touch.h`
- **[TBN]** Touch bus negotiator:
  `https://android.googlesource.com/kernel/google-modules/touch/common/+/cb1ce1fb12115861672af8282416ed591b14b038/`
  (`touch_bus_negotiator.c`, `touch_bus_negotiator.h`). This commit was the HEAD of `android-gs-pantah-5.10-android14`.
- **[DTCH]** `https://android.googlesource.com/kernel/devices/google/pantah/+/refs/heads/android-gs-pantah-6.1-android16/dts/gs201-cheetah-touch.dtsi`
- **[DCOM]** `https://android.googlesource.com/kernel/devices/google/gs201/+/refs/heads/android-gs-pantah-6.1-android16/dts/gs201-common-touch.dtsi`
- **[DPMIC]** `https://android.googlesource.com/kernel/devices/google/gs201/+/refs/heads/android-gs-pantah-6.1-android16/dts/gs201-pmic.dtsi`
- **[DEFC]** `https://android.googlesource.com/kernel/devices/google/pantah/+/refs/heads/android-gs-pantah-6.1-android16/pantah_defconfig`

The DT files were read at branch heads, not at pinned commits (**unverified** whether the 6.1 DT matches the 5.10 driver
branch exactly). The DT properties match the ones the caller extracted from the device's own DT.

---

## 1. TouchComm wire protocol (SPI)

### 1.1 SPI transport ([DRV]syna_tcm2_platform_spi.c)
- The bus must be full duplex. Probe rejects `SPI_MASTER_HALF_DUPLEX` hosts. It sets `bits_per_word = 8`, `spi->rt = true`, and the mode
  from `synaptics,spi-mode` (0 → SPI_MODE_0), then calls `spi_setup()`.
- **Read:** one `spi_transfer` of N bytes. The TX buffer is filled with **0xFF** (`syna_pal_mem_set(buf, 0xff, rd_len)`) and RX goes
  into the caller's buffer. There are no dummy or preamble bytes.
  When `spi-byte-delay-us` is non-zero, each byte is a separate transfer. It is 0 on cheetah per [DTCH], so this does not apply.
- **Write:** one `spi_transfer`, TX only (no rx_buf). There is no read-back during a write.
- Every transfer is serialised by `io_mutex`. Chip select is one transaction per `syna_tcm_read`/`syna_tcm_write` call.
  - **Inference:** the header read and the continued read are separate CS frames.
- Chunk limits: `RD_CHUNK_SIZE (512)` and `WR_CHUNK_SIZE (512)` in [DRV]syna_tcm2_platform.h, wired as `.rd_chunk_size` and
  `.wr_chunk_size` in `syna_spi_hw_if`. That these become `max_rd_size`/`max_wr_size` at runtime is **unverified**: the
  assignment was not seen.
- SPI clock: 10 MHz from the `spi-max-frequency` DT property [DTCH]. The driver itself never sets `max_speed_hz`.
- [DTCH] also sets `controller-data { samsung,spi-feedback-delay = <0>; samsung,spi-chip-select-mode = <0>; cs-clock-delay = <2>; }`.
  [DTCH] `&spi_0 { cs-gpios = <&gpp20 3 GPIO_ACTIVE_LOW>; num-cs = <1>; }` means CS is a GPIO (gpp20-3), not the controller's native CS.

### 1.2 Two protocol generations; the driver probes for both
[DRV]tcm/synaptics_touchcom_func_base.c `syna_tcm_detect_device()`:
1. It writes one byte, `0x07`, which is `CMD_TCM2_ACK`.
2. It reads 4 bytes.
3. `syna_tcm_detect_protocol()` tries **v2** first (`syna_tcm_v2_detect`) and falls back to **v1** (`syna_tcm_v1_detect`).

**Unverified:** which generation the cheetah IC speaks. Nothing in the source states it. Implement detection the same way
the driver does, or measure it.

### 1.3 TouchComm v1 ([DRV]tcm/synaptics_touchcom_core_v1.c)
Constants:
- `#define TCM_V1_MESSAGE_MARKER 0xa5`
- `#define TCM_V1_MESSAGE_PADDING 0x5a`
- `MESSAGE_HEADER_SIZE (4)` ([DRV]tcm/synaptics_touchcom_core_dev.h)

**Host → device (command)**, built in `syna_tcm_v1_write`:
`[cmd][len_lo][len_hi][payload...]`
- The size is `payload_len + 3`. If CRC is in use, a 2-byte CRC16 is appended, low byte first.
- There is **no** 0xA5 marker on host writes.
- Long payloads are split by `syna_tcm_v1_write_message`:
  - Chunk space is `max_wr_size - 1`.
  - Later chunks are `[CMD_CONTINUE_WRITE=0x01][payload...]` with no length field.
  - There is a 500–1000 µs delay between chunks (`WR_DELAY_US_MIN/MAX`).

**Device → host (response or report)**:
`[0xA5][code][len_lo][len_hi]` (4-byte header), then the payload, then a `0x5A` end/padding byte, then an optional CRC16.

Read procedure (`syna_tcm_v1_read_message`):
- It reads 4 bytes first. `syna_tcm_v1_read` retries up to 10 times until `buf[0] == 0xa5`.
- With "predictive reading" (when no command is outstanding), the first transfer is `4 + predict_length` bytes.
- If the payload is not complete, `syna_tcm_v1_continued_read` runs:
  - The total is `4 + payload_length + 1` (the +1 is the padding/EOM byte). CRC adds 2 more.
  - Each chunk is a new read of `xfer_len + 2` bytes. The device re-sends `[0xA5][STATUS_CONTINUED_READ=0x03]` and then data,
    so the host skips 2 bytes.
  - The chunk space is `max_rd_size - 2`.
  - When only 1 byte remains, the driver synthesises 0x5A without reading.
- The trailing 0x5A is **not** verified on reads.
- If header code ≥ `REPORT_IDENTIFY (0x10)`, the message is a report. Otherwise it is a response.
- `STATUS_IDLE (0x00)` is dropped.
- At detect, CRC is assumed on and is switched off if the CRC bytes read back as `0x5a5a`.

### 1.4 TouchComm v2 ([DRV]tcm/synaptics_touchcom_core_v2.c)
Header (4 bytes, `struct tcm_v2_message_header`):

| Byte | Field |
|---|---|
| 0 | `code` |
| 1 | `len_lo` |
| 2 | `len_hi` |
| 3 | `byte3`: bit 7 = host/primary flag (`HOST_PRIMARY (0)`), bit 6 = sequence toggle, bits 5..0 = CRC-6 over the preceding 26 bits |

- There is **no marker byte** in v2.
- If the payload is non-empty, it is followed by a CRC-16 (seed 0xFFFF, appended high byte first).
- Command packets have the same layout as the header, followed by the payload and CRC-16.
- Read procedure:
  - The host sends `CMD_TCM2_GET_REPORT (0x0a)` to fetch a report.
  - It reads the 4-byte header.
  - For the payload, it sends `CMD_TCM2_ACK (0x07)` before each chunk.
  - On `STATUS_PACKET_CORRUPTED (0xfe)` it sends `CMD_TCM2_RETRY (0x08)`, up to `COMMAND_RETRY_TIMES (5)`.
- The max read size is negotiated with `CMD_TCM2_SET_MAX_READ_LENGTH (0x09)` and a 2-byte LE payload.
- Detection: the CRC-6 over the 4-byte header must check to zero.
- **Unverified:** the CRC-6 and CRC-16 polynomials. They live in a helper that was not read.

### 1.5 Command codes
`enum tcm_command` in [DRV]tcm/synaptics_touchcom_core_dev.h:

| Command | Code |
|---|---|
| `CMD_NONE` | 0x00 |
| `CMD_CONTINUE_WRITE` | 0x01 |
| `CMD_IDENTIFY` | 0x02 |
| `CMD_RESET` | 0x04 |
| `CMD_ENABLE_REPORT` | 0x05 |
| `CMD_DISABLE_REPORT` | 0x06 |
| `CMD_TCM2_ACK` | 0x07 |
| `CMD_TCM2_RETRY` | 0x08 |
| `CMD_TCM2_SET_MAX_READ_LENGTH` | 0x09 |
| `CMD_TCM2_GET_REPORT` | 0x0a |
| `CMD_GET_BOOT_INFO` | 0x10 |
| `CMD_ERASE_FLASH` | 0x11 |
| `CMD_WRITE_FLASH` | 0x12 |
| `CMD_READ_FLASH` | 0x13 |
| `CMD_RUN_APPLICATION_FIRMWARE` | 0x14 |
| `CMD_SPI_MASTER_WRITE_THEN_READ` | 0x15 |
| `CMD_REBOOT_TO_ROM_BOOTLOADER` | 0x16 |
| `CMD_RUN_BOOTLOADER_FIRMWARE` | 0x1f |
| `CMD_GET_APPLICATION_INFO` | 0x20 |
| `CMD_GET_STATIC_CONFIG` | 0x21 |
| `CMD_SET_STATIC_CONFIG` | 0x22 |
| `CMD_GET_DYNAMIC_CONFIG` | 0x23 |
| `CMD_SET_DYNAMIC_CONFIG` | 0x24 |
| `CMD_GET_TOUCH_REPORT_CONFIG` | 0x25 |
| `CMD_SET_TOUCH_REPORT_CONFIG` | 0x26 |
| `CMD_REZERO` | 0x27 |
| `CMD_COMMIT_CONFIG` | 0x28 |
| `CMD_DESCRIBE_DYNAMIC_CONFIG` | 0x29 |
| `CMD_PRODUCTION_TEST` | 0x2a |
| `CMD_SET_CONFIG_ID` | 0x2b |
| `CMD_ENTER_DEEP_SLEEP` | 0x2c |
| `CMD_EXIT_DEEP_SLEEP` | 0x2d |
| `CMD_GET_TOUCH_INFO` | 0x2e |
| `CMD_GET_DATA_LOCATION` | 0x2f |
| `CMD_DOWNLOAD_CONFIG` | 0x30 |
| `CMD_ENTER_PRODUCTION_TEST_MODE` | 0x31 |
| `CMD_GET_FEATURES` | 0x32 |
| `CMD_GET_ROMBOOT_INFO` | 0x40 |
| `CMD_WRITE_PROGRAM_RAM` | 0x41 |
| `CMD_ROMBOOT_RUN_BOOTLOADER_FIRMWARE` | 0x42 |
| `CMD_SPI_MASTER_WRITE_THEN_READ_EXTENDED` | 0x43 |
| `CMD_ENTER_IO_BRIDGE_MODE` | 0x44 |
| `CMD_ROMBOOT_DOWNLOAD` | 0x45 |

Payload layouts, from [DRV]tcm/synaptics_touchcom_func_base.c:
- `ENABLE_REPORT` / `DISABLE_REPORT`: 1 byte, the report code.
- `SET_DYNAMIC_CONFIG`: 3 bytes `[id][value_lo][value_hi]`.
- `GET_DYNAMIC_CONFIG`: 1 byte `[id]`. The response is at least 2 bytes, LE16.

### 1.6 Status codes
`enum tcm_status_code` in [DRV]tcm/synaptics_touchcom_core_dev.h:

| Status | Code |
|---|---|
| `IDLE` | 0x00 |
| `OK` | 0x01 |
| `CONTINUED_READ` | 0x03 |
| `NO_REPORT_AVAILABLE` | 0x04 |
| `ACK` | 0x07 |
| `RETRY_REQUESTED` | 0x08 |
| `CMD_FAILED` | 0x09 |
| `RECEIVE_BUFFER_OVERFLOW` | 0x0c |
| `PREVIOUS_COMMAND_PENDING` | 0x0d |
| `NOT_IMPLEMENTED` | 0x0e |
| `ERROR` | 0x0f |
| `PACKET_CORRUPTED` | 0xfe |
| `INVALID` | 0xff |

### 1.7 Report codes
- `enum tcm_report_type` in [DRV]tcm/synaptics_touchcom_core_dev.h: `REPORT_IDENTIFY 0x10`, `REPORT_TOUCH 0x11`, `REPORT_DELTA 0x12`,
  `REPORT_RAW 0x13`, `REPORT_BASELINE 0x14`.
- Google custom codes, `enum custom_report_type` in [DRV]syna_tcm2.h: `REPORT_FW_STATUS 0xc2`, `REPORT_HEAT_MAP 0xc3`.

### 1.8 Timing constants
From [DRV]tcm/synaptics_touchcom_core_dev.h:

| Constant | Value |
|---|---|
| `CMD_RESPONSE_TIMEOUT_MS` | 3000 |
| `CMD_RESPONSE_POLLING_DELAY_MS` | 10 |
| `RD_RETRY_US` | 5000–10000 |
| `WR_DELAY_US` | 500–1000 |
| `TAT_DELAY_US` | 100–200 |
| `FW_MODE_SWITCH_DELAY_MS` | 200 |
| `RESET_DELAY_MS` | 200 |

### 1.9 IRQ / ATTN semantics
- [DTCH]: `synaptics,irq-gpio = <&gpa7 0 0x2008>; /* IRQF_ONESHOT | IRQF_TRIGGER_LOW */` and `synaptics,irq-on-state = <0>`.
  ATTN is active **low** and level-triggered.
- The flags come from `of_get_named_gpio_flags` into `attn->irq_flags` ([DRV]syna_tcm2_platform_spi.c). They are passed
  unchanged to `devm_request_threaded_irq` in `syna_dev_request_irq` ([DRV]syna_tcm2.c).
- Interrupt thread ([DRV]syna_tcm2.c):
  - If `gpio_get_value(irq_gpio) != irq_on_state` it exits, treating the interrupt as spurious.
  - Otherwise it reads **one** message (`syna_tcm_get_event_data`). It does not loop while ATTN stays low. Because the IRQ
    is level-triggered, it re-fires if ATTN is still asserted.
- Command responses: in polling mode the IRQ is disabled and `read_message` is polled every `polling_ms` until the command
  completes or 3000 ms pass. In ATTN mode the code waits on a completion that the IRQ path signals.

---

## 2. Identify report and probe sequence

### 2.1 Identify report
The `REPORT_IDENTIFY 0x10` payload is `struct tcm_identification_info` ([DRV]tcm/synaptics_touchcom_core_dev.h):

| Field | Size |
|---|---|
| `version` | u8 |
| `mode` | u8 |
| `part_number` | [16] |
| `build_id` | [4], LE32 |
| `max_write_size` | [2], LE16 |
| v2 extension: `max_read_size` | [2] |
| v2 extension: `reserved` | [6] |

The first version is 24 bytes and the v2 extension makes it 32 bytes. That the payload length on the wire is 24 or 32 is
an inference: **unverified** on device.

`enum tcm_firmware_mode`:

| Mode | Code |
|---|---|
| `UNKNOWN` | 0x00 |
| `APPLICATION_FIRMWARE` | 0x01 |
| `HOSTDOWNLOAD_FIRMWARE` | 0x02 |
| `ROMBOOTLOADER` | 0x04 |
| `BOOTLOADER` | 0x0b |
| `TDDI_BOOTLOADER` | 0x0c |
| `TDDI_HDL_BOOTLOADER` | 0x0d |
| `PRODUCTIONTEST_FIRMWARE` | 0x0e |
| `MULTICHIP_TDDI_BOOTLOADER` | 0xab |

`IS_APP_FW_MODE(mode)` is `(mode == MODE_APPLICATION_FIRMWARE)`.

### 2.2 How the identify report is handled
In v1, `syna_tcm_v1_dispatch_report` checks `report_code == REPORT_IDENTIFY`. It parses id info: `build_id` LE32, and
`max_write_size` LE16 capped at `WR_CHUNK_SIZE`.
- If a reset or mode-switch command is pending, the identify report completes it.
- Otherwise it is treated as an **unexpected reset** and the reset callback runs.
  - `syna_dev_reset_detected_cb` in [DRV]syna_tcm2.c queues a helper that re-applies the feature settings.

### 2.3 Application info
The `GET_APPLICATION_INFO (0x20)` response is `struct tcm_application_info`. Each field is LE16 unless noted:

| Field | Size |
|---|---|
| `version` | [2] |
| `status` | [2] |
| `static_config_size` | [2] |
| `dynamic_config_size` | [2] |
| `app_config_start_write_block` | [2] |
| `app_config_size` | [2] |
| `max_touch_report_config_size` | [2] |
| `max_touch_report_payload_size` | [2] |
| `customer_config_id` | [16] |
| `max_x` | [2] |
| `max_y` | [2] |
| `max_objects` | [2] |
| `num_of_buttons` | [2] |
| `num_of_image_rows` | [2] |
| `num_of_image_cols` | [2] |
| `has_hybrid_data` | [2] |
| `num_of_force_elecs` | [2] |

`enum tcm_app_status`: `OK 0x00`, `BOOTING 0x01`, `UPDATING 0x02`, `BAD_APP_CONFIG 0xff`.

`syna_tcm_get_app_info` ([DRV]tcm/synaptics_touchcom_func_base.c) fails with -ENODEV unless the device is in app-firmware mode and the status
is `APP_STATUS_OK`.

### 2.4 Probe / connect order
Source: [DRV]syna_tcm2.c, `syna_dev_probe` and `syna_dev_connect`.

**Unverified (decoding):** the HTML view of this file was truncated. This sequence comes from the tool decoding the
Gitiles `?format=TEXT` base64 near the end of the file, which the tool itself rated "high confidence, not guaranteed".
Re-check it with a real clone.

Build options in [DRV]syna_tcm2.h:
- Active: `TCM_CONNECT_IN_PROBE`, `RESET_ON_RESUME`, `ENABLE_CUSTOM_TOUCH_ENTITY`, `ENABLE_HELPER`, `TYPE_B_PROTOCOL`.
- Commented out: `USE_CUSTOM_TOUCH_REPORT_CONFIG`, `ENABLE_WAKEUP_GESTURE`, `FORCE_CONNECTION`.

Probe:
1. `devm_pinctrl_get` + `syna_pinctrl_configure(tcm, true)` selects pinctrl state `ts_active`. That state includes the
   `ap2aoc` and `aoc2ap_irq` pins ([DCOM]).
2. `syna_tcm_allocate_device` (polling mode), followed by mutexes and workqueues.
3. `register_tbn()` (CONFIG_TOUCHSCREEN_TBN=m in [DEFC]).
4. `dev_connect` = `syna_dev_connect`:
   1. `ops_power_on(true)`
   2. `ops_hw_reset`
   3. `syna_tcm_detect_device`
   4. If the mode is app firmware, `syna_dev_set_up_app_fw`, then `syna_dev_set_up_input_device`. Any other mode is logged
      and probe continues; the startup reflash then handles it.
5. `syna_dev_request_irq`.
6. `syna_dev_restore_feature_setting`.
7. Startup reflash work (`request_firmware("synaptics.img")` → `syna_tcm_do_fw_update` → `syna_dev_set_up_app_fw`).

`syna_dev_set_up_app_fw` (read directly from the HTML view, not the decoded text):
1. `syna_tcm_get_app_info`
2. `syna_tcm_set_touch_report_config`, only `#ifdef USE_CUSTOM_TOUCH_REPORT_CONFIG`, which is **off**.
3. `syna_tcm_preserve_touch_report_config`, which sends `GET_TOUCH_REPORT_CONFIG 0x25` and keeps the result.
4. Register the custom-entity callback.

The driver does **not** call `ENABLE_REPORT` for `REPORT_TOUCH` anywhere in the visible code. The only ENABLE_REPORT is for
`REPORT_HEAT_MAP (0xc3)`, in `syna_dev_set_heatmap_mode`. **Inference:** touch reports (0x11) are enabled by default in
the application firmware.

`syna_dev_restore_feature_setting` ([DRV]syna_tcm2.c):
1. Enable heatmap report 0xc3.
2. `SET_DYNAMIC_CONFIG` with:
   - `DC_ENABLE_PALM_REJECTION 0xF3`
   - `DC_ENABLE_GRIP_SUPPRESSION 0x0b`
   - `DC_COMPRESSION_THRESHOLD 0xF1` (DT 15)
   - `DC_GRIP_DELTA_THRESHOLD 0xF6` (DT 50)
   - `DC_GRIP_BORDER_THRESHOLD 0xF7` (DT 50)
   - `DC_REPORT_RATE_SWITCH 0xE6` (only with `synaptics,dynamic-report-rate`)

  None of these is needed for basic touch (**guess**). The DC_* IDs are from `enum dynamic_tcm_config_id` in [DRV]tcm/synaptics_touchcom_core_dev.h.

**Guess — minimal bring-up for XNU:**
1. Power on.
2. Reset low 20 ms, then high, then wait 200 ms.
3. Write 0x07 and read 4 bytes, then decide v1 or v2.
4. Read or poll IDENTIFY and check that the mode is 0x01.
5. GET_APPLICATION_INFO (max_x, max_y, max_objects).
6. GET_TOUCH_REPORT_CONFIG.
7. Unmask the level-low ATTN IRQ and parse 0x11 reports.

If the mode is not 0x01, the firmware needs `RUN_APPLICATION_FIRMWARE 0x14` or a reflash. Do **not** reflash.

---

## 3. Touch report format (REPORT_TOUCH 0x11)

- The format is **not fixed**. The driver fetches it from the device with `CMD_GET_TOUCH_REPORT_CONFIG (0x25)`
  (`syna_tcm_preserve_touch_report_config`, [DRV]tcm/synaptics_touchcom_func_touch.c) and stores it in `tcm_dev->touch_config`.
- There is no built-in default config, because `USE_CUSTOM_TOUCH_REPORT_CONFIG` is off.
- The *optional* custom config in [DRV]syna_tcm2.c, used only when that define is set, is:

  ```
  NUM_OF_ACTIVE_OBJECTS, 8
  FOREACH_ACTIVE_OBJECT
    OBJECT_N_INDEX, 8
    OBJECT_N_CLASSIFICATION, 8
    OBJECT_N_X_POSITION, 16
    OBJECT_N_Y_POSITION, 16
  FOREACH_END
  END
  ```

  It is an example of the format only; it is not what the cheetah firmware is known to use (**unverified**).

### 3.1 Config format
The config is a byte stream (`syna_tcm_parse_touch_report`):
- Each entity is `[code][bit_width]`.
- Control codes (`END`, `FOREACH_*`, `PAD_TO_NEXT_BYTE`) have no width byte.

### 3.2 Parsing
- A running **bit** offset walks the report payload.
- Fields are extracted **LSB-first, little-endian bit packing**, 1–32 bits each (`syna_tcm_get_touch_data`).
- Reading past the end of the report yields 0.
- `PAD_TO_NEXT_BYTE` rounds the offset up to a multiple of 8.
- `END` stops parsing.
- `FOREACH_ACTIVE_OBJECT` loops `NUM_OF_ACTIVE_OBJECTS` times if that field was seen. Otherwise it loops until the report
  bits run out.
- `FOREACH_OBJECT` loops up to `max_objects`.
- `OBJECT_N_INDEX` selects the object slot, and the following fields go into `object_data[index]`: classification →
  `.status`, X → `.x_pos`, Y → `.y_pos`.

### 3.3 Entity codes
`enum touch_report_code` in [DRV]tcm/synaptics_touchcom_func_touch.h:

| Entity | Code |
|---|---|
| `END` | 0x00 |
| `FOREACH_ACTIVE_OBJECT` | 0x01 |
| `FOREACH_OBJECT` | 0x02 |
| `FOREACH_END` | 0x03 |
| `PAD_TO_NEXT_BYTE` | 0x04 |
| `TIMESTAMP` | 0x05 |
| `OBJECT_N_INDEX` | 0x06 |
| `OBJECT_N_CLASSIFICATION` | 0x07 |
| `OBJECT_N_X_POSITION` | 0x08 |
| `OBJECT_N_Y_POSITION` | 0x09 |
| `OBJECT_N_Z` | 0x0a |
| `OBJECT_N_X_WIDTH` | 0x0b |
| `OBJECT_N_Y_WIDTH` | 0x0c |
| `OBJECT_N_TX_POSITION_TIXELS` | 0x0d |
| `OBJECT_N_RX_POSITION_TIXELS` | 0x0e |
| `0D_BUTTONS_STATE` | 0x0f |
| `GESTURE_ID` | 0x10 |
| `FRAME_RATE` | 0x11 |
| `POWER_IM` | 0x12 |
| `CID_IM` | 0x13 |
| `RAIL_IM` | 0x14 |
| `CID_VARIANCE_IM` | 0x15 |
| `NSM_FREQUENCY_INDEX` | 0x16 |
| `NSM_STATE` | 0x17 |
| `NUM_OF_ACTIVE_OBJECTS` | 0x18 |
| `CPU_CYCLES_USED_SINCE_LAST_FRAME` | 0x19 |
| `FACE_DETECT` | 0x1a |
| `GESTURE_DATA` | 0x1b |
| `FORCE_MEASUREMENT` | 0x1c |
| `FINGERPRINT_AREA_MEET` | 0x1d |
| `SENSING_MODE` | 0x1e |
| `KNOB_DATA` | 0x24 |

- Google custom entities ([DRV]syna_tcm2.h, `ENABLE_CUSTOM_TOUCH_ENTITY` on): `TOUCH_ENTITY_CUSTOM_ANGLE 0xD1`, `MAJOR 0xD2`, `MINOR 0xD3`.
  These are parsed by `syna_dev_parse_custom_touch_data_cb` ([DRV]syna_tcm2.c).
- Unknown codes go to the custom callback. If the callback fails, the core skips `config_data[idx]` bits, so the next
  config byte is treated as the width.
  - **Inference:** a parser can skip any unknown `[code][width]` entity.

### 3.4 Classification
`enum object_classification` in [DRV]tcm/synaptics_touchcom_func_touch.h:

| Class | Value |
|---|---|
| `LIFT` | 0 |
| `FINGER` | 1 |
| `GLOVED_OBJECT` | 2 |
| `STYLUS` | 3 |
| `ERASER` | 4 |
| `SMALL_OBJECT` | 5 |
| `PALM` | 6 |
| `EDGE_TOUCHED` | 8 |
| `HOVER_OBJECT` | 9 |

[DRV]syna_tcm2.c reports `FINGER`, `GLOVED_OBJECT` and `PALM` as contact, and `LIFT` as release.

The X/Y range comes from `tcm_dev->max_x/max_y`. **Inference:** these are filled from app info `max_x/max_y`; the
assignment was not seen.

---

## 4. ap2aoc / aoc2ap and touch_offload

[DCOM] header comment:
- "AP2AOC: XHSI1_GPIO2 - GPH1[0] -> XAOC_GPIO13 - gpio_in[87]"
- "AOC2AP: XAOC_GPIO8 - gpio_in[74] -> XEINT_19 - GPA8[7]"
- The TBN node `compatible = "touch_bus_negotiator"` has `tbn,ap2aoc_gpio = <&gph1 0 ...>`, `tbn,aoc2ap_gpio = <&gpa8 7 ...>`,
  and the comment **"/* Low: AP, High: AOC */"** and "The following GPIO flags are not used by the driver."

[TBN]touch_bus_negotiator.h:
- `TBN_BUS_OWNER_AP = 0`, `TBN_BUS_OWNER_AOC = 1`
- `TBN_REQUEST_BUS_TIMEOUT_MS 500`, `TBN_RELEASE_BUS_TIMEOUT_MS 500`
- `TBN_MODE_DISABLED 0`, `GPIO 1`, `AOC_CHANNEL 2`, `MOCK 3`

[TBN]touch_bus_negotiator.c:
- `tbn,mode` defaults to GPIO. The cheetah DT sets no `tbn,mode` ([DCOM]).
- `ap2aoc` is requested `GPIOF_OUT_INIT_LOW`, so the **AP owns the bus at probe**.
- Request:
  1. Arm the aoc2ap IRQ on the **falling** edge.
  2. `gpio_direction_output(ap2aoc, 0)`.
  3. Wait up to 500 ms for aoc2ap to read 0.
- Release:
  1. Arm the aoc2ap IRQ on the **rising** edge.
  2. Drive ap2aoc to 1.
  3. Wait for aoc2ap to read 1.
- On timeout, the call still returns 0 if aoc2ap already equals the expected owner.
- `syna_dev_resume` → `tbn_request_bus`, `syna_dev_suspend` → `tbn_release_bus` ([DRV]syna_tcm2.c). The driver ignores
  IRQs while the bus is with the AOC: "IRQs received while the bus is transferred to AOC should be ignored."

The `aoc2ap-irq` pin (gpa8-7) has a pull-down ([DCOM]). The `ap2aoc-spi-sel` pin (gph1-0) has pull none and `pin-con-pdn PREV`.

**Answer:** drive gph1-0 **low** (GPIO output 0) before touching the IC. aoc2ap (gpa8-7) low confirms AP ownership.

- **Unverified:** whether ap2aoc is only a request line to the AOC firmware or also drives a hardware SPI mux.
  - The pin name "spi-sel" hints at a mux.
  - The comment shows the line going only to an AOC GPIO input.
- **Guess:** if the AOC is not running under XNU, holding ap2aoc low is enough. Re-check this on hardware by reading
  gpa8-7. Reading it is read-only.
- `synaptics,touch_offload_id 'c100'` ([DTCH]) only tags heatmap/coord frames for the userspace `touch_offload` path
  (CONFIG_TOUCHSCREEN_OFFLOAD, [DEFC]). It is not needed for basic touch (**read from source**: it is used only under
  `CONFIG_TOUCHSCREEN_OFFLOAD`, [DRV]syna_tcm2_platform_spi.c and syna_tcm2.c).

---

## 5. Power

- [DRV]syna_tcm2_platform_spi.c power-on:
  1. `regulator_enable(vdd)`
  2. `regulator_enable(avdd)`
  3. `sleep(power_on_delay_ms)`, which is 200 ms from `synaptics,power-delay-ms` and runs after avdd
- Power-off disables both regulators with no delay. There is no `regulator_set_voltage`.
- Regulator names come from `synaptics,vdd-name`/`avdd-name` ("vdd"/"avdd", [DTCH]). They resolve to
  `vdd-supply = <&m_ldo25_reg>` (VIO 1.8 V) and `avdd-supply = <&m_ldo26_reg>` (AVDD 3.3 V) ([DCOM]).
- Hardware reset (`syna_spi_hw_reset`):
  1. Drive reset to `reset_on_state` (0).
  2. Wait `reset_active_ms` (20 ms).
  3. Release the reset line.
  4. Wait `reset_delay_ms` (200 ms).

  The reset GPIO is gpp23-2 and is requested as an output at the inactive (high) level.
- PMIC base DT ([DPMIC]):
  - LDO25M: `S2MPG12_LDO25`, 1.6–1.95 V, `regulator-always-on`, `regulator-initial-mode = SEC_OPMODE_ON`, schematic `L25M_TSP_DVDD`.
  - LDO26M: `S2MPG12_LDO26`, 2.5–3.3 V, always-on, initial mode ON, schematic `L26M_TS_AVDD`.
  - Cheetah ([DTCH]) pins them to 1.8 V / 3.3 V and **`/delete-property/ regulator-always-on`**.
- **Guess (no direct evidence found):** the bootloader leaves touch powered. Supporting points:
  - The SoC-level DT marks both LDOs always-on with initial mode ON.
  - The touch IC is expected to be powered while the bootloader shows its UI.
- No ABL source or measured PMIC state was found to confirm this. Measure it on hardware: read S2MPG12 LDO25/26 control
  registers read-only, or check whether ATTN (gpa7-0) is low or idle after the bootloader. A safe bring-up enables both
  LDOs itself in the vdd → avdd order, waits 200 ms, then resets.

---

## Open items (all unverified)
1. Whether the cheetah IC speaks v1 or v2: measure the 4 bytes read after writing 0x07.
2. The exact probe order: re-read `syna_dev_probe`/`syna_dev_connect` from a real clone.
3. The CRC-6 and CRC-16 polynomials for v2 (helper not read), and whether CRC is enabled on v1.
4. The cheetah firmware's actual touch report config: it comes from GET_TOUCH_REPORT_CONFIG at runtime.
5. Whether ap2aoc drives a hardware mux, and the AOC behaviour when its firmware is not loaded.
6. The power state left by the bootloader.

---

## Measured pin state as ABL leaves it (*observed on hardware* 2026-11-18, shim f2349fa `PIN_PROBE`, `logs/cycle-20261118T222012Z.log`)

Read-only CON (+0) / DAT (+4) of the first banks (0x20 apart) of the four pin controllers; no read faulted, nothing hung.

**Bank order (*guess*, two measurements support it):** banks sit in *numeric* order inside a controller, not in DT
order. Both measured keys fit: gpa8 at 0x180E0040 (gpa6, gpa7, gpa8, gpa11) and gpa10 at 0x180D00E0
(gpa0..gpa5, gpa9, gpa10). Under that assumption:

| Signal (DT) | bank PA | CON | DAT | reading |
|---|---|---|---|---|
| ts-irq gpa7-0 | 0x180E0020 | 0x00000010 (pin 0 input) | 0x7 | IRQ high = idle (active low) |
| ts-reset gpp23-2 | 0x10C40060 | 0x00000101 (pins 0, 2 output) | 0x0 | reset line driven **low**: chip held in reset (reset-on-state = 0) |
| SPI gpp20-0..3 | 0x10C40000 | 0x00000000 | 0x8 | all inputs: SPI pins not muxed (Linux sets function 3, CS function 1) |
| ap2aoc-spi-sel gph1-0 | 0x11840020 | 0x00110000 (pin 0 input) | 0x20 | reads low = AP side (*guess*: input, so nobody drives it) |

So ABL leaves the touch IC in reset and the SPI pins unconfigured. Bringing it up needs, in this order (all *writes*,
not done yet): verify the bank order once more (e.g. toggle-free check: read gpp23 CON after Linux-like config is
known), make sure LDO25M/LDO26M are on (PMIC state unknown), mux gpp20 to SPI, drive gph1-0 low, release reset
(gpp23-2 high, wait 200 ms), set up USI/SPI at 0x10D10000, then the 0x07 read to tell protocol v1 from v2 and IDENTIFY.
Bank 0x180D0020 bit 0 (gpa1-0 under the same assumption) toggles on its own; it is unrelated to the keys.

---

## ACPM IPC table and touch-IRQ pull, read-only (*observed on hardware* 2026-11-19, shim 6cff535+`ACPM_PROBE`, `logs/cycle-20261119T061342Z.log`)

`shim.c acpm_probe` (build flag `ACPM_PROBE=1`) only reads: APM SRAM 0x18500000 + initdata 0xA000 and the mailbox INTSR0,
addresses from the captured DT (`acpm_ipc` reg, l. 6180-6195), layout from google-modules/soc/gs `057ab18a`
`drivers/soc/google/acpm/fw_header/framework.h:36-82,125-134` and `acpm_ipc.h:105-117` (same offsets as gs101).

- init: `ipc_channels` (+0x08) = 0x9270, `ipc_ap_max` (+0x18) = 15. All 15 descriptors at 0x9270 + i*0x48 carry id = i,
  so the hand-derived stride 0x48 holds on gs201 too.
- PMIC channel id 2 (desc 0x9300): type 1 (queue), `q_len` 5, `q_elem_size` 0x10; AP->APM queue rear/front words at
  0x3A368/0x3A36C, buffer 0x3A370; APM->AP rear/front 0x3A308/0x3A30C, buffer 0x3A310; `ap_poll` 1. Both queues empty
  (rear = front = 3). Mailbox INTSR0 = 0. **Identical in shape to bluejay run acpm3** (gs101 `layout_verified`/
  `elem_unit_verified` were set on exactly these observations).
- Touch IRQ bank gpa7 (0x180E0020): CON 0x10, DAT 0x7, **PUD 0x1300** -> pin 0 has no internal pull, yet reads high while
  the IC is held in reset: an external pull-up is powered (*guess*: to VIO = LDO25M). gpp23 (0x10C40060) PUD 0x1010
  (pin 2 = reset: none), gph1 (0x11840020) PUD 0x01001111. PUD at +8 = exynos850 bank layout (*guess* on gs201).

S2MPG12 touch rails, *read from source* (google-modules/soc/gs `057ab18a`, `drivers/regulator/s2mpg12-regulator.c:282-285`,
`include/linux/mfd/samsung/s2mpg12-register.h:112-113,552-578`, `drivers/mfd/s2mpg12-core.c:30` I2C_ADDR_PMIC = 1, channel 0):

| Rail | reg | enable | vsel [5:0] | expected when on |
|---|---|---|---|---|
| LDO25M (VIO) | 0x44 | bit 7 | group 4: 700 mV + 25 mV * code | 0xAC (1.8 V, code 44) |
| LDO26M (AVDD) | 0x45 | **bits 7:6** (mode: 3 on, 2 PWREN_MIF, 1 standby, 0 off) | group 5: 1800 mV + 25 mV * code | 0xFC (3.3 V, code 60) |

LDO26M's two-bit enable differs from S2MPG10 (bit 7 only): the bluejay `rails` writer must NOT be reused on gs201 as is.
Reading the two registers needs one ACPM request per register (SRAM slot + queue front + mailbox doorbell: writes to the
IPC area, none to the PMIC); not done yet, needs the user's go-ahead.

## Touch rails read through ACPM (*observed on hardware* 2026-11-19, shim d5fdc78 `ACPM_PROBE=1 ACPM_RAILS_READ=1`, `logs/cycle-20261119T064903Z.log`)

One FUNC_READ request per register through `shim/acpm.c` (gs201 image cannot build an UPDATE); both returned RETURN 0, 8 IPC
writes each (4-word slot, front, doorbell, reply rear, INTCR0), queues empty before (3/3).

| Rail | raw | decoded |
|---|---|---|
| LDO25M (VIO) 0x44 | `0xAC` | enable bit 7 set, code 44 = **1800 mV, on** |
| LDO26M (AVDD) 0x45 | `0xBC` | mode bits 7:6 = **2 (ON in PWREN_MIF mode)**, code 60 = **3300 mV** |

So ABL leaves both touch supplies at the cheetah voltages. LDO26M is in mode 2, not Linux's initial mode 3 (ON); with the
SoC running PWREN_MIF is asserted, so the rail should be on (*guess*: not measured at the rail). Touch bring-up needs no PMIC
write; if the IC stays silent after reset, LDO26M mode 2 is the first suspect.

## Bank offsets confirmed from source (*read from source*, 2026-11-19)

google-modules/soc/gs `057ab18a` `drivers/pinctrl/gs/pinctrl-gs201.c`: FAR_ALIVE gpa6 0x0 / **gpa7 0x20** / gpa8 0x40 / gpa11 0x60
(l. 85-90); ALIVE gpa0..gpa5 0x0..0xa0, gpa9 0xc0, gpa10 0xe0 (l. 74-81); PERIC1 **gpp20 0x0** / gpp21 0x20 / gpp22 0x40 / **gpp23 0x60**
(l. 130-137); gph0 0x0 / **gph1 0x20** (l. 142-143). Register layout: bank_type_7 (gpa) CON/DAT/PUD/DRV at 0/4/8/0xC, bank_type_6
(gpp, gph) adds CONPDN 0x10 / PUDPDN 0x14 (l. 59-70). This replaces the "numeric order" guess above: the addresses used in the
pin survey and ACPM_PROBE were right.

Linux pin states for touch (captured DT): `spi0-bus` gpp20-0..2 function 3, pud 0 (l. 10085-10090); `ts_spi_cs_active` gpp20-3
function 1 (GPIO output, CS active low), pud 0 (l. 10325-10331); `ap2aoc-spi-sel` gph1-0 pud 0, no function (driven as GPIO,
l. 14355-14361); `ts-reset` gpp23-2 pud 0 (l. 10460).

## Steps 2+3: pins set, reset released, the IC answers (*observed on hardware* 2026-11-19, shim 52603ab `TOUCH_PINS=1`)

Run 1 (`logs/cycle-20261119T075048Z.log`, shim 77fac41): step 2 wrote and read back exactly: gpp20 CON 0x0 -> **0x1333**
(gpp20-0..2 SPI function 3, gpp20-3 GPIO output, DAT bit 3 high = CS inactive), gph1 CON 0x00110000 -> **0x00110001** with DAT bit 0
low (ap2aoc = AP). The reset release (gpp23 DAT bit 2 := 1) read back 0 *immediately* after the write and the probe stopped there.

Run 2 (`logs/cycle-20261119T081008Z.log`, shim 52603ab, same writes, then the reset level watched for 100 ms):
- gpp23 DAT bit 2 read **high from the first poll (< 1 ms)**: the immediate read-back in run 1 was just too early (DAT reads the
  pad; *guess*: a small RC on the line). End state gpp23 DAT 0x4.
- **ATTN (gpa7-0) went low 121 ms after the reset release and stayed low for the rest of the 10 s window** (980 samples after the
  edge, all low; one edge). That is the TouchComm behaviour after reset: the IC raises ATTN with its startup/identify report
  and holds it until the host reads it (TOUCH-RESEARCH protocol section). So power, pins and the IC work; nothing reads the
  report yet.

Next: step 4, the SPI controller (spi@10D10000, USI, clocks), then read the 4 bytes after writing 0x07 (v1 vs v2), IDENTIFY.

## Step 4: SPI works, the IC identifies itself (*observed on hardware* 2026-11-19, shim b06f935 `TOUCH_PINS=1 SPI_STATE=1 TOUCH_SPI=1`, `logs/cycle-20261119T084134Z.log`, no userdata re-flash)

Read-only state first (shim d32ded2 `SPI_STATE=1`, `logs/cycle-20261119T082953Z.log`): CMU_PERIC1 USI0 user mux +0x620 = 0x10 (source
CLKCMU_PERIC1_IP, rate unknown), PLL_CON1 +0x624 = 0, divider +0x1808 = 0, gates IPCLK/PCLK/RSTNSYNC = 0x00200000 (CG_VAL on), QCH
+0x3038 = 0x003F0002; USI mode 0x10C21000 = 0 (no mode); SPI regs all 0, USI_CON +0xC4 = 1 (USI reset held), USI_OPTION +0xC8 = 1,
+0xDC = 0x00400040 (64-byte FIFOs, matches samsung,spi-fifosize 0x40).

Step 4 (sources in the `touch_spi()` comment: cal-if/gs201 + Google `drivers/spi/spi-s3c64xx.c` at google-modules/soc/gs 057ab18a):
- Clock: mux bit 4 := 0 (OSCCLK_PERIC1 26 MHz), divider := 5 -> ipclk 4.33 MHz, SCK = ipclk / 4 = **1.08 MHz**. Read back mux 0,
  div 5.
- USI mode := 2 (SPI), USI_CON := 0; hwinit as Google's driver (CS_REG 1, MODE_CFG = TRAILCNT 0x1FF80000, CH_CFG 0, FB_CLK 0).
- **Self-loopback PASS**: TX `5A A5 3C C3` -> RX `5A A5 3C C3` (chip not selected).
- Read with CS (GPIO gpp20-3 low + CS_REG 0), TX 0xFF, no command: header **`A5 10 18 00`** = TouchComm **v1**, REPORT_IDENTIFY,
  length 24. Continued read (27 bytes): `A5 03` + payload + `5A`:
  `01 01 53 33 39 30 38 47 41 31 42 30 2D 31 35 2E 30 00 00 A3 3E 00 00 04` = version 1, **mode 1 (application firmware)**,
  part number **"S3908GA1B0-15.0"**, build_id 0x003EA300, max_write_size 1024 (struct tcm_identification_info, section 2.1;
  the 24-byte v1 length is now verified).
- ATTN (gpa7-0) low before the read, **high after it**: the IC handed over its report.

So the whole AP-side path works: rails (as ABL leaves them), pins, reset, USI0 clock from OSCCLK, SPI engine, TouchComm v1.
Open: commands (GET_TOUCH_REPORT_CONFIG 0x25, then touch reports 0x11 while the screen is touched), the TOP clock source at the
production 10 MHz, and the kernel driver that feeds SweetHIDTouch.

## Step 5: app info, report config, real touch data (*observed on hardware* 2026-11-19, shim 2dd8fe6 `TOUCH_REPORTS=1`, `logs/cycle-20261119T085735Z.log`)

First attempt (shim f9481f1, `logs/cycle-20261119T085413Z.log`) sent 0x25 while 0x20 was still pending: status **0x0D
PREVIOUS_COMMAND_PENDING**; the 0x20 answer then arrived later. The fixed probe waits up to 3 s per command, skipping reports.

`GET_APPLICATION_INFO 0x20` -> status 0x01 OK, 46 bytes (struct tcm_application_info, section 2.3): version 1, status 0 (OK),
static_config_size 0x0DAC, dynamic_config_size 0x66, max_touch_report_config_size 0x80, max_touch_report_payload_size 0x100,
**max_x 1439, max_y 3119** (the 1440x3120 panel), **max_objects 10**, buttons 0, image 18 rows x 39 cols, has_hybrid_data 1.

`GET_TOUCH_REPORT_CONFIG 0x25` -> status 0x01 OK, 128 bytes; the config (entity codes section 3.3, `[code][bits]`):

    GESTURE_ID 8, GESTURE_DATA 56, SENSING_MODE 8, NSM_STATE 8, NUM_OF_ACTIVE_OBJECTS 8, PAD_TO_NEXT_BYTE,
    FOREACH_ACTIVE_OBJECT { OBJECT_N_INDEX 4, OBJECT_N_CLASSIFICATION 4, X 16, Y 16, Z 16, X_WIDTH 8, Y_WIDTH 8,
                            custom MAJOR 0xD2 8, MINOR 0xD3 8, ANGLE 0xD1 8 } FOREACH_END, END

So a REPORT_TOUCH 0x11 payload is an 11-byte header (byte 10 = number of active objects) plus 12 bytes per object:
byte 0 = index (bits 3:0) | classification (bits 7:4), X LE16, Y LE16, Z LE16, x_width, y_width, major, minor, angle.
This matches every observed length (11 = no object, 23 = one, 35/47/... more). Decoded during the user's touches: one to four
objects, classification 1 (FINGER), indices 0 and 1, X 0..1433, Y 84..3032 (whole panel); "0 objects" reports on lift.
86 touch reports in 30 s with 0 read errors (the spacing reflects the probe's console printing, not the IC's report rate).
Heat-map reports 0xC3 (len ~0x76-0x8C) also arrive by default; a driver can ignore them.

Next: an XNU driver that does steps 2-4 (or inherits them from the shim), parses 0x11 with this layout (better: parses the
config it reads at start-up) and feeds SweetHIDTouch.

## Touch works in iOS (*observed on hardware* 2026-11-19, kernel with patch 0179 at 51233cc, `logs/cycle-20261119T092149Z.log`, userdata re-flashed)

Boot-args as SESSION-2026-11-18 plus `sweetwdt_stop=1800 sweettouchlog=40`. Kernel lines:
`SWEET TOUCH: identify v1 mode 1 "S3908GA1B0-15.0"`, `max 1439 x 3119, 10 objects, report config 128 bytes`,
`SWEET HID: touch panel 1440x3120 -> logical 1125x2436, offset -157,-342`. On the lock screen the user reported "touch reagiert";
the log shows taps as clean down/up pairs and a swipe up from the bottom starting at 830,2750 flagged `edge`, then ~10 px steps
upwards, no read errors.

The first kernel (60c8dfe, `logs/cycle-20261119T090942Z.log`) read the identify payload as all 0xFF: there was no turnaround between
the header and the continued read (the shim had 1 ms). 51233cc waits 1 ms there.
