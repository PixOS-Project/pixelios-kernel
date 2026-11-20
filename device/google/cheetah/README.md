# cheetah (Pixel 7 Pro, Tensor G2 / gs201)

Status: **porting, nothing booted yet.** SoC: `soc/google/gs201`.

`device/google/cheetah/board.json` holds only values read from this phone's own device tree
(`device/google/cheetah/hardware/kernel-devicetree.dts`) or derived from it; every one is marked in
its `notes` and in [the port status document](docs/PORT-STATUS.md). `fb_base` is still `0` - the splash
framebuffer has not been measured, so **do not `fastboot boot` an image built for this board yet**.

Captures from this device go in `device/google/cheetah/hardware/` (sanitized: no serial, IMEI, MAC).
