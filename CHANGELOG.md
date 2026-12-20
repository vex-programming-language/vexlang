# Changelog

Notable features and changes in `vex-programming-language/vexlang`, ordered from newest (`0.1.5`) to oldest (`0.1.0`).

## [0.1.5] -- 2026-12-20

### Language & Type System

- **Standalone generic math & geometry primitives (`vec2<T>`..`vec4<T>`, `mat2<T>`..`mat4<T>`, `rect<T>`):** Replaced nested `Vector.vex` and `Matrix.vex` with standalone `#primitive class` files in `library/core/primitive/` (`Vec2.vex`, `Vec3.vex`, `Vec4.vex`, `Mat2.vex`, `Mat3.vex`, `Mat4.vex`, `Rect.vex`), auto-imported via the compiler prelude.
- **Removed all shorthand math aliases:** Deleted all 26 shorthand aliases (`vec2f..vec4q`, `mat2f..mat4d`, `rectf..rectq`) from `library/core/`, the C23 compiler (`base.c`, `instance.c`, `check_types.c`, `emit_c.c`, `emit_c_types.c`, `emit_c_expr.c`, `emit_gpu.c`, `compactor_write.c`), corpus tests, and specifications. All vector, matrix, and rectangle types now use the uniform generic `<T>` form.
- **`#primitive class` symmetry and strict operator rules:** Enforces `#primitive class` on any class declaring a `#primitive` alias (`[PRIMITIVE]`), numeric `#scalar T` bounds (`[GENERIC-BOUND]`), strict matching-dimension/matching-scalar arithmetic (`[OP-MATH]`, including `#scalar T` broadcast inside generic classes), and explicit-method-only `rect<T>` (`[OP-RECT]` with unsigned-safe zero-clamping on `inset` and `fromBounds`).
- **Truthy conditions & null-check cleanup:** Adds truthy/falsy condition support (`corpus/feature/TruthyConditions.vex`) and flags redundant null comparisons (`corpus/err/err_redundant_null_cmp.vex`).

### Compiler & C23 Codegen

- **Direct generic monomorphization:** `Vec2..4<T>` monomorphizes directly to Clang `ext_vector_type(N)` for SIMD-capable scalars (`i8..i64`, `u8..u64`, `bytes`, `f16`, `f32`, `f64`, `fix64`), while `Mat2..4<T>` and `Rect<T>` emit column-major and `x/y/w/h` value structs.
- **Generic Q32.32 `vecN<fix64>` & overload mangling fixes:** Wires Q32.32 fixed-point argument conversion on generic value-class constructors, resolves mangled local types for `VecN_fix64` multiplication and casts, substitutes `T` on `VecN_T`/`Rect_T` member field inference, and includes generic type arguments in overload resolution and C symbol mangling (e.g. `Math_rebase__vec3_fix64_vec3_fix64`).
- **Primitive wrapper preservation:** Preserves primitive wrapper values (such as `array<T>`) across member field assignments and static call arguments instead of prematurely unwrapping to raw slices.

## [0.1.4] -- 2026-12-19

### Language & Type System

- **`param` tagged unions:** Declares named variants that carry typed payloads (for example, `param Shape { circle(f64 r), square(f64 side) }`) while keeping `enum` strictly for bare tags. Passed in a 16-byte register pair (`x0` tag, `x1` payload) with zero heap allocation, variant-overloaded dispatch, exhaustive `switch` checking, and compile-time diagnostics (`[PARAM-TAG]`, `[PARAM-EXHAUSTIVE]`, `[PARAM-QUAL]`, `[PARAM-TYPE]`).
- **First-class `range` primitive:** Represents a bounded span as a real value that can be stored, passed around, and iterated directly with `for x in r` or bare `[first, last]` / `[first, last, step]` syntax. Invalid or out-of-bounds spans raise `[RANGE]` or OOB traps.
- **Bit-window extraction (`v[r]` and `v[lo, hi]`):** Slices a contiguous range of bits out of an integer value using either a `range` variable or an inline `[lo, hi]` pair, lowering identically across all four backends.
- **Lifetimes of Nullability:** Tracks whether a `#nullable` owning handle still has another live alias before it is overwritten with `null` or a new object -- across `if` branches, `switch` arms, and loop iterations -- and rejects overwrites that drop the last live reference with `[LEAK-OVERWRITE]`.
- **`#coldcode` enforcement:** Marks cold-only functions and blocks so hot code cannot accidentally call into them, enforced directly (`[HOT-COLD]`) and transitively across call chains (`[HOT-CALLS-COLD]`).
- **Strict `(self)` chaining and implicit statement discard:** Allows fluent instance method chaining when a method returns `(self)` (`[CHAIN-SELF]`) and lets ordinary return values be discarded on standalone statements while keeping unused-result warnings (`W-DEAD-008`) for `Error`, `coexist`, `secure`, and `#closeable`.
- **`secure<T>` and `transient<T>` proofs:** Static Doctor proofs that prevent secret values from leaking, branching on secret timing, or crossing onto the GPU (`[SECURE-LEAK]`, `[SECURE-TIMING]`, `[SECURE-GPU]`), and prevent transient values from escaping or being reused after burn (`[TRANSIENT-ESCAPE]`, `[TRANSIENT-BURNED]`). Includes frame scrubbing on native ARM64 Mach-O.
- **`coexist<T...>`, `Type`, and `IoError`:** Adds `coexist<T...>` multi-type containers with type-case `switch`, runtime `Type` descriptors (`VexType`), and a structured `IoError` type. Primitive wrapper types (`coexist`, `atomic`, `secure`, `transient`, `sync`, `lazy`, `reactive`, `future`, `maybe`, `probable`, `virtual`, `mail`, `parallel`) are strictly lowercase at the type level.
- **`#bounded` summary inference:** Infers per-parameter bounds across functions, lifts preconditions to callers, warns on unused `#bounded` annotations (`[W-BOUNDED-UNUSED]`), and removes redundant runtime bounds checks when proved safe.
- **`#export`, `#document`, `#manifest`, and `#platform_*`:** Adds explicit symbol exports, documentation/manifest annotations, and compile-time platform conditional blocks.
- **Bounded varargs (`T...N`) and unqualified intra-class calls:** Supports fixed-upper-bound variadic parameters and lets methods inside a class call sibling methods without repeating the class prefix.
- **Exact Q32.32 fixed-point (`fix64`), `vec2<fix64>`..`vec4<fix64>`, `Math.rebase`, and `bit2`:** Completes the `bit1..bit64` bit-lane family, adds deterministic Q32.32 fixed-point math and generic vectors with camera-relative `Math.rebase(pos, origin)` conversion to floating-point vectors, and lowers them to CPU and GPU targets. `Math.rebase`, `Math.toRadians`, and `Math.toDegrees` are implemented in pure Vex in `core/lang/Math.vex`.
- **`Relational` cold registry:** Provides a built-in cold key/field store (`define`, `get`, `set`, `has`, `fields`) backed by `VexReTable` and 16-byte generational handles.

### Compiler, Runtime & Backends

- **Native ARM64 `MH_OBJECT` emitter and zero-Clang build:** Adds `vexc obj`, `vexc build --native`, and `vexc run --native` to emit relocatable ARM64 `.o` files and link executables directly with `/usr/bin/ld` without invoking `clang` or `cc`.
- **ARM64 NEON 128-bit auto-vectorizer:** Detects counted slice loops over `f64[]`, `fix64[]`, `i64[]`/`u64[]`, and `i32[]`/`u32[]` (maps, AXPY, sum reductions, dot products) and emits guarded 128-bit NEON loops with bounds and overlap checks plus scalar tail fall-through.
- **`.vexc` v0.2 bytecode and GC-free VM:** Introduces the `.vexc` v0.2 format with verifier and hotloader, plus standalone runners (`vexrun`, `vexrun-gpu`, `vexrun-script`).
- **Embedded ARM64 JIT and direct Mach-O export:** Adds an ARM64 machine code encoder, an embedded JIT with untrusted proof gating, and direct ad-hoc signed ARM64 Mach-O executable export.
- **Compactor and ARM64 macOS backend:** Adds bytecode compaction (read, write, emit) and ARM64 macOS lowering.
- **RFC 8032 Ed25519 signing:** Adds `keygen`, `sign`, and `verify` CLI commands with `VXSG` trailer verification for compiled `.vexc` artifacts.
- **Capability-gated IO, IPC, and GPU hooks:** Gates file/process/pipe IPC and GPU operations behind explicit host capabilities.
- **`#discrete` GPU kernel emission:** Lowers `#discrete` kernels to Metal, GLSL, and SPIR-V with threadgroup dimension metadata and `fix64`/`vec*q` support.
- **`#extern` `.rs` and `.framework` linking:** Links Rust `cdylib` crates via `rustc` and Apple `.framework` targets directly from the CLI.
- **Unified C23 frontend (`vex_front`):** Exposes a single reusable frontend entry point for the compiler and tooling.
- **Self-hosted `doctor-vex` verifier:** Verifies `.vexc` v0.2 bytecode and `#bounded` contracts using Vex itself.
- **Proof tightening and backend hardening:** Tightens `[PROOF]` checks for bounds, shifts, divisors, and CFG paths; adds regressions for traps, non-LIFO heap paths, and seeded VM/JIT/Mach-O differential checks.

### Tooling

- **Pure C23 Language Server (`vex-lsp`):** Replaces the earlier Python LSP with a standalone C23 JSON-RPC 2.0 server built on `libvex_front.a`, providing live diagnostics, document symbols, hover with Javadoc, go-to-definition, signature help, and dot-member completion.
- **Expanded `vexc` CLI:** Adds `compile`, `dump`, `vm`, `obj`, `build --native`, `run --native`, `keygen`, `sign`, and `verify` subcommands.
- **JetBrains installer (`install_ij.sh`):** Adds an installer script wiring TextMate and `vex-lsp` into JetBrains IDEs.

## [0.1.3] -- 2026-12-11

- **`instance/` single-source word tables:** Consolidates all keywords, annotations, operators, primitives, and built-in methods under `compiler/c23/instance/`.
- **`substrate/` static footprint analyzer:** Computes 64-bit struct layouts, call-graph `min..max` stack and heap/arena bounds, and whole-app footprint via `vexc footprint` or `--substrate`.
- **`bytes == u64` equivalence:** Lets `bytes` and `u64` interoperate transparently without casts.
- **`rgba8` and `color` primitives:** Adds 4-byte packed `rgba8` (`0xRRGGBBAA`) and 16-byte `color` (`VexColor` float RGBA) with hex literals and explicit casts between them.
- **`#closeable` enforcement:** Requires `#override bool close(self)` on `#closeable` classes and rejects unclosed locals (`[UNCLOSED]`), double close (`[DOUBLE-CLOSE]`), and use-after-close (`[CLOSEABLE]`).
- **Chained declaration initializers:** Supports chained assignment in both module-level and local declarations (for example, `i32 x = y = z = 42;`).
- **Modular `compiler/c23/` layout:** Splits the compiler into phase-based directories (`base/`, `instance/`, `diag/`, `ast/`, `lex/`, `parse/`, `overseer/`, `mir/`, `doctor/`, `check/`, `substrate/`, `emit/`, `cli/`) with a thin 12-line `main.c`.

## [0.1.2] -- 2026-12-10

- **`mail<T>` lock-free triple-buffer:** Adds a runtime and language primitive for lock-free single-producer/single-consumer message passing.
- **`overseer` and `doctor` phases:** Introduces module resolution/oversight (`overseer`) and static ownership, region, and lifetime analysis (`doctor`).
- **`#handle`, `virtual<T>`, and PascalCase generics:** Adds handle annotations, virtual dispatch wrappers, PascalCase generic syntax, and stricter `#discrete` checks.
- **ObjC `#intrinsic` ABI lowering:** Supports direct lowering of Objective-C intrinsic calls.
- **Generated diagnostic catalog:** Adds `compiler.properties` with 413 (and counting) `ENFORCED` entries, generated diagnostic/trap headers, and a catalog reproducer verifier.
- **`UTF8-BOUND` string slicing trap:** Rejects `vex_str_slice` indices that land inside a multi-byte UTF-8 continuation sequence.
- **Relaxed syntax rules:** Allows `//` comments and empty char literals, downgrades style errors to warnings, and removes naming-convention blocks.
- **Corpus reorganization:** Splits compiler tests into `err/`, `feature/`, and `example/` suites.

## [0.1.1] -- 2026-12-07

- **`vexc` v1.2 compiler:** First lexer, parser, checker, C23 emitter, and CLI.
- **C23 runtime and OS shim:** Adds `vex_runtime` and `vex_os_shim` foundation libraries.
- **Language specs and corpus:** Adds v1.2 specs, rules, positive fixtures, 27 negative rule fixtures, and the native `core.re` verification suite.
- **Editor bundle:** Adds TextMate syntax highlighting, initial Python LSP, and CLion installer.

## [0.1.0] -- 2026-12-06

- **Initial repository setup:** Base project layout for `vexlang`.
