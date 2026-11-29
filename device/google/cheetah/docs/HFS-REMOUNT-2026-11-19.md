# Why the iOS root mounted only once (cheetah, 2026-11-19)

Symptom (*observed on hardware*): every boot on a userdata that had already booted iOS once failed at mountroot with
`hfs_mounthfsplus: BTOpenPath returned (5) getting catalog BT`, so the root image had to be re-flashed before every boot.

## What it is not (*observed on hardware*, kernel patch 0180 `sweetufsverify` / `sweetufswlog` / `sweetufssync`)

| Run | Finding |
|---|---|
| `logs/cycle-20261119T082953Z.log` (no re-flash after a watchdog reset) | journal replay `done`, then the catalog EIO; no UFS error line on the failing read |
| `logs/cycle-20261119T095151Z.log` (no re-flash after a clean iOS shutdown) | no journal replay at all (journal empty), same EIO: not the hard reset |
| `logs/cycle-20261119T101022Z.log` (fresh flash, every WRITE(10) read back) | > 10 500 writes, **0 mismatches**: data lands where HFS wants it |
| `logs/cycle-20261119T103721Z.log` + `105912Z` (fresh flash, SYNCHRONIZE CACHE after every write; then no re-flash) | still the EIO on the next mount: not the device write cache |

## What it is (*read from source*, bsd/sweet_hfs in the patch stack)

- `core/BTree.c` BTOpenPath, last step: `if (hfsmp->jnl && !NodesAreContiguous(...)) return fsBTInvalidNodeErr;`, mapped to
  EIO by MacToVFSError's default (`core/hfs_vfsutils.c`).
- `core/FileExtentMapping.c` NodesAreContiguous: with node size > block size, every extent's block count must be a multiple of
  node size / block size.
- `core/hfs_vfsops.c` ~l. 1583: the journal is opened *before* the B-trees ("early journal init") only when
  `lastMountedVersion == 'HFSJ'`; otherwise it is set up after them.

The image (`ios-root-cheetah-19.img`, *observed*): catalog node size 8192, block size 4096, catalog extents
`(183682, 8192), (1993935, 9), ...` - the 9-block extent leaves a node straddling two extents. The image ships with
`lastMountedVersion = 'fsck'`, so the first boot opens the catalog without a journal and mounts; that mount stamps 'HFSJ', and
every later mount opens the journal first and fails the contiguity check.

## Fix

pixelios-userland: `mkfs.hfsplus -n c=4096,a=4096` (catalog and attributes nodes = block size, so the check always passes,
however the Linux hfsplus build guest grows the files) in `tools/build-ios-root-rootless.sh` and `tools/mkiosroot.sh`;
`tools/check-ios-root.py` now fails an image whose B-tree extents are not whole nodes (it flags cheetah-19). 

## Device result (*observed on hardware* 2026-11-19, kernel 8d3d94c stack incl. 0179/0180, `ios-root-cheetah-20.img`
sha256 1e714f7a..., built by pixelios-userland 4e8bed5)

- `logs/cycle-20261119T113110Z.log`: cheetah-20 freshly flashed, `hfs: Initializing the journal`, `hfs: mounted iOSRoot`,
  SpringBoard up; the watchdog stop (`sweetwdt_stop=600`) reset it hard.
- `logs/cycle-20261119T115317Z.log`: **no re-flash**, right after that hard reset: `jnl: replay_journal: from 166400 to
  2361856 ... journal replay done`, `hfs: mounted iOSRoot`, SpringBoard up again.

So the root survives reboots, including an unclean one; a re-flash is only needed for a deliberately clean state.
`check-ios-root.py` on cheetah-20: catalog / attributes / extents node size 4096 = block size.
