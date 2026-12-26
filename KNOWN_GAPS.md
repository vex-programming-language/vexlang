# Known Gaps (`vex lang` v0.1.5)

Explicit ledger of unfinished features, known compiler bugs, runtime limits, and benchmark regressions in `~vexlang`. When a gap is closed and verified by tests, delete its row.

## Compiler & Type Checker (`language/compiler/c23/`)

| Area | Gap |
| --- | --- |
| `check/` | Direct, transitive, and indirect `fn(...)` call-site aliasing (`ALIAS-001`/`002`/`003`/`004`) enforced; dynamic dispatch / arbitrary heap-graph aliasing not yet proved |
| `library/`, `corpus/` | Migrate remaining legacy `deconstruct(...)` calls in non-core `library/` files (all 20 `corpus/{feature,example}/` runnables and 11 core stdlib files are clean) |
| `check/` | No static cross-thread data-race proof on shared boxed handles |
| `check/` | Explicit function-pointer casting to/from `fn(...)` at `#intrinsic` seams |
| `compiler/vex/` | Self-hosted Vex compiler mirror incomplete (blocks `v1`) |
| `compactor/` | Verify `.vexc` `abiHash` includes transitive imported `abiHash` values |

## Runtime, Backends, & Capabilities (`language/runtime/`)

| Area | Gap |
| --- | --- |
| `vex_runtime.c` / `watch_os.c` | Vex `difference` live RSS is ~6.1 MB (`7.97 MB` peak footprint; `1.02 MB` Vex allocator + `0.08 MB` `paged<T>` + `2.11 MB` kqueue snapshot) vs C 2.6 MB (~2.3x; down from 21.7-65.4 MB) |
| `vex_macho_arm64.c` | Vex `difference` binary is 330 KB (`-Wl,-dead_strip`) vs C 261.2 KB (1.26x; down from 417.7 KB) |
| `vex_crypto.c` | Pure-C23 SHA-256 / SHA-512 / Ed25519 has no external audit |
| `vex_jit_arm64.c` | No native x86-64 JIT backend for Tier 2 Linux/Windows yet |
| `vex_macho_arm64.c` / `vex_x86_64_codegen.c` | Direct zero-clang native emission covers macOS ARM64 (full) and shared multi-unit x86-64 (`vex_x86_64_codegen.c` with BFS reachability, per-method callee-saved GPR allocation across `rbx`/`r12`-`r15`, SSE2 `f32`/`f64`, `BIT_WINDOW`, `Object.address`, strings, `Console`, objects, `array<T>`, `coexist<T...>`, and cross-unit `CALL_LOCAL`/`CALL_CLASS`) across macOS Mach-O (`--target=macos-x86_64`, Rosetta 2 live-verified), Linux ELF64 (`vexc elf` / `--target=linux-x86_64`), and Windows PE32+ `.exe` (`vexc pe` / `--target=windows-x86_64`, `kernel32.dll` IAT); x86-64 dylib/GPU/SIMD dispatch, Linux/Windows ARM64, and live Linux/Windows host runs pending |
| `vex_cap.c` | `cap.net` is still shim-backed (`net_posix.c`, `tls_apple.m`) |
| `vex_cap.c` | `cap.window` and `cap.control` `CALL_CAP` packs still planned |
| `vex_cap.c` | No first-class test-time capability substitution hook (`cap.io`/`Clock`/`cap.net`) |

## GPU & `#discrete` Pipeline (`library/graphvex/`, `language/`)

| Area | Gap |
| --- | --- |
| `vex.graphics` | Direct zero-toolchain GPU binary emitters cover Metal AIR `.metallib` (`vexc metallib`, live on macOS), Vulkan SPIR-V 1.3 (`vexc spirv`, `spirv-val` verified), CUDA PTX 7.5 (`vexc ptx`, zero-`nvcc`), and DX12 DXBC/DXIL (`vexc dxil`, zero-`dxc`, Agility SDK BYPASS sentinel); Linux Vulkan, NVIDIA CUDA, and Windows DX12 live runtime/surface dispatch pending |
| `virtual<T>` | Automatic host-to-VRAM synchronization still in progress |

## Standard Library (`library/core/`, `library/others/`)

| Area | Gap |
| --- | --- |
| `vex.net` | Pure-Vex TLS implementation not yet replacing Apple/POSIX shims |
| `vex.concurrent` | Structured async I/O cancellation and timeout combinators still early |
| `library/` | APIs across `v0.1.x` remain subject to breaking cleanup before `v1` |
