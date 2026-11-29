# Cheetah: audio (speaker / mic) research, 2026-11-19

Desk research only. No device access and no code yet. Tags: *read from source* (RS), *from DTS*, *guess*.

## Hardware path
- **Everything goes through the AoC DSP** (*from DTS* + RS).
  - The ALSA card `sound-aoc` uses the virtual DAI `aoc_path`, which has no registers.
  - Speaker: TDM_0_RX goes to the two CS35L41 amps, with the AoC driving the clocks (guess, by ASoC default).
  - Mics: PDM into the AoC.
  - The DTS has no AP-side I2S, TDM or DMIC block.
  - The AP sends no TDM format at all (google-modules/aoc cda4de77 `alsa/aoc_alsa_path.c:928-937`).
  - So there is no known path to sound without AoC firmware (guess, nothing in source shows one).
- **AoC boot** (RS, google-modules/aoc cda4de77 `aoc.c:557-653`; soc/gs 057ab18a `gsa/`):
  1. Request AoC power (`aoc_req` 0x181D0000).
  2. Copy the signed `aoc.bin` (vendor firmware, must not go into git) to the carveout `aoc@94000000` (0x3000000, no-map).
  3. GSA load: mailbox cmd 90.
  4. `GSA_AOC_START`, sent over the Trusty IPC port `com.android.trusty.gsa.hwmgr.aoc`.
  - Steps 3 and 4 need a Trusty/TEE client from XNU, and none exists.
- **IPC once AoC runs** (RS):
  - Control block magic 0xA0C00A0C.
  - Doorbells: mailboxes 0x18300000, 0x18320000, 0x18340000.
  - Playback: about 3 commands on `audio_output_control` (EP_SETUP, BIND2, SOURCE), then PCM into the `audio_playbackN` ring.
  - Capture: about 3-4 commands on `audio_input_control`.
- **CS35L41 amps** (*from DTS*; RS google-modules/amplifiers aba0cca1):
  - Bus: SPI `spi@10960000`. Left amp: CS gpp14-3, reset gpp17-1. Right amp: CS gpp22-1, reset gpp25-2.
  - ASP bypass without DSP firmware exists: `DAC_PCM1_SRC` 0x4C00 = 0x08.
  - Bring-up is about 40-60 SPI writes per amp (OTP, errata, boost config).
  - The amp PLL needs the TDM bit clock from the AoC.
  - Boost misconfiguration can damage the hardware.
- **ABL state** (guess): AoC probably not loaded, because Linux loads `aoc.bin` after boot.

## iOS side
Read from the binaries of IPSW 20H392; no kernelcache was examined.
- **Audio server.** mediaserverd hosts the HAL. It loads AudioServerPlugIn `.driver` bundles from
  `/System/Library/Audio/Plug-Ins/HAL` and legacy `.plugin` bundles from `/Library/Audio/Plug-Ins/HAL`. It also contains
  IOAudio1/IOAudio2 IOKit backends.
- **Real stack.** The genuine path is AppleAOPAudioPlugin, which only loads when the IOService `AppleAOPAudioController`
  exists.
- **Routing.** `VirtualAudio.plugin` is the iOS routing layer (VADs, routing database per product ID, "Could not locate
  codec device"). It is disabled today in pixelios-userland `sweet-root-tweaks.py:450`. Without it there is no default
  output route (guess).
- **Proposed path.** Our own AudioServerPlugIn `.driver`, written from scratch (NullAudio/BlackHole style). It moves PCM
  through a ring buffer that our kernel driver maps with `IOConnectMapMemory`.
- **Biggest risk.** VirtualAudio must accept our device as the D22 codec, which needs reverse engineering.

## Read-only first steps (proposed, not run)
1. Shim: read `aoc_req` 0x181D0000 at +0 and +0x40, and the AoC mailbox status at 0x18300000. This tells whether ABL
   left AoC running.
2. Only if 1 is safe: read the IPC magic in the carveout.

Risk: S2MPU / SSMT may fault AP reads of AoC space (SError or reset; a reset is recoverable).
