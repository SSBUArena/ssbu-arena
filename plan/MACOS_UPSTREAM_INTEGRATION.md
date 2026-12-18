# macOS compatibility integration: OpenSmash × SSBU Arena

2026-12-17 | Public fork development | Apple Silicon, macOS 14.4+

## Baseline and scope

- Arena upstream: SSBUArena/ssbu-arena @ a8846b9216e1ad4e118ff5135e376d3e834a5b0b (v0.2.90).
- Reference: OpenSmash-Ultimate/OpenSmash-Ultimate @ c1929eb5e7eb48ed4e1ec6b887e9906e188f6862 (v0.6.2).
- Integration branch: javongithub/ssbu-arena `macos/compatibility`. Keep main tracking upstream.
- Reference links: [Arena snapshot](https://github.com/SSBUArena/ssbu-arena/tree/a8846b9216e1ad4e118ff5135e376d3e834a5b0b), [OpenSmash snapshot](https://github.com/OpenSmash-Ultimate/OpenSmash-Ultimate/tree/c1929eb5e7eb48ed4e1ec6b887e9906e188f6862).
- Both projects provide GPLv3 license text. Verify the license and origin of each reused file; preserve notices, document attribution and comply with applicable distribution terms. Follow Arena CONTRIBUTING.md and disclose AI use.
- Scope: project-owned open-source OS abstractions, build infrastructure, diagnostics, and original synthetic tests. No game data, dumps, keys, firmware, generated game code, copyrighted assets or proprietary implementation extraction in worktrees intended for sharing, logs, CI, artifacts or commits. No live relay access without explicit maintainer-approved staging permission.
- Existing Arena macOS documentation explicitly calls gameplay unverified, MoltenVK capability issues possible, online/mods/hooks off. CI source-only baseline at runs/49571539909 was cancelled, not passing or failing evidence. The target owner's M4 is a separate physical test environment, not this CI/cloud machine.

## Audit: file-level integration map

| Priority | Arena owner files | OpenSmash reference files | Decision |
|---|---|---|---|
| P0 | runtime/display.c, runtime/boot.c, runtime/plat_posix.c, runtime/nvn_vk.c | ssbu-recomp/runtime/display.c (468–475, 622–675, 776–786), boot.c (517–550), nvn_vk.c (214–225, 313–322), plat_posix.c (2110–2178); runtime/macos/window.m (204–216) | Adapt the generic main-thread SDL lifecycle and bounded surface dispatch. Keep Windows/Linux paths and Arena Vulkan interface. Same-thread calls must run inline; queued requests require safe ownership/cancellation so timeout cannot leave dangling pointers. |
| P0 | scripts/macos/preflight.sh, tests/test_macos_preflight.py, .github/workflows/macos-runtime.yml | tools/mac/install_mac.py, tools/mac/toolchain.py, tests/test_mac_installer.py | Source-only diagnostic pattern; test before package setup. Already added zero-minor version fix, nine mocked-host tests and CI wiring. |
| P1 | runtime/plat_posix.c, tests/plat_selftest.c | runtime/macos/platform.c (92–139), runtime/linux/win32.c (308–323, 583–587) | Monotonic deadlines/relative waits and native QoS as separate changes after P0. Preserve 10 MHz QPC contract and minimum deployment target. No private wait APIs. |
| P1 | scripts/macos/, BUILDING_MAC.md | tools/mac/build_mac.py (645–716), tools/mac/install_mac.py (304–317, 509–620, 722–777) | Secure CA-path diagnostics, explicit xcrun SDK/tool discovery, relocatable dummy .app, pinned dependency provenance and ad hoc signing. Do not disable TLS verification. |
| P1 | tests/plat_selftest.c, runtime/plat_posix.c | runtime/macos/memory.c; runtime/linux/win32.c (1286–1291) | Extend concurrent write-watch tests; preserve Arena's lock-free signal path and 4KiB logical/16KiB physical accounting. No transplant of fault-handler locks. |
| P1 | runtime/display.c, runtime/nnpad_gca.c | runtime/macos/window.m, runtime/macos/gcadapter.c | Validate SDL hotplug/audio lifecycle first; optional libusb controller experiments later, with synthetic fixtures and physical verification. |
| P2 | runtime/plat/winsock2.h, runtime/plat/wincrypt.h, runtime/net_relay.c, runtime/net_off.c | runtime/net_backend.h, runtime/net_relay.c, runtime/linux/win32.c | Adapt generic BSD socket/timeout/error/RNG abstraction only; retain Arena protocol and off-by-default behavior. Protocols are incompatible. |
| P3 | runtime/nvn_vk*.c | runtime/gpu_backend.h, runtime/macos/gpu_metal.m, gpu_metal_overlay.m, tools/mac/gfxtest.m | Separate feasibility study, not a wholesale renderer replacement. Establish Vulkan baseline first. |
| P3 | tests/rb_test.c, tests/test_auto_delay.c, tests/test_rb_tel.c | runtime/hle_rb_core.c | OpenSmash explicitly stubs true rollback on arm64 macOS (architecture-dependent host snapshots). Do not claim this is solved; use toy simulations and checksums only. |

Already identical with OpenSmash's legacy subtree (blob comparison): BUILDING_MAC.md, play_mac.sh, scripts/macos/host_check.py, install_mac.sh, collect_logs_mac.sh. Arena already implements portability enumeration/subset, fallback for missing dynamic vertex input, ARM64 fibers, Mach timers, POSIX waits, SDL audio, and 16KiB-aware memory management. Avoid duplicating them.

## Codex swarm instructions

You are the integration lead for a public source-only macOS compatibility effort. Read CONTRIBUTING.md, BUILDING_MAC.md, plan/MACOS_COMPATIBILITY_BASELINE.md, and this document. Compare the pinned reference snapshots before changing anything. Start from the latest macos/compatibility branch. Use separate branches/worktrees and a single integration owner; no destructive rebase, force-push, changes to main, automatic upstream PR, live online service, or public release.

Delegate these work packages in parallel; each agent must report evidence, exact files, narrowly scoped patch, test output, assumptions, licensing/provenance if reuse is proposed, and remaining gates. Compile/run original synthetic tests only; clearly separate mocked host, macOS CI and physical hardware outcomes. Do not simulate a passing test.

1. **Cocoa/SDL lifecycle owner (P0)** — owns runtime/display.c, boot.c, plat_posix.c, nvn_vk.c together, with a mac-only change and same-thread/worker dispatch design. Review entrypoint, event pump, timeout/cancel/shutdown, reentrancy and self-test behavior before patching. Don't copy the reference queue blindly: it explicitly excludes same-thread callers. No renderer rewrite.
2. **Graphics QA (P0)** — own a standalone SDL3/Vulkan/MoltenVK synthetic window/clear/present/resize/quit probe; no game content. Test on real Mac and document runner virtual GPU limitations. Coordinate queue test contract with agent 1, no edits to its production files.
3. **Build/CI (P0)** — owns .github/workflows/macos-runtime.yml and source-only dependency checks. Run existing host, platform, scheduler, preflight and Vulkan diagnostic jobs; confirm runner/SDK versions. Preserve Bash 3.2 compatibility and log exclusion.
4. **Toolchain and packaging (P1)** — owns new isolated generic scripts in scripts/macos and tests for SDK/arch/cert diagnostics and a dummy .app. Verify relocatability and codesign on a Mac. No global trust hacks or dependency churn.
5. **Platform timing and memory (P1)** — design and tests first; runtime/plat_posix.c changes only in a later branch after agent 1 is integrated. Preserve API contracts; test relative monotonic waits, QoS and 16KiB memory/write-watch stress.
6. **Input/audio QA (P1)** — asset-free SDL controller/hotplug/audio-stream synthetic tests; document real-device checks, no production display.c edits during P0.
7. **Networking (P2)** — only local synthetic transport tests and platform-adapter design initially. Run existing tools/net/test_ssbu_lobby.py on loopback after inspection, preserve Arena's distinct framing and auth and relay-only privacy. No spoofed tickets, client/build IDs, production connections or enabling online by default.
8. **Rollback research (P3)** — use existing tests/rb_test.c, test_auto_delay.c and test_rb_tel.c; validate an original toy simulation with delay/drop/reorder and architecture checksums. Keep actual ARM64 rollback disabled pending a distinct design review.
9. **Integration reviewer** — sole owner of merges; check dependencies, license provenance, data privacy, platform regressions and honest test status. Reject overlapping or untested patches; maintain a task table with blocker, branch, commit and test result.

Merge order: preflight/CI baseline -> generic main-thread lifecycle and synthetic probe -> tooling/packaging -> measured platform timing and memory -> input/audio -> loopback transport research. Metal and rollback design studies are not blockers for first host window verification.

## Acceptance gates

G0: source-only tests pass; no game files, generated code, private files, secrets or game-derived artifacts in git/CI. Existing Windows/Linux paths retain behavior.
G1: Apple Silicon compiler, SDK and dependencies confirmed; macOS CI host compile, platform self-test and source-only probes pass. Explicitly distinguish static diagnostics from native tests.
G2: standalone native SDL/Vulkan window starts on main thread; synthetic clear/present, resize/close, worker dispatch, same-thread inline dispatch, timeout/cancel and shutdown pass with no use-after-free or deadlock. Real physical Mac required for display and device claims.
G3: dummy application bundle launches, dependency paths resolve, codesign verifies, secure certificate verification remains enabled.
G4: localhost-only transport and synthetic rollback/parser tests pass; no claims of production matchmaking, crossplay or rollback readiness.
G5: upstream maintainer review and explicit approval for any separate staging integration. Never call an unverified Mac build feature-complete.

Existing source-only baseline checks: `python3 tests/test_macos_preflight.py`, `python3 tests/build_opt_sched_test.py`, macOS CI host_check.py, tests/plat_selftest.c, Vulkan diagnostics. Follow documented commands and inspect each test; do not run game-dependent steps.

## Work log

- Prior fork baseline: scripts/macos/preflight.sh (904fd41), plan/MACOS_COMPATIBILITY_BASELINE.md (f3f0147).
- 2026-12-17: missing minor version handled as zero (9db6b9c); synthetic preflight suite (ca88daf); run under existing macOS workflow before dependency setup (5ec973e).
- Local Linux mocked-host result: 9 of 9 preflight tests passed. Bash syntax checked. Native Mac and GitHub Actions results not yet verified.
- Four parallel source audits completed: platform, graphics, build/CI, transport.
- Main-thread lifecycle patch is next; no runtime patch or native renderer integration is claimed yet.
