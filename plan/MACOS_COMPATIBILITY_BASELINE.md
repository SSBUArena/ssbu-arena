# macOS compatibility baseline (experimental)

Status: development branch, not an official release. This branch is for incremental portability work and hardware validation. It does not claim gameplay or networking works on macOS.

## Baseline

- Upstream: SSBUArena/ssbu-arena, v0.2.90, commit `a8846b9216e1ad4e118ff5135e376d3e834a5b0b`.
- The existing macOS workflow includes tool installation, synthetic host builds, platform self-tests, and MoltenVK capability reporting without game data. Its run for the baseline commit was cancelled; a passing baseline has not been established here.
- See [BUILDING_MAC.md](../BUILDING_MAC.md) and [CONTRIBUTING.md](../CONTRIBUTING.md) for upstream requirements and contribution rules.
- Online play and mods are currently disabled in the experimental macOS build. Do not enable them by bypassing the platform safeguards.

## First change: non-mutating preflight

Run at the root of a fresh checkout on the Mac:

```bash
bash scripts/macos/preflight.sh
```

The check needs no game files. It reports native architecture, OS version, compiler availability, Homebrew prefix, memory and free disk space. Required checks fail with nonzero exit status; recommended resources produce warnings only. It does not install anything or upload reports.

Verification at this commit: Bash syntax, non-macOS rejection, and mocked Darwin command responses for supported OS, minimum OS, older OS, Rosetta, Intel, missing developer tools, missing compiler, Intel Homebrew, and resource warnings. These were simulated on Linux, not run on a real Mac.

## Acceptance gates

| Gate | Evidence required | Status |
| --- | --- | --- |
| 0: Preflight | Real Apple Silicon output, free-space check | Pending hardware |
| 1: Host tools and build | Upstream source-only CI jobs, full logs and exit status | Pending |
| 2: Startup | Window and title screen; renderer and audio diagnostics | Pending |
| 3: Offline play | Two controllers, repeated offline sessions, clean exits | Pending |
| 4: Performance | Frame timing at 60 Hz; warm and cold runs; peak memory | Pending |
| 5: Networking | Local synthetic transport and deterministic rollback tests, controlled two-machine tests | Pending |
| 6: Packaging | Native launcher, independent installation/update and rollback plan | Pending |

Use a separate checkout and isolated user-data directory. Do not overwrite another installed project, publish builds, or contact public matchmaking infrastructure during tests without coordination. Logs stay local until inspected for personal information; no game files, keys, saves, firmware or generated game code enter Git. Only publish synthetic tests and original source compatible with the repository license.

## Branch workflow

Keep fork `main` synchronized with upstream. Develop on `macos/compatibility` and make narrow topic branches for each fix. Reproduce a problem before editing; run source-only tests, then hardware tests where relevant. Record exact versions, expected result, actual result and what was not verified. Submit one reviewed change per upstream PR, disclose AI assistance, and coordinate larger porting changes with the maintainers before opening a PR.

## Immediate next step

Run preflight on an Apple Silicon Mac and record the result. Do not launch the full experimental build until the disk and dependency check is satisfactory. Establish a fresh source-only host test and investigate any failure before attempting gameplay.
