## What and why
<!-- One concern. Link the issue that agreed it (required for a new board, a safety audit or a phone tool). -->

## Hardware evidence
<!-- Device, date, build id, exact observed output. "Not tested on hardware" is a valid answer. -->

## Bluejay (Pixel 6a) impact
<!-- Shared code changed? How you showed the bluejay build is unchanged (object/image sha256 before and after)
     or a bluejay hardware log. "No shared code changed" is a valid answer. -->

## Safety checklist
- [ ] No write outside `userdata`; no new UFS write path in the shim
- [ ] `tools/check-all.sh` prints `GATE PASS` (paste the last lines; drafts may skip this)
- [ ] One concern, under ~1500 added code lines and 40 files (larger work: an issue with a split plan first)
- [ ] Existing `xnu/patches/` untouched; changes come as new numbered patches
- [ ] No prebuilt binaries; everything builds from source
- [ ] Safety audits and phone tools untouched, or the change was agreed in the linked issue
- [ ] Board-specific code gated on the board; other boards' build output unchanged
- [ ] No serials, dumps, keys, firmware or Apple artifacts in the diff
- [ ] Constants cite their source; claims are tagged observed / read / guess
- [ ] AI assistance: what was generated, what a human checked
