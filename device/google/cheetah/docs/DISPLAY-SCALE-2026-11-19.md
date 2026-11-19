# Cheetah: iOS fills the panel (patch 0181), 2026-11-19

## Problem
*Observed on hardware* (2026-11-19, 0179 build): iOS ran in a 1125x2436 window centred 1:1 on the 1440x3120 panel,
with black borders of 157 px (left/right) and 342 px (top/bottom). This came from patch 0165, which reports the iPhone X
size to userland, and patch 0176, which clears the border.

## Approach
- **Userland is unchanged.** It still sees 1125x2436 (`GetDisplaySize`), because the iOS layouts are written for
  375x812 points (0165).
- **Scaling.** The present blit in `SweetFramebuffer.cpp` scales the image uniformly by min(panel/logical). On
  cheetah that is 1440/1125 = 32/25, so the image is 1440x3119 at 0,0 with one black row at the bottom. Each panel
  pixel shows the logical pixel floor(P * 25 / 32) (nearest neighbour). The same alpha rule applies as in the 1:1 copy.
- **Touch.** `SweetHID.cpp` maps touches back with the same arithmetic. Both sides use the pure header
  `iokit/Kernel/arm/sweet_display_scale.h`. *Read from source*: the host test `shim/display_scale_host_test.c` checks
  the blit ranges and confirms that touch is the inverse of the blit.
- **Scope.** Scaling applies only when the panel is larger than the logical screen. sweet and bluejay are unchanged,
  and so is `sweetfb_native=1`. `sweetfb_scale=0` restores the 1:1 centred image.
- **No hardware writes.** The change writes framebuffer RAM only, no display registers.

## Result
*Observed on hardware* (2026-11-19, kernel c63ee77, log `logs/cycle-20261119T132341Z.log`, cheetah-20 without
re-flash):
- **Kernel log.** It shows `SWEET FB: logical 1125x2436 scaled 1440/1125 to 1440x3119 at 0,0 on the 1440x3120 panel`
  and `SWEET HID: touch panel 1440x3120 -> logical 1125x2436, scaled 1440/1125 at 0,0`.
- **User check.** The user confirmed that the screen is filled and that the result "sieht gut aus".
- **Frame rate.** The `SWEET FPS` lines stay in the same range as before. This is the CPU blit; no separate
  measurement of the slowdown was taken.
