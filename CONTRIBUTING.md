# Contributing

Thanks for looking. This is hardware bring-up, so a few rules keep it safe and honest.

- **Safety first.** Read [docs/SAFETY.md](docs/SAFETY.md). Code that runs before the kernel
  (`shim/`) must stay read-only toward storage unless a change is reviewed as a hardware writer.
  `tools/test-bluejay-boot.py` audits the built objects and fails the build when a write path
  appears; do not weaken it to make a change pass.
- **Observations vs. guesses.** Notes and PRs say what was seen on a device and what is inferred.
  Include the build/commit under test.
- **Never commit private data.** No device serials, IMEI, partition dumps, Apple firmware,
  keys or `.env` files. `tools/validate-repo.py` and the `.gitignore` help, they do not replace care.
- **Tests.** Host tests live next to the code (`shim/*_host_test.c`, `tools/test_*.py`) and run in
  `tools/check-all.sh`. New logic gets one.
- **New devices** go in their own tree (`tools/pix new-device`, see [docs/PORTING.md](https://github.com/PixOS-Project/pixelios-site/blob/main/docs/PORTING.md)); do not
  add per-phone conditionals to the shared shim. A port is several PRs, starting with an issue: see "Large work and new boards" below.
- **Hardware you do not own.** Please do not open "works on my device" PRs for other phones
  without logs; say which board and bootloader you used.

**AI assistance is part of how this project works.** You may use it too: you are responsible for what you
submit, say which parts were generated and what you tested on hardware, and never feed secrets, serials or
firmware into prompts or commits. See [docs/AI_DEVELOPMENT.md](docs/AI_DEVELOPMENT.md).

## Getting started

1. Read [README.md](README.md), [docs/STATUS.md](https://github.com/PixOS-Project/pixelios-site/blob/main/docs/STATUS.md) and [ROADMAP.md](ROADMAP.md) to see what exists and what is wanted.
2. Set up: the build steps in [docs/BUILD.md](docs/BUILD.md). Run `tools/check-all.sh` before you push; it must print `GATE PASS`.
3. Kernel changes are numbered patches in `xnu/patches/` (contiguous, applied in order on xnu-8796). Never edit the xnu tree; add or regenerate a patch.
   `tools/stack-apply` checks that the stack applies on pristine xnu-8796.
4. Prefer changing a table (`soc/*/soc.json`, `device/*/*/board.json`) over copying constants into code, and cite the source of every hardware constant
   (Linux driver at a commit, bootloader decompile, or a measured register dump). Do not invent values.

## Pull requests

- One concern per PR, small commits, a short description of what changed and why. A PR over about 1500 added lines of code
  (Markdown does not count) or 40 files is too large to review for hardware safety: split it (see below).
- Say what you tested: host tests, CI, or a real device (board, bootloader version, build id). Attach the log, with serials and IMEI removed.
- Tag claims in docs: *observed on hardware*, *read from source* or *guess*. "Works" needs a device result.
- Anything that writes to a partition other than `userdata` needs a prior discussion in an issue; the shim stays read-only toward storage.
- **Existing patches are frozen.** A patch in `xnu/patches/` is what booted on the tested phones; change behaviour with a new numbered
  patch on top, never by editing an old one. Use the next free number when you open the PR; maintainers may renumber on landing.
- **No prebuilt binaries.** Commit the source and build it in the build or image step; a binary cannot be reviewed.
- **Safety audits and phone tools change only after an issue.** `tools/test-bluejay-boot.py` and the other audits, `tools/safety-check`,
  the guards, and every tool that talks to a phone (`tools/phone*`, `tools/fflash-userdata.sh`, `tools/fboot*`, `tools/xrun*`) are
  agreed in an issue first. New checks for a new board go in a new audit module; they never add an exception to an existing audit.
- **A draft is fine; "ready for review" means `tools/check-all.sh` printed `GATE PASS`** on your machine, with the output pasted in the PR.

The `pr-rules` check (`.github/scripts/pr_rules.py`) enforces the size, binary, frozen-patch, audit/phone-tool and new-board rules on
every PR. When a rule fails it prints why and what to do instead. A maintainer can set the `maintainer-approved` label after the change
was agreed in an issue; binaries have no override.

## Large work and new boards

A port to another phone is welcome, and it is the kind of work that most needs splitting.

1. **Open an issue first** with the board, what already runs, and a split plan. Wait for a maintainer to agree the plan.
2. **Shared code goes first, alone.** Board hooks in `shim/`, changes to shared tools, type or style refactors: each is its own PR, and
   it must leave the Pixel 6a (bluejay) build unchanged. Show that with the bluejay objects or image before and after (same sha256), or
   with a bluejay hardware log. "Gated on my board's flag" is not enough on its own: say how you checked that bluejay did not change.
3. **Then the board tree** (`soc/<vendor>/<soc>/`, `device/<vendor>/<board>/`, new patches) in parts of one subsystem each: bring-up,
   storage, display, input/power, Wi-Fi, Bluetooth, GPU, docs.
4. **Board-specific behaviour is gated on the board** (the board's boot flag in the kernel, `PIXOS_BOARD` in userland), and the default
   build output stays the same. Userland: a root tweak for one board never changes the root of another.
5. Maintainers only run Pixel 6a hardware. Tools that touch a phone stay bluejay-only in the shared tree; a board that needs its own
   flash or boot wrapper keeps it under `device/<vendor>/<board>/` and says so in the issue.

## How a PR lands

The public `main` branch is published from the maintainers' working tree in release commits. An accepted PR is applied there, built,
gated and, where it touches shared code, booted on a Pixel 6a; it reaches `main` in the next release, credited with a
`Co-authored-by:` line, and the PR is closed with a link to that release. That is why a PR is not merged with the GitHub button, and why
small, separate PRs land much sooner than one large branch.

## Reporting a hardware result or a bug

Use the issue templates. Include: phone model and codename, bootloader version, the exact command, the log (USB log or QR capture), and what you expected.
Security or bricking risks: see [SECURITY.md](SECURITY.md). Conduct: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md).

Small, focused PRs with a clear description are easiest to review.
