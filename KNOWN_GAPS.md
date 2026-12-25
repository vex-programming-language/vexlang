# Known Gaps (`vex lang` v0.1.5)

Explicit ledger of unfinished features, known compiler bugs, runtime limits, and benchmark regressions in `~vexlang`. When a gap is closed and verified by tests, delete its row.

## Compiler & Type Checker (`language/compiler/c23/`)

| Area | Gap |
| --- | --- |
| `check/` | `#overload` checker erases element type of owned `array<T>` params |
| `check/` | Direct/transitive call-site aliasing (`ALIAS-001`/`002`/`003`) enforced; indirect `fn(...)` / dynamic dispatch / heap-graph aliasing not yet proved |
| `library/`, `corpus/` | Migrate legacy `deconstruct(...)` calls in `library/` (currently phased `[LIFE-DECON]` warning) and 18 `corpus/{feature,example}/` fixtures |
| `check/` | No static cross-thread data-race proof on shared boxed handles |
| `check/` | Explicit function-pointer casting to/from `fn(...)` at `#intrinsic` seams |
| `compiler/vex/` | Self-hosted Vex compiler mirror incomplete (blocks `v1`) |
| `compactor/` | Verify `.vexc` `abiHash` includes transitive imported `abiHash` values |
| `compactor/` | `coexist<T, U>` assignment packing/unboxing not yet lowered (`switch` reads `RANGE_START` tag vs `VexComp_coexistTypeTag`, so typed-binding arms miss at runtime across interp, jit, and native) |

## Runtime, Backends, & Capabilities (`language/runtime/`)

| Area | Gap |
| --- | --- |
| `vex_runtime.c` / `watch_os.c` | Vex `difference` live RSS is ~6.1 MB (`7.97 MB` peak footprint; `1.02 MB` Vex allocator + `0.08 MB` `paged<T>` + `2.11 MB` kqueue snapshot) vs C 2.6 MB (~2.3x; down from 21.7-65.4 MB) |
| `vex_macho_arm64.c` | Vex `difference` binary is 330 KB (`-Wl,-dead_strip`) vs C 261.2 KB (1.26x; down from 417.7 KB) |
| `vex_crypto.c` | Pure-C23 SHA-256 / SHA-512 / Ed25519 has no external audit |
| `vex_jit_arm64.c` | No native x86-64 JIT backend for Tier 2 Linux/Windows yet |
| `vex_macho_arm64.c` | Direct native object/executable emission is macOS ARM64 full + macOS x86-64 bootstrap (`vexc macho --target=x86_64-macos` covers scalar/arithmetic/bitwise/cmp/branch/loop/`CALL_LOCAL` + exit syscall, verified under Rosetta 2; strings/objects/slices/libc pending) |
| `vex_cap.c` | `cap.net` is still shim-backed (`net_posix.c`, `tls_apple.m`) |
| `vex_cap.c` | `cap.window` and `cap.control` `CALL_CAP` packs still planned |
| `vex_cap.c` | No first-class test-time capability substitution hook (`cap.io`/`Clock`/`cap.net`) |

## GPU & `#discrete` Pipeline (`library/graphvex/`, `language/`)

| Area | Gap |
| --- | --- |
| `vex.graphics` | Linux Vulkan and Windows DX12 surface/shader parity pending (macOS Metal compute + MRT live) |
| `virtual<T>` | Automatic host-to-VRAM synchronization still in progress |

## Standard Library (`library/core/`, `library/others/`)

| Area | Gap |
| --- | --- |
| `vex.net` | Pure-Vex TLS implementation not yet replacing Apple/POSIX shims |
| `vex.concurrent` | Structured async I/O cancellation and timeout combinators still early |
| `library/` | APIs across `v0.1.x` remain subject to breaking cleanup before `v1` |
