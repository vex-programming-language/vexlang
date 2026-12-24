# Security Policy & Safety Boundary (`vex lang`)

**Status: Early pre-alpha (`v0.1.5`, `.vexc` v0.2).** Do not use `vex lang` or its bundled cryptographic primitives for hostile, internet-facing, or security-critical production workloads yet. There is no backward-compatibility guarantee on compiler internals or `vex.*` library APIs before `v1` (self-hosting).

This document states plainly what `vexc` and the runtime prove today, what is enforced at runtime, and what is **not** proved or audited yet.

## 1. Memory Safety & Ownership Boundary

`vex lang` is a zero-GC systems language with runtime-managed arenas, 16-byte generation-checked handles, static Doctor checks, and fail-fast runtime traps. It is **not** a Rust-equivalent affine borrow checker.

### What Is Enforced Today

- **Static compile-time checks (`compiler/c23/check/`, `doctor/`):**
  - Use-after-deconstruct (`[UAF]`) and double-deconstruct (`[DOUBLE-FREE]`) within tracked `liveGroupId` scopes.
  - Overwriting a sole live owner before release or transfer (`[LEAK-OVERWRITE]`) and returning a borrowed `T[]` view whose owning `array<T>` does not outlive the function (`[LIFE-ESCAPE]`).
  - Dominated bounds, slice, divisor, and shift proofs (`[PROOF]`), provably-null dereference checks (`[NULL]`), empty `maybe<T>` reads (`[MAYBE-EMPTY]`), `#hotcode` zero-allocation checks (`[HOT]`), and `#discrete` GPU-subset checks (`[DISCRETE]`).
- **Always-on runtime traps (`runtime/vex_runtime.{h,c}`, `vex_trap_gen.h`):**
  - Bounds (`BOUNDS_FAULT`, `SLICE_BOUNDS`), division/modulo by zero (`DIV_ZERO`), signed integer overflow (`INT_OVERFLOW`), shift faults (`SHIFT_FAULT`), NaN/Inf float faults (`FLOAT_NAN_FAULT`, `FLOAT_CAST_FAULT`), UTF-8 codepoint split (`UTF8-BOUND`), stale/freed handle access (`STALE_HANDLE`, `USE_AFTER_DECONSTRUCT`, `HANDLE_FAULT`), and `any` unboxing (`TYPE_FAULT`).

### What Is NOT Proved Yet

- **Aliasing & cross-call mutation:** `liveGroupId` tracking does not yet constitute a full whole-program alias or exclusivity proof across arbitrary mutable call graphs or shared references. Unsafe aliasing patterns can still slip past static analysis and rely on runtime handle/bounds traps.
- **Cross-thread data races:** Static data-race freedom across shared mutable boxed handles is not statically proved in `v0.1.5`. Use `atomic<T>`, `sync<T>`, `mail<T>`, or `Discrete.run` for cross-thread data exchange.
- **No formal soundness proof:** Unlike RustBelt, neither `vexc`'s type/lifetime checker nor the `.vexc` verifier has a mechanized soundness proof.

## 2. `.vexc` Bytecode, Capability Gates, & Untrusted Code

- **Capability gate (`runtime/vex_cap.{h,c}`):** Every `.vexc` v0.2 unit and method declares a `requiredCaps` (`VEX_CAP_*`) bitmask. Denied capability calls fail closed with exit code `77` (`[VEX-CAP-DENIED]`).
- **Fail-closed untrusted loading (`Compiler.loadUntrusted`, `--untrusted`):**
  - Trusted local runs or `.vexc` units signed by a pinned `--trust-key` (`Compiler.loadTrusted`) may honor Doctor `VEX_CIFLAG_PROVED_*` flags.
  - Untrusted or unsigned `.vexc` units strip all `VEX_CIFLAG_PROVED_*` flags on load and force full bounds, slice, division, and `vex_checked_handle_field` checks at runtime.
  - `vex_vm_validate_method` verifies register, label, name, modvar, and shader indices before JIT or interpreter execution.
- **Do not trust prebuilt `.vexc` / `.vexbuild` caches from untrusted repositories.** Delete any shipped `.vexbuild/` or `.vexc` artifacts from third-party repos and rebuild from `.vex` source.

## 3. Cryptography & Secret Handling

- **Unaudited runtime cryptography:** `runtime/vex_crypto.c` implements pure-C23 SHA-256 (FIPS 180-4), SHA-512, and Ed25519 (self-tested against RFC 8032 Section 7.1 vectors 1-3) for `.vexc` `VXSG` signing and direct Mach-O code signatures. It has **not** undergone an independent third-party security or side-channel audit.
- **TLS & networking (`cap.net`):** `vex.net.Tls` currently relies on platform shims (`tls_apple.m` / `net_posix.c`) and has not been externally audited.
- **`secure<T>` / `transient<T>`:** Methods with `VEX_CFN_SCRUB_FRAME` wipe stack frames via `vex_secure_wipe_mem` on return and opt out of stack-slice promotion, but C compiler optimizations and hardware side channels outside the Vex runtime are not formally audited.

## 4. `#extern` FFI Trust Boundary

- `#extern` blocks call directly into native C/OS/vendor libraries (`*.h`, `*.dylib`, `*.so`, `*.dll`). Code executing inside a foreign library runs **unsandboxed** with full process privileges and bypasses Vex handle/bounds traps.
- `#extern` declarations must stay strictly class-private inside low-level binding modules (`vex.sys`, `vex.graphics.native`, `vex.net.native`).

## 5. Benchmark & Reporting Policy

Any public performance claim for `vex lang` must follow four rules:

1. Compare against **tuned** baselines (`-O3` / `--release`, `target-cpu=native`, fair algorithmic parity), never untuned defaults.
2. Run on pinned bare-metal hardware (not noisy shared cloud VMs) with variance checks.
3. Publish regressions alongside wins (including binary size, cold build time, and resident memory RSS).
4. Separate `[LIVE]` features from `[DESIGN]` features explicitly.
