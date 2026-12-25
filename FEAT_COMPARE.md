# vexlang Cross-Language Feature & Architecture Comparison

Honest, code-verified feature and compiler-architecture comparison between **vexlang** (`.vex`, v0.1.5) and **19 languages** split into three categories per section so tables stay readable and apples-to-apples:
- **Systems Languages (7):** **C23/C99**, **C++23**, **Rust**, **Zig**, **Odin**, **Jai**, and **Swift**.
- **General-Purpose Languages (9):** **C# 14** (.NET 10 / NativeAOT), **Java 25** (LTS + Panama FFM), **Kotlin 2.x** (JVM / Native / KMP), **Go**, **D**, **Nim**, **Mojo 1.0**, **Python 3.13**, and **TypeScript** (5.x).
- **Agentic / AI-Era Languages (3):** **Blood** (Anomaly, pre-alpha), **Rattle** (Anthropic, Dec 2026 research preview), and **MoonBit** (IDEA).

> [!WARNING]
> **Notice there are no cherry-picked benchmarks here?** That is by design -- this document is about language design, safety guarantees, and compiler capabilities, not "benchmark slop." Headlines like "Language X is faster than Rust/C" usually compare LLVM against a custom backend, checked loops against unchecked loops, or one microkernel in isolation. Early v0.1.5 numbers are a moving target anyway; the compiler gets faster as we close gaps in the backend and language design. (Reproducible head-to-head timing belongs in a separate source-only harness with identical code and hardware.)

This document expands on [FEATURES.md](FEATURES.md) by breaking out return semantics, two-way overloading, parameters and `param` packs, bounds/static/runtime checks, error handling and live stack traces, `arr.range`, pointers/handles/addresses, encapsulation (`private`/`internal`, `#getter`/`#setter`) and fluent method chaining, in-language shaders, metaprogramming/annotations, recursive SoA, Thread Doctor, and backend optimization architecture. Every **vexlang** claim is grounded directly in `language/compiler/c23/`, `language/runtime/`, `library/core/`, `spec/LANGUAGE.md`, `spec/WARNINGS.md`, and `KNOWN_GAPS.md`.

## Legend & Honesty Baseline

- **Yes** -- implemented and verified in `vexc` today (VM `--interp`/`--jit` + native ARM64 Mach-O where applicable).
- **Partial** -- works in specific forms or targets, with explicit boundaries noted in the cell.
- **No** -- intentionally omitted or not yet implemented.
- **v0.1.5 reality check:** vexlang is pre-v1 (macOS ARM64 primary; x86-64 JIT, Linux Vulkan, Windows DX12, and self-hosting are still pending). Where Systems, General-Purpose, or Agentic languages beat vexlang today, this document says so plainly.

---

## 1. Overloading, Overriding, Return Semantics & Scalar Overloading

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Parameter overloading** | **Yes** -- same class, disambiguated by param types/arity (`__ov_<params>__r_<ret>` mangling) | **No** (`_Generic` macro dispatch only) | **Yes** -- full ADL + overload resolution | **No** (distinct names or traits) | **No** (`comptime` type params or distinct names) | **Yes** -- explicit `proc { a, b }` overload groups | **Yes** -- procedure overloading | **Yes** -- param types + argument labels |
| **Two-way (return-type) overloading** | **Yes** -- disambiguates by both param types AND expected return type (`decl`, `assign`, `return`, `cast`, field/index store, nested arg); unconstrained ties fail `[OVERLOAD]` | **No** | **No** (return type excluded from overload resolution) | **Partial** -- trait methods (`From`/`Into`/`collect`) infer from expected return type | **No** | **No** (params only) | **No** (params only) | **Yes** -- return-type overloading from context (can cause slow type-checker backtracking) |
| **Readability marker for overloads** | **Yes (warn)** -- `#overload` recommended; omitting emits non-fatal `[W-OVERLOAD]` | **No** | **No** | **No** | **No** | **Yes (forced)** -- must group explicitly in `proc { ... }` | **No** | **No** |
| **Method overriding** | **Yes** -- single-chain `abstract class` + optional `#override` (verifies superclass signature) | **No** (manual vtables) | **Yes** -- `virtual` + `override` (`final` to seal) | **Partial** -- trait default method overrides (no class inheritance) | **No** (manual vtables) | **No** (no classes) | **No** (no classes) | **Yes** -- `override` required on class methods |
| **Operator overloading** | **Partial** -- allow-listed built-ins (scalars, `vecN<T>`, `matN<T>`, `matN<T> * vecN<T>` where `lDim == rDim`, scalar broadcast, `string +`); `rect<T>` forbids raw math ops; no arbitrary user class ops | **No** | **Yes** -- nearly all operators | **Yes** -- via `core::ops` traits | **No** (intentionally omitted) | **No** (built-in for vectors/matrices/complex) | **Yes** -- `operator +` etc. | **Yes** -- custom + overloaded operators |
| **Return semantics & explicit discard** | **Strict** -- void returns `fn`; ignoring any non-void return fails `[DISCARD]` unless written `(fn) expr;`; `try<T>` accepts plain `T` or `Error` returns; single return value (no tuples) | Silent discard unless `[[nodiscard]]` (C23); single return | Silent discard unless `[[nodiscard]]`; `std::tuple` for multi-return | Silent discard unless `#[must_use]`; native tuples `(A, B)` | **Strict** -- ignoring any non-void return is a compile error (`_ = expr`); tuples `.{ a, b }` | Silent unless `@(require_results)`; native multi-return `-> (A, B)` | Silent unless `#must`; native multi-return `-> A, B` | Warns on unused return unless `@discardableResult`; labeled tuples |
| **Implicit numeric widening** | **Partial** -- literals inherit target type with zero casts (`u32 x = 8`), typed variable conversion requires explicit cast | Implicit promotions (often bug-prone) | Implicit conversions + complex ranking rules | **No** (explicit `as` / `From`) | **Partial** -- lossless comptime/peer-type widening only | **Partial** -- untyped constants adapt; explicit casts on typed vars | **Partial** -- opt-in autocast (`xx`) | **No** (literals adapt via protocols; explicit conversions on vars) |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Parameter overloading** | **Yes** (same class) | **Yes** -- params + `ref`/`in`/`out` | **Yes** -- param types/arity | **Yes** -- params + default values | **No** (distinct names) | **Yes** -- param + template overloads | **Yes** -- param overloading + UFCS | **Yes** -- `@overload` / param overloading | **No** (runtime `@singledispatch` or typing `@overload` stubs only) | **Partial** -- multiple type signatures above one JS implementation body |
| **Two-way (return-type) overloading** | **Yes** (param + return) | **No** | **No** | **No** | **No** | **No** | **No** (generic return inference only) | **No** | **No** | **No** |
| **Readability marker for overloads** | **Yes (warn)** (`#overload`) | **No** | **No** | **No** | **No** | **No** | **No** | **No** | **Partial** (`@typing.overload` on stubs) | **No** |
| **Method overriding** | **Yes** (`abstract class` + `#override`) | **Yes** -- `virtual` + `override` | **Yes** -- virtual by default + `@Override` | **Yes** -- `final` by default (`open` + required `override`) | **No** (interfaces + embedding) | **Yes** -- `override` required | **Partial** -- deprecated `method` dispatch | **No** (structs + traits) | **Yes** -- dynamic method override (`@override` in 3.12+) | **Yes** -- `override` keyword (`noImplicitOverride`) |
| **Operator overloading** | **Partial** (allow-listed built-ins) | **Yes** -- `operator +` + C# 14 compound ops | **No** (`String +` only) | **Yes** -- fixed named `operator fun` (`plus`, `get`, `invoke`, etc.) | **No** | **Yes** -- `opBinary` / `opUnary` | **Yes** -- custom + overloaded ops | **Yes** -- dunder methods (`__add__`) | **Yes** -- dunder methods (`__add__`, etc.) | **No** |
| **Return semantics & explicit discard** | **Strict** (`fn` void, `(fn)` discard, single return) | Silent discard; `ValueTuple` multi-return | Silent discard; single return (`record`) | Silent discard (`Unit` void; `@MustUseReturnValues` opt-in in 2.x); `Pair`/`data class` destructuring | Silent discard (linters check `error`); native multi-return `(T, error)` | Silent discard; `Tuple` library | **Strict** -- unused non-`void` return requires `discard expr`; native `tuple` | Silent discard; `Tuple[...]` multi-return | Silent discard (`None` default); tuple unpack | Silent discard (`void`/`undefined`); tuple arrays |
| **Implicit numeric widening** | **Partial** (literals adapt; explicit var casts) | **Yes** -- lossless widening + `implicit operator` | **Yes** -- implicit primitive widening | **No** (explicit `.toLong()`/`.toDouble()`; literals adapt) | **No** (untyped constants adapt; explicit typed casts) | **Yes** -- C-like promotions | **Partial** -- lossless int widening + `converter` | **Partial** -- explicit + `@implicit` constructors | **Yes** -- arbitrary-precision `int` -> `float` -> `complex` | **N/A** (single IEEE-754 `number` + `bigint`) |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Parameter overloading** | **Yes** (same class) | **No** (distinct names + traits/effects) | **No** (Rust-like explicit names & traits) | **No** (distinct names + traits; method receivers on types) |
| **Two-way (return-type) overloading** | **Yes** (param + return) | **No** | **No** | **No** (generic return type inference on traits) |
| **Readability marker for overloads** | **Yes (warn)** (`#overload`) | **No** | **No** | **No** |
| **Method overriding** | **Yes** (`abstract class` + `#override`) | **No** (structs + traits) | **No** (structs + traits) | **Partial** -- trait default method implementations (no class inheritance) |
| **Operator overloading** | **Partial** (allow-listed built-ins) | **Partial** (trait-based ops) | **Partial** (Rust-style trait ops) | **Yes** -- trait-based operator overloading (`Add`, `Eq`, etc.) |
| **Return semantics & explicit discard** | **Strict** (`fn` void, `(fn)` discard, `try<T>` plain returns) | Explicit effectful returns (`fails E` / `needs`); tuples supported | Rust-like expression returns + tuples; contract-checked `ensures` | Expression-oriented returns; warns on unused non-`Unit` values (`ignore(...)`); native tuples |
| **Implicit numeric widening** | **Partial** (literals adapt; explicit var casts) | **No** (explicit conversions) | **No** (explicit conversions for proof soundness) | **No** (explicit `.to_int64()` etc.; literals adapt to expected type) |

### Scalar & Native Primitive Overloading in vexlang

With two-way overloading live in `vexc`, a class can declare all four combinations of `f32`/`f64` (or any distinct primitive pair) without forcing caller-side casts:

```vex
#overload f32 sin(f32 x) { ... }
#overload f32 sin(f64 x) { ... }
#overload f64 sin(f64 x) { ... }
#overload f64 sin(f32 x) { ... }
```

| Primitive / Type Family | Works in Two-Way Overloading Today? | Notes & Design Rule |
| :--- | :--- | :--- |
| **`f32`, `f64`, `f16`, `b16`** | **Yes** (compiler + mangler) | Verified end-to-end in `TwoWayOverloadTest.vex`. `Math`/`FastMath`/`StrictMath` can adopt 4-way overloads cleanly. |
| **`u8..u128`, `i8..i128`, `bytes`** | **Yes** (compiler + mangler) | Exact width + sign are encoded in the mangled signature (`__ov_u32__r_u64`). Bare integer literals across wide overload sets can tie and require a typed binding or cast. |
| **`fix64` (Q32.32), `fix128` (Q64.64)** | **Yes** (compiler + mangler) | `Math` overloads `rebase` across `vec2/3/4<fix64>`; `fix64` <-> `f32`/`f64` math overloads need no `sinFix64` name spam. |
| **`bit1..bit64`, `rgba8`, `color`, `utf8`, `bool`** | **Yes** (compiler + mangler) | Distinct primitive names mangle cleanly without colliding with `u32` or `f32`. |
| **`vec2..4<T>`, `mat2..4<T>`, `rect<T>`** | **Yes** | Distinct generic instantiations (`vec2<f32>` vs `vec2<fix64>`) resolve cleanly. |
| **Owned `array<T>` parameters** | **Yes** (compiler + mangler) | Generic element types are preserved in `#overload` resolution and mangling (`__ov_array_gu32` vs `__ov_array_gf32`), matching slices `T[]`. |
| **Where overloading stops paying off** | **Design rule** | Use two-way overloads for 2x2 / 3x3 domain pairs (`f32`/`f64`/`fix64`, unit/color conversions, `parse`). Use `#scalar T` generics for width-polymorphic helpers across all 10 integer widths. |

---

## 2. Parameters (`param`), Variadics & Parameter Stacking

`param` has two distinct forms in vexlang: **tagged unions with payloads** (`param Shape { circle(f64 radius), square(f64 side) };`, 16-byte register-pair ABI, exhaustive `switch`) and **flat zero-tag uniform packs** (`param FireParams { (u32, u32, f32) uniforms; }`, naturally-aligned little-endian `u8[]` lowering directly to GPU constant buffers).

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Tagged-union `param` payloads** | **Yes** -- 16-byte register-pair ABI, exhaustive `switch` | **No** (manual tagged `union`) | **Partial** (`std::variant`) | **Yes** -- algebraic `enum` | **Yes** -- `union(enum)` | **Yes** -- tagged `union` | **Partial** -- manual tagged union | **Yes** -- `enum` with associated values |
| **Flat zero-tag `param` packs** | **Yes** -- naturally-aligned little-endian `u8[]` on CPU, lowers directly to `[[buffer(0)]]` (MSL), `std140` (GLSL), and `addrspace(2)` (AIR) | **No** (manual `struct` + `alignas`) | **No** (manual `struct` + `alignas`) | **No** (`#[repr(C)] struct` + `bytemuck`) | **No** (`extern`/`packed struct`) | **No** (`struct #packed` / `#align`) | **No** (plain `struct`) | **No** (C-interop `struct`) |
| **Anonymous inline param destructuring** | **Yes** -- `FireParams.uniforms(u32 w, u32 h, f32 t) p` or `param(u32 w, u32 h) p` binds flat pack fields directly in signature | **No** | **No** (structured bindings in body only) | **Partial** -- pattern destructuring in params (`Foo { a, b }: Foo`) | **No** | **No** | **No** | **No** |
| **Shared-type parameter stacking (`a, b: T`)** | **No** -- explicit type per param (`u32 a, u32 b`) | **No** (`int a, int b`) | **No** (`int a, int b`) | **No** (`a: u32, b: u32`) | **No** (`a: u32, b: u32`) | **Yes** -- `a, b, c: u32` | **Yes** -- `a, b, c: u32` | **No** (`a: UInt32, b: UInt32`) |
| **Chained / stacked variable init** | **Partial** -- module vars allow `u32 a = b = 0;` and `for (u32 i = 0, u32 j = n; ...)`; locals declare one var per statement | **Yes** (`int a = 0, b = 0;`) | **Yes** (`int a = 0, b = 0;`) | **Partial** -- tuple destructuring `let (a, b) = (0, 0);` | **No** (one binding per `const`/`var`) | **Yes** (`a, b := 0, 0`) | **Yes** (`a, b := 0, 0`) | **Yes** (`let (a, b) = (0, 0)`) |
| **Variadic & bounded variadic params** | **Yes** -- trailing `T... args` (`T[]` slice) + **bounded variadics** `T...N` (max `N` args enforced at compile time) | **Partial** -- untyped C `...` (`va_list`, unsafe) | **Yes** -- parameter packs (`Args...`) + C `...` | **No** (macros only; C-variadic in `extern "C"`) | **No** (comptime tuple `anytype`) | **Yes** -- `..T` (typed slice) | **Yes** -- `..T` (typed slice) | **Yes** -- `T...` (typed array) |
| **Default & named arguments** | **No** (use overloads or `param` packs) | **No** (designated struct init `{ .a = 1 }`) | **Partial** -- default args yes; no named args | **No** (builder / struct literal) | **No** (anonymous struct `.{ .a = 1 }`) | **Yes** -- both default and named args | **Yes** -- both default and named args | **Yes** -- both default and named labels |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Flat zero-tag `param` packs** | **Yes** (CPU + GPU `param`) | **No** (`[StructLayout] struct`) | **No** (Panama `MemoryLayout`) | **No** (`data class` / `ByteBuffer`) | **No** (plain `struct`) | **No** (`align(N) struct`) | **No** (`{.packed.}` `object`) | **No** (plain `struct`) | **No** (`struct.pack`) | **No** (`DataView` / `TypedArray`) |
| **Anonymous inline param destructuring** | **Yes** (`param(...) p`) | **No** (deconstruction in body only) | **No** (record patterns in `switch` only) | **Partial** -- lambda param destructuring `{ (a, b) -> ... }` (body for `fun`) | **No** | **No** | **No** | **No** | **No** (removed in Py3) | **Yes** -- `fn({ a, b }: Opts)` object/array param destructuring |
| **Shared-type parameter stacking (`a, b: T`)** | **No** | **No** | **No** | **No** (`a: Int, b: Int`) | **Yes** -- `a, b, c uint32` | **No** | **Yes** -- `a, b, c: uint32` | **No** | **No** | **No** |
| **Chained / stacked variable init** | **Partial** (module + `for`) | **Yes** (`int a = 0, b = 0;` + tuple) | **Yes** (`int a = 0, b = 0;`) | **Partial** -- destructuring `val (a, b) = pair` | **Yes** (`a, b := 0, 0`) | **Yes** (`int a = 0, b = 0;`) | **Yes** (`var a, b = 0`, tuple unpack) | **Partial** (tuple unpack) | **Yes** (`a = b = 0`, tuple unpack) | **Yes** (`let a = 0, b = 0;` + destructuring) |
| **Variadic & bounded variadic params** | **Yes** (`T...` + bounded `T...N`) | **Yes** -- `params ReadOnlySpan<T>` / `params T[]` | **Yes** -- `T... args` (allocates array) | **Yes** -- `vararg args: T` + `*arr` spread | **Yes** -- `args ...T` (slice) | **Yes** -- typed `T[] args...` + template variadics | **Yes** -- `varargs[T]` | **Yes** -- `*args: T` / variadic packs | **Yes** -- `*args`, `**kwargs` | **Yes** -- `...args: T[]` + tuple rest types |
| **Default & named arguments** | **No** | **Yes** -- default + named | **No** (overloads / builders) | **Yes** -- first-class default + named args | **No** | **Partial** -- default + named | **Yes** -- default + named | **Yes** -- default + named | **Yes** -- default, keyword-only (`*`), positional-only (`/`) | **Partial** -- default args yes; options object idiom for named |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Tagged-union / algebraic payloads** | **Yes** (`param` + `coexist`) | **Yes** -- algebraic `enum` | **Yes** -- Rust-like `enum` | **Yes** -- algebraic `enum` |
| **Flat zero-tag GPU `param` packs** | **Yes** (CPU + GPU `param`) | **No** (plain structs) | **No** (explicit layout structs) | **No** (structs / `#valtype`) |
| **Inline param destructuring** | **Yes** (`param(...) p`) | **No** | **Partial** (Rust-style pattern params) | **No** (match in body) |
| **Shared-type parameter stacking** | **No** | **No** (`a: T, b: T`) | **No** (`a: T, b: T`) | **No** (`a : T, b : T`) |
| **Variadic & bounded variadic params** | **Yes** (`T...` + bounded `T...N`) | **No** (slices) | **No** (slices) | **Partial** (`..` spread / array literals; no C variadics) |
| **Default & named arguments** | **No** | **No** | **No** | **Yes** -- labeled (`label~ : T`) and optional (`label? : T`) args |

---

## 3. Bounds, Static Proofs & Runtime Checks

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Runtime bounds checks** | **Yes (always-on)** -- active even at `-O2`; Doctor proof bits (`PROVED_BOUNDS`/`PROVED_SLICE`) elide proven checks, unproved traps outlined cold | **No** (UB) | **Partial** (`[]` unchecked; `.at()` checked; C++26 hardened stdlib opt-in) | **Yes (always-on)** -- LLVM elides proven loops; `get_unchecked` in `unsafe` | **Partial** -- on in Debug/ReleaseSafe; off in ReleaseFast | **Yes (default on)** -- `#no_bounds_check` opt-out | **Yes (default on)** -- `#no_abc` opt-out | **Yes (always-on)** -- unchecked ops require explicit `unsafe` |
| **Range / loop bounds proofs** | **Yes** -- `arr.range` & `[arr.range, step]` carry built-in Doctor `0 <= i < arr.len` proofs; `#bounded` marks slice params for proof propagation | **No** | **No** (optimizer best-effort only) | **Yes** -- iterator adapters (`iter()`) & LLVM SCEV/range proofs | **Partial** -- LLVM range analysis on slices | **No** (LLVM backend best-effort) | **No** | **Partial** -- SIL/LLVM range elimination |
| **Divisor & domain check contracts** | **Yes** -- `#nonzero` (feeds `PROVED_DIV`), `#absolute` (`>= 0` domain proof), plus always-on div/mod-by-zero runtime trap | **No** (UB on div-by-zero) | **No** (UB on div-by-zero) | **Partial** -- `NonZero<T>` wrapper type + runtime panic on div0 | **No** (safety-checked UB in Debug/ReleaseSafe) | **No** (hardware trap / check) | **No** | **No** (runtime trap on div0) |
| **Non-null & liveness contracts** | **Yes** -- `#notnull` + `[NULL]` + `PROVED_LIVE` + flow-sensitive `if (obj)` narrowing | **No** (`_Nonnull` clang ext only) | **No** (`gsl::not_null` library) | **Yes** -- references are non-null by type | **Yes** -- pointers non-null by default (`?*T` nullable) | **No** (pointers nullable) | **No** (pointers nullable) | **Yes** -- non-optional types cannot be `nil` |
| **Resource cleanup contracts** | **Yes** -- `#closeable` enforces `#override bool close(self)` and statically proves every local handle is closed on all paths (`[CLOSEABLE]`) | **No** | **Yes** -- RAII destructors (automatic, not explicit close check) | **Yes** -- `Drop` trait (automatic; no linear `must_close` yet) | **Partial** -- `defer` / `errdefer` (manual discipline) | **Partial** -- `defer` (manual) | **Partial** -- `defer` (manual) | **Partial** -- `~Copyable` `consuming func close()` |
| **Zero-length / overflow / NaN diagnostics** | **Yes** -- `Array()` zero-arg emits `W-MEM-009`; always-on signed overflow & NaN/Inf faults | **No** (signed overflow UB) | **No** (signed overflow UB) | Signed overflow traps in Debug, wraps in Release (`checked_*` explicit) | Signed overflow traps in Debug/ReleaseSafe, UB in ReleaseFast | Wrapping arithmetic (no trap by default) | Wrapping arithmetic | Signed overflow traps always (`&+` for wrapping) |
| **Formal `requires`/`ensures` contracts** | **No** (annotations + Doctor dataflow proofs, not arbitrary math predicates) | **No** | **No** (C++26 contracts coming, runtime/assume) | **No** (external `Kani` / `Verus` / `Creusot`) | **No** (`std.debug.assert`) | **No** (`assert`) | **No** (`assert`) | **No** (`precondition` / `assert`) |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Runtime bounds checks** | **Yes (always-on, Doctor-elided)** | **Yes** -- always-on (JIT BCE elides proven loops) | **Yes** -- always-on (C2 JIT BCE) | **Yes** -- always-on (JVM JIT / LLVM BCE on Native) | **Yes** -- always-on (compiler BCE) | **Yes** -- on by default (`-boundscheck=off` opt-out) | **Yes** -- on by default (`-d:danger` off) | **Partial** -- safe collections check; raw pointers unchecked | **Yes** -- always-on (`IndexError`) | **No** (JS out-of-bounds array read returns `undefined`; `noUncheckedIndexedAccess` TS check) |
| **Range / loop bounds proofs** | **Yes** (`arr.range`, `#bounded`) | JIT pattern recognition (`i < arr.Length`) | JIT range-check elimination | `arr.indices` range (`0..arr.lastIndex`), JIT/LLVM BCE | Compiler BCE (`i < len(s)`, `range`) | Optimizer best-effort | Optimizer best-effort | MLIR/LLVM loop analysis | **No** (runtime check every index) | **No** |
| **Divisor & domain contracts** | **Yes** (`#nonzero`, `#absolute`, div0 trap) | Runtime `DivideByZeroException` | Runtime `ArithmeticException` (ints) | Runtime `ArithmeticException` + `require()`/`check()` preconditions | Runtime `panic` on int div0 | Runtime trap + `in { assert(...); }` contracts | **Yes** -- `range[0..N]` subrange types (compile + runtime checked) | Runtime / `debug_assert` | Runtime `ZeroDivisionError` | **No** (`1 / 0 === Infinity`) |
| **Non-null & liveness contracts** | **Yes** (`#notnull`, `[NULL]`, `if (obj)`) | **Partial** -- nullable ref warnings (`T?`) | **No** (annotations like `@NonNull` external) | **Yes** -- non-null by default (`T` vs `T?`) + smart casts | **No** | **No** | **Partial** -- `not nil` opt-in | **Yes** -- `Optional[T]` | **Partial** -- `mypy`/`pyright` `T \| None` hints | **Yes** -- `strictNullChecks` + flow narrowing |
| **Resource cleanup contracts** | **Yes** (`#closeable` static proof) | **Partial** -- `IDisposable` + Roslyn analyzer warnings (`using`) | **Partial** -- `AutoCloseable` + IDE warnings (`try-with-resources`) | **Partial** -- `.use { }` extension on `AutoCloseable` (convention, not statically forced) | **No** (`defer f.Close()` manual) | RAII structs + `scope(exit)` | `=destroy` + `defer` | RAII `__del__` + `with` | **Partial** -- `with` context managers (runtime, not statically required) | **Partial** -- `using` / `Disposable` (TS 5.2+, not statically forced) |
| **Formal `requires`/`ensures` contracts** | **No** (Doctor dataflow proofs) | **No** (`CodeContracts` deprecated) | **No** (`assert` only) | **Partial** -- `kotlin.contracts` (smart-cast & call-in-place effects, not math proofs) | **No** | **Yes (runtime)** -- built-in `in`/`out`/`invariant` contract blocks | **No** (`assert`) | **No** (`constrained` / `debug_assert`) | **No** (`assert`) | **No** (type predicates only) |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Runtime bounds checks** | **Yes (always-on, Doctor-elided)** | **Yes** -- always-on (LLVM BCE) | **Yes (proved away)** -- mathematical `requires` proofs erase bounds checks down to machine bytes | **Yes** -- always-on (Wasm/native checks) |
| **Range / loop bounds proofs** | **Yes** (`arr.range`, `#bounded`, `PROVED_BOUNDS`) | **Partial** -- LLVM loop range analysis + contract assertions | **Yes (formal)** -- cubical dependent-type proofs (AnTT) verify loop invariants | **Partial** -- experimental formal verification mode |
| **Divisor & domain contracts** | **Yes** (`#nonzero`, `#absolute`, `PROVED_DIV`) | **Yes (runtime)** -- `requires`/`ensures` contracts | **Yes (compile-time proved)** -- arbitrary `requires`/`ensures` proven statically | **Partial** -- runtime panics + experimental contracts |
| **Non-null & liveness contracts** | **Yes** (`#notnull`, `[NULL]`, `PROVED_LIVE`) | **Yes** -- `Option<T>` + origin-inferred lexical ownership | **Yes** -- Rust-like `Option<T>` + ownership | **Yes** -- `Option[T]` (`T?`), no null references |
| **Resource cleanup contracts** | **Yes** (`#closeable` static proof) | **Partial** -- lexical ownership + algebraic effects (`needs`) | **Yes** -- ownership / RAII | **Partial** -- GC for memory; manual/callback scoping for OS handles |
| **Formal / contract verification** | **Partial** -- built-in Doctor CFG dataflow proofs (fast, no theorem prover) | **Yes (dynamic/bounded)** -- runtime `requires`/`ensures` + built-in property testing & model checking (`pkg/verify`) | **Yes (full formal proof)** -- AnTT cubical dependent types + `x86-model/` machine-code verification | **Partial** -- experimental formal verification + built-in inline `test` & snapshot `inspect` |

---

## 4. Optionals, Nullability, Error Handling & Live Stack Traces

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Optional / nullable type** | **Yes** -- `maybe<T>` (`[MAYBE-EMPTY]` / `W-MEM-004`) + `#notnull` + `[NULL]` | **No** (raw nullable pointers) | **Partial** -- `std::optional<T>` opt-in; raw pointers nullable | **Yes** -- `Option<T>` enforced | **Yes** -- `?T` enforced (pointers non-null by default) | **Partial** -- `Maybe(T)` union; pointers nullable | **No** (raw nullable pointers) | **Yes** -- `T?` enforced everywhere |
| **Flow-sensitive null narrowing** | **Yes** -- `if (obj)` / `if (!obj)` narrows handles and `try<T>` across `then`/`else` branches | **No** | **No** | **Partial** -- `if let Some(x) = opt` binding | **Yes** -- `if (opt) \|val\|` capture | **No** | **No** | **Yes** -- `if let x` / `guard let x` |
| **Confidence / probabilistic wrapper** | **Yes** -- built-in `probable<T>` (`[PROB-RANGE]` in `[0.0, 1.0]`) | **No** | **No** | **No** (crate) | **No** | **No** | **No** | **No** |
| **Typed recoverable errors** | **Yes** -- `try<T>` (`T` + `Error`, `[TRY-UNCHECKED]`) & `coexist<T, *Error>` + exhaustive `switch`; 6 concrete `Error` subclasses (`Io`, `Net`, `Parse`, `Security`, `Gpu`, `State`) | Return codes / `errno` | Exceptions + `std::expected<T, E>` | **Yes** -- `Result<T, E>` | **Yes** -- error unions `E!T` (inferred error sets) | **Yes** -- multi-return `(T, Err)` | **Yes** -- multi-return `(T, bool/Err)` | **Yes** -- typed `throws(E)` (Swift 6) + `Result<T, E>` |
| **Concise error propagation** | **Yes** -- postfix `?` on `try<T>` (`[TRY-PROP]` with scoped auto-drops) + `if (res)` narrowing | Manual `if (rc < 0)` | Exceptions unwind; no `?` on `std::expected` | **Yes** -- `?` operator | **Yes** -- `try` / `catch` + `errdefer` | **Yes** -- `or_return` / `or_else` / `or_break` | Manual `if !ok return` | **Yes** -- `try` / `try?` / `do-catch` |
| **Live structured stack traces on errors** | **Yes** -- `StackFrame` (`file`, `line`, `col`, `className`, `methodName`) + `Error.frames()` / `frameCount()` / `getStackTrace()`; 64-deep thread-local trace stack skipped completely in `#hotcode`/`#discrete` (zero hot-loop cost); identical across `--interp`, `--jit`, and native ARM64 | **No** (`backtrace()` platform libc, no source/col without DWARF) | **Partial** -- C++23 `std::stacktrace` (requires debug symbols/lib) | **Partial** -- `std::backtrace::Backtrace` (opt-in, DWARF unwind) | **Yes** -- Error Return Traces in Debug/ReleaseSafe (no stack unwinding needed) | **No** (debuggers / `runtime.debug` manual) | **No** (stack trace on debug context) | **No** (thrown `Error` carries no stack trace by default) |
| **Scoped / branch-safe cleanup** | **Yes** -- auto-deconstruct locals + atomic `deconstruct(slot ? repl)` / null-safe `deconstruct(slot?)`; standalone `deconstruct` banned in `if`/`switch`/loops (`[LIFE-DECON]`) | **No** (`goto cleanup`) | **Yes** -- RAII destructors | **Yes** -- `Drop` trait | **Yes** -- `defer` / `errdefer` | **Yes** -- `defer` | **Yes** -- `defer` | **Yes** -- ARC + `defer` + `~Copyable` `deinit` |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Optional / nullable type** | **Yes** (`maybe<T>` + `#notnull`) | **Partial** -- `Nullable<T>` + `T?` warnings | **Partial** -- `Optional<T>` class; refs nullable | **Yes** -- `T` non-null vs `T?` nullable + `?.` / `?:` | **No** (nil pointers/interfaces) | **Partial** -- `Nullable!T` library | **Partial** -- `Option[T]` + `not nil` | **Yes** -- `Optional[T]` | **Partial** -- `None` + `T \| None` hints | **Yes** -- `T \| null \| undefined` (`strictNullChecks`) |
| **Flow-sensitive null narrowing** | **Yes** (`if (obj)` narrows) | **Yes** -- flow analysis + `is not null` | **Partial** -- `instanceof` pattern | **Yes** -- smart casts (`if (x != null)` / `if (x is Foo)`) | **No** | **No** | **No** | **Partial** -- explicit unwrap | **Partial** -- type-checker narrowing (`mypy`/`pyright`) | **Yes** -- strong control-flow type narrowing + `?.` / `??` |
| **Typed recoverable errors** | **Yes** (`try<T>` & `coexist<T...>`) | Unchecked exceptions | Checked + unchecked exceptions | Unchecked exceptions + `Result<T>` stdlib (`runCatching`) + `sealed` union idiom | **Yes** -- `(T, error)` multi-return | Exceptions (`nothrow` checked) | Exceptions (`{.raises: [...].}` tracked) | **Yes** -- typed `raises` (alt-return, zero unwind) | Unchecked exceptions (`try`/`except`) | Unchecked JS exceptions (`unknown` catch; Result libs opt-in) |
| **Concise error propagation** | **Yes** (`?` on `try<T>` + `if (res)`) | Exceptions unwind | Exceptions unwind | Exceptions unwind (no built-in `?` for `Result<T>`) | Manual `if err != nil { return ..., err }` | Exceptions unwind | Exceptions unwind | Automatic in `raises` functions | Exceptions unwind | Exceptions unwind |
| **Live structured stack traces on errors** | **Yes** (`StackFrame` + `Error.frames()`, zero overhead in `#hotcode`) | **Yes** -- `Exception.StackTrace` + `StackTrace` API (captured on throw) | **Yes** -- `Throwable.getStackTrace()` / `StackWalker` (captured on construct) | **Yes** -- `Throwable.stackTrace` (JVM/Native exception traces) | **No** (errors are plain values; `runtime.Stack()` manual) | **Yes** -- exception stack traces (with debug info) | **Yes** -- debug stack traces (`getStackTraceEntries()`) | **Partial** -- error messages; debug traces improving | **Yes** -- full `traceback` + `FrameSummary` objects | **Yes** -- `Error.stack` string (source-mapped via tooling) |
| **Scoped / branch-safe cleanup** | **Yes** (auto-deconstruct + `[LIFE-DECON]`) | **Yes** -- `using` / `IDisposable` | **Yes** -- `try-with-resources` | **Yes** -- `.use { ... }` + `try`/`finally` | **Yes** -- `defer` (function-scoped) | **Yes** -- RAII + `scope(exit/failure)` | **Yes** -- `defer` + `=destroy` | **Yes** -- RAII `__del__` + ASAP + `with` | **Yes** -- `with` + `try`/`finally` | **Partial** -- `using` + `try`/`finally` |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Optional / nullable type** | **Yes** (`maybe<T>` + `#notnull`) | **Yes** -- `Option<T>` | **Yes** -- `Option<T>` | **Yes** -- `Option[T]` (`T?`) |
| **Flow-sensitive null narrowing** | **Yes** (`if (obj)` narrows) | **Partial** -- pattern match / `if let` | **Partial** -- `match` / `if let` | **Partial** -- `match` / `if ... is Some(x)` |
| **Typed recoverable errors** | **Yes** (`try<T>` & `coexist<T...>`) | **Yes** -- typed algebraic effects (`fails E`, `needs` capabilities) | **Yes** -- `Result<T, E>` (Rust-style) | **Yes** -- `Result[T, E]` + first-class checked `raise` / `try` / `catch` (`suberror`) |
| **Concise error propagation** | **Yes** (`?` on `try<T>` + `if (res)`) | **Yes** -- effect propagation in signatures | **Yes** -- `?` operator | **Yes** -- automatic propagation in `raise` functions + `try?` / `try!` |
| **Live structured stack traces on errors** | **Yes** (`StackFrame` + `Error.frames()`, zero overhead in `#hotcode`) | **Partial** -- structured `--json` diagnostics & trace support evolving | **No** (focus is compile-time proof; minimal runtime) | **Partial** -- test/panic traces; `raise` values are lightweight errors |
| **Scoped / branch-safe cleanup** | **Yes** (auto-deconstruct + `[LIFE-DECON]`) | **Yes** -- origin-inferred lexical ownership + effect handlers | **Yes** -- Rust-like ownership / RAII | **Partial** -- GC manages memory; `defer` not primary |

---

## 5. Control Flow, `switch`, Loops & `arr.range`

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`switch` fallthrough** | **Zero fallthrough** (no `break;` needed) | Implicit fallthrough (`[[fallthrough]]`) | Implicit fallthrough (`[[fallthrough]]`) | **Zero fallthrough** (`match`) | **Zero fallthrough** | **Zero fallthrough** (explicit `fallthrough`) | **Zero fallthrough** (explicit `#through`) | **Zero fallthrough** (explicit `fallthrough`) |
| **Multi-case & one-liner arms** | **Yes** -- `case 1, 2: return 10; else: return 0;` (`default` removed) | Stacking `case 1: case 2:` only | Stacking `case 1: case 2:` only | **Yes** -- `1 \| 2 => 10, _ => 0` | **Yes** -- `1, 2 => 10, else => 0` | **Yes** -- `case 1, 2: ... case: ...` | **Partial** -- `case 1; #through; case 2;` | **Yes** -- `case 1, 2: ... default: ...` |
| **Supported `switch` types** | `int`, `utf8`, `string`, `enum`, `coexist<T...>`, `param` (compile-time minimal perfect hash for >=6 sparse `enum`/`string` labels, `#hotcode`-safe) | Integers / enums only | Integers / enums only | Any type | Integers, enums, tagged unions, ranges | Integers, strings, enums, tagged unions, types | Integers, enums, strings, types | Any `Equatable` / pattern type |
| **Exhaustiveness checking** | **Yes** on `enum`, `coexist<T...>`, and `param` (`[SWITCH]`) | **No** (`-Wswitch` warning only) | **No** (warning only) | **Yes** -- all `match` | **Yes** -- all `switch` | **Yes** -- `#partial switch` opt-out | **Opt-in** (`#complete`) | **Yes** -- all `switch` |
| **Deep destructuring & match guards** | **No** (flat value / `enum` / `coexist` / `param` cases) | **No** | **No** | **Yes** -- nested patterns + `if` guards | **Partial** -- payload capture `\|v\|` | **Partial** -- union payload binding | **No** | **Yes** -- nested patterns + `where` guards |
| **Loops & array index ranges** | `while` (`[INFINITE-LOOP]`) + `[0, n]`, `[0, n, step]`, **`arr.range` & `[arr.range, step]`** (with Doctor `0 <= i < arr.len` proof), foreach, C-style (`[FOR-STEP]`) | `for`, `while`, `do-while` | `for`, range-`for`, `while`, `do-while` | `loop`, `while`, `for i in 0..a.len()` / `.iter().enumerate()` | `for (a, 0..)` multi-object `for` + `while` | Unified `for` (`for i in 0..<len(a)`, `for v, i in a`) | `for a` (implicit `it`/`it_index`) + `while` | `for i in a.indices` (bounds-tied range!), `while`, `repeat-while` |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`switch` fallthrough** | **Zero fallthrough** | **Zero fallthrough** (`goto case` explicit) | **Zero fallthrough** in `->` switch | **Zero fallthrough** (`when` expression) | **Zero fallthrough** (explicit `fallthrough`) | Explicit `goto case` | **Zero fallthrough** (`case`) | **No** `switch`/`match` yet | **Zero fallthrough** (`match`/`case`, 3.10+) | Implicit fallthrough (JS legacy; requires `break`/`return`) |
| **Multi-case & one-liner arms** | **Yes** (`case 1, 2: ... else:`) | **Yes** -- `1 or 2 => 10, _ => 0` | **Yes** -- `case 1, 2 -> 10; default -> 0;` | **Yes** -- `1, 2 -> 10; else -> 0` + `in 3..5 ->` | **Yes** -- `case 1, 2: ... default:` | **Yes** -- `case 1, 2:` + ranges | **Yes** -- `of 1, 2: ... else:` | **No** | **Yes** -- `case 1 \| 2: ... case _:` | Stacking `case 1: case 2:` only |
| **Supported `switch` types** | `int`, `utf8`, `string`, `enum`, `coexist`, `param` | Any type (records, lists, patterns) | Primitives, `String`, `enum`, sealed/records | Any type (`is Type`, `in range`, values, subject-less `when`) | Any comparable + `type switch` | Integers, chars, `string`, `enum` | Ordinals, `enum`, `string`, ranges | **No** | Any value / class / mapping / sequence | Any JS value (`===` equality) |
| **Exhaustiveness checking** | **Yes** (`enum`, `coexist`, `param`) | **Partial** -- warning on switch expressions | **Yes** -- `sealed` & `enum` switch expressions | **Yes** -- enforced on `sealed`, `enum`, `Boolean` in `when` | **No** (external linters) | **Opt-in** (`final switch`) | **Yes** -- `enum`/ordinals | **No** | **Partial** -- static checkers (`assert_never`) | **Partial** -- `never` idiom in `default:` |
| **Deep destructuring & match guards** | **No** | **Yes** -- nested property/list patterns + `when` | **Yes** -- nested record patterns + `when` | **Partial** -- `when` guard conditions (`is Foo if cond ->`, Kotlin 2.1+); no deep nested destructuring | **No** | **No** | **No** (macros) | **No** | **Yes** -- nested structural patterns + `if` guards | **No** (destructuring in assignments/params only) |
| **Loops & array index ranges** | `while` + `arr.range`, `[arr.range, step]`, `[0, n]`, foreach, C | `for`, `foreach`, `while`, `do-while` | `for`, enhanced `for`, `while`, `do-while` | `for (i in a.indices)`, `0..<n step 2`, `while`, `do-while` | Unified `for` (`for i, v := range a`, `for i := range n`) | `for`, `foreach (i, v; a)`, `while` | `for i in 0..<a.len`, `pairs(a)`, `while` | `for i in range(len(a))`, `while` | `for i in range(0, len(a), step)`, `enumerate(a)`, `while` | `for`, `for..of`, `for..in`, `while`, `do-while` |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **`switch` / `match` fallthrough** | **Zero fallthrough** | **Zero fallthrough** (`match`) | **Zero fallthrough** (`match`) | **Zero fallthrough** (`match`) |
| **Multi-case & exhaustiveness** | **Yes** (`case 1, 2:`, exhaustive `enum`/`coexist`/`param`) | **Yes** -- exhaustive `match` | **Yes** -- exhaustive `match` | **Yes** -- exhaustive `match` with or-patterns (`1 \| 2 => ...`) |
| **Deep destructuring & guards** | **No** | **Yes** -- pattern destructuring + guards | **Yes** -- Rust-style destructuring + guards | **Yes** -- nested array/struct/enum patterns + `if` guards |
| **Loops & array index ranges** | `while` + `arr.range`, `[arr.range, step]`, `[0, n]`, foreach, C | `for`, `while`, `loop` + ranges | `for`, `while`, `loop` with contract invariants | `for i in 0..<a.length()`, C-style functional `for` with state updates, `while`, `loop` |

---

## 6. Pointers, References, Raw Addresses & FFI

A common design question is whether vexlang "has pointers." The short answer: **every boxed `class` instance is already an arena-backed handle (an opaque pointer/reference under the hood), which is why you never write `*` or `->` anywhere in vexlang.** Tier-1/2 `#primitive` types (`u32`, `f64`, `vecN<T>`, `param`, slices `T[]`, `array<T>` handles) pass as values. Unary `&expr` (shorthand for `Object.address(expr)`) returns strictly a plain **`u64`** (`0` when null) -- never a pointer or reference type, so `Object x = &y;` is forbidden at compile time. Standard unary precedence applies (`&arr[1]` takes element 1's address, `&obj.field` takes field's address, and `(&obj)[1]` extracts the lower 32-bit lane of `obj`'s `u64` address via endian-agnostic target-typed scalar bit-views). Paired with `Function.address(f)` and `RawAbi.bufferAddress(buf)`, this supports C FFI, Objective-C messaging, and Java-FFM-style interop without adding pointer types or pointer arithmetic to user code.

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Pointer & reference model** | **Handles + Value primitives** -- Tier-3 `class` values are opaque arena handles (zero `*`/`->`); Tier-1/2 `#primitive` are value types | Raw pointers `*T` (nullable, untyped `void*`) | Raw `*T`, non-null refs `&T`, `&&T`, smart pointers (`unique_ptr`) | Borrowed refs `&T` / `&mut T` + `unsafe` raw `*const T` / `*mut T` | Single `*T`, many-item `[*]T`, sentinel `[*:0]T`, C `[*c]T`, slices `[]T` | Single `^T` + multi-pointer `[^]T` + slices `[]T` | Raw `*T` pointers + slices `[]T` | Value `struct` + ARC `class` refs + `inout` + `Unsafe[Mutable]Pointer<T>` |
| **Address-of (`&x`) & raw numeric addresses** | **`&x` -> plain `u64` only** (shorthand for `Object.address(x)`; standard precedence `(&x)[1]`; `Object o = &y;` forbidden); plus `Function.address(f)` & `RawAbi.bufferAddress(buf)` -> `u64` | `&x` -> `*T`; `(uintptr_t)p` | `&x` -> `*T`; `reinterpret_cast<uintptr_t>` | `&x` -> `&T`; `p as usize` / `addr()` | `&x` -> `*T`; `@intFromPtr(p)` | `&x` -> `^T`; `uintptr(p)` | `*x` (address-of!) -> `*T`; `cast(u64) p` | `withUnsafePointer(to: &x)` -> scoped `UnsafePointer` |
| **Raw pointer arithmetic & unsafe block** | **No** -- forbidden in user `.vex` code; low-level memory ops stay inside `RawAbi` / class-private `#extern` | **Yes** -- unrestricted everywhere | **Yes** -- unrestricted everywhere | **Yes (scoped)** -- strictly inside `unsafe { ... }` | **Yes** -- on multi-item `[*]T` pointers | **Yes** -- on `[^]T` / `rawptr` | **Yes** -- pointer arithmetic allowed | **Yes (scoped)** -- `UnsafePointer` APIs |
| **Safe slices / memory views** | **Yes** -- first-class non-owning `T[]` + `a[start, end]` | **No** (pointer + length pair) | **Yes** -- `std::span<T>` (C++20) | **Yes** -- `&[T]` / `&mut [T]` | **Yes** -- `[]T` / `[]const T` | **Yes** -- `[]T` | **Yes** -- `[]T` | **Yes** -- `ArraySlice<T>`, `Span<T>` (Swift 6.2) |
| **C / OS FFI model** | **Yes** -- class-private `#extern "header.h" {}` + `RawAbi` (`bufferAddress`, `callPtr`, `readI32`) + `vex.sys` (`MacOS`/`Linux`/`Windows`/`ObjC`) | Native C ABI | Native (`extern "C"`) | `unsafe extern "C"` + `bindgen` | `@cImport` + native C ABI + bundled `zig cc` | `foreign import` (direct C ABI) | `#foreign` (direct C ABI) | Direct C/Obj-C & C++ interop via bridging headers/modules |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Pointer & reference model** | **Handles + Value primitives** (zero `*`/`->`) | Managed refs + `ref`/`in`/`out` + `unsafe` `*T` + `nint` | Managed object refs only (no user pointers) | Managed refs + `value class` inline wrappers (`CPointer<T>` on Kotlin/Native) | Typed `*T` pointers (no arithmetic; `unsafe.Pointer` opt-in) | `class` refs + raw `*T` pointers (banned in `@safe`) | `ref` (ARC/ORC) + `ptr` (untraced raw) + `var` params | Ownership refs (`read`/`mut`/`owned`) + `UnsafePointer[T]` | Everything is a heap object reference | Managed object refs + value primitives |
| **Address-of & raw numeric addresses** | **`&x` -> plain `u64` only** + `Object.address()`, `Function.address()`, `RawAbi.bufferAddress()` | `&x` inside `unsafe` + `GCHandle` / `nint` | Panama FFM `MemorySegment.address()` -> `long` (off-heap only) | **No** on JVM; `ptr.rawValue` / `toLong()` on Kotlin/Native `cinterop` | `&x` -> `*T`; `uintptr(unsafe.Pointer(p))` | `&x` -> `*T`; `cast(size_t) p` | `addr x` -> `ptr T`; `cast[uint](p)` | `UnsafePointer.address_of(x)` | `id(obj)` (CPython addr int) + `ctypes.addressof` | **No** (no memory addresses in JS/TS) |
| **Raw pointer arithmetic & unsafe** | **No** (isolated to `RawAbi` / `#extern`) | **Yes** -- `unsafe { ... }` blocks | **No** (Panama `MemorySegment` bounds-checked offsets) | **Partial** -- Kotlin/Native `ExperimentalForeignApi` (`plus`/`pointed`) only | **Partial** -- `unsafe.Add` / `unsafe.Pointer` | **Yes** -- `@system` / `@trusted` | **Yes** -- `cast[ptr]` / `ptr` math | **Yes** -- `UnsafePointer` offset ops | **No** (`ctypes` / C extensions only) | **No** |
| **Safe slices / memory views** | **Yes** -- `T[]` + `a[start, end]` | **Yes** -- `Span<T>` / `ReadOnlySpan<T>` | **Partial** -- `ByteBuffer` / Panama `MemorySegment.asSlice` | **Partial** -- `List.subList` / `Array.slice` (copies on `Array`) | **Yes** -- `[]T` + `a[lo:hi]` | **Yes** -- `T[]` + `a[lo..hi]` | **Yes** -- `openArray[T]` / `toOpenArray` | **Yes** -- `Span[T]` | **Yes** -- `memoryview` (slices copy on `list`) | **Yes** -- `TypedArray.subarray()` / `ArrayBuffer` |
| **C / OS FFI model** | **Yes** -- class-private `#extern` + `RawAbi` | `[DllImport]` / `[LibraryImport]` + `Marshal` | **Yes** -- Panama Foreign Function & Memory API (Java 22+) + JNI | **Yes** -- JVM JNI/Panama + Kotlin/Native `cinterop` (direct C/Obj-C) | `cgo` (runtime call overhead) | `extern(C)` / ImportC | `{.importc, header.}` (compiles via C) | `external_call` / `OwnedDLHandle` | `ctypes` / `cffi` / C-API extensions | Node N-API / Bun FFI / Deno FFI / Wasm |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Pointer & reference model** | **Handles + Value primitives** (zero `*`/`->`) | Value types + origin-inferred lexical refs (no GC) | Rust-like borrowed refs + verified pointers | Managed GC references + `#valtype struct` value types |
| **Address-of & raw numeric addresses** | **`&x` -> plain `u64` only** + `Object.address()` / `RawAbi.bufferAddress()` | Scoped refs; raw pointers restricted to FFI boundaries | Explicit typed pointers checked against `x86-model/` | **No** raw addresses in safe MoonBit (Wasm linear memory / C FFI opaque handles) |
| **Raw pointer arithmetic & unsafe** | **No** (isolated to `RawAbi` / `#extern`) | **Restricted** (FFI boundary only) | **Verified** (even inline AVX-512 / memory access checked by proof model) | **No** (sandboxed by default; `extern "C"` for native FFI) |
| **Safe slices / memory views** | **Yes** -- `T[]` + `a[start, end]` | **Yes** -- slices | **Yes** -- bounds-proven slices | **Yes** -- `ArrayView[T]` (`arr[lo:hi]`) |
| **C / OS FFI model** | **Yes** -- class-private `#extern` + `RawAbi` | **Yes** -- native C FFI (LLVM ABI) | **Partial** -- direct Linux syscalls / x86-64 ABI | **Yes** -- `extern "C"` (native), Wasm imports, JS `extern "js"` |

---

## 7. Object Orientation, Encapsulation, Getters/Setters & Function Chaining

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Classes & default sealing** | **Yes** -- 1 top-level `class` per `.vex` file; **sealed by default** (`class` cannot be subclassed) | **No** | **Yes** -- open by default (`final` opt-in) | **No** (`struct` + `impl`) | **No** (`struct` with methods) | **No** (`struct` + free procs) | **No** (`struct` + free procs) | **Yes** -- `class` (open in module; `final` opt-in) + `struct` |
| **Inheritance model** | **Single-chain `abstract class` only** (`abstract -> ... -> concrete`); parent `struct {}` inherited at offset 0; `self(...)` delegates to parent `construct` | **No** | Multiple inheritance + virtual bases | **No** (composition + trait supertraits) | **No** | **Partial** -- `using` struct embedding | **Partial** -- `using` / `#as` embedding | Single inheritance on `class` only |
| **Encapsulation (`private` / `internal` fields, ctors, methods)** | **Yes** -- public by default; `internal` (same `#package`) and `private` (same class) enforced on `struct {}` fields, constructors, methods, and classes + unused-private warnings | **No** (opaque struct pointer in `.c` only) | **Yes** -- `private` / `protected` / `public` + `friend` | **Yes** -- module-private by default (`pub`, `pub(crate)`, `pub(super)`) | **Partial** -- file-level `pub` on decls, no per-field `private` | **Partial** -- file/package `@(private)`, no per-field private | **Partial** -- `#scope_file` / `#scope_export`, no per-field private | **Yes** -- `internal` default; `public`, `private`, `fileprivate`, `private(set)` |
| **Getters & setters (enforced vs properties)** | **Yes (compile-time enforced)** -- `#getter` proves read-only state (`VexCheck_stmtsMutatesState` rejects mutations!), must take `self` & return non-`fn`; `#setter` enforces `self` + >=1 param; mutually exclusive | **No** (manual functions) | **No** (manual `const` methods; `const` enforces read-only) | **No** (manual `&self` vs `&mut self` enforces read-only) | **No** (manual `*const Self` vs `*Self`) | **No** (manual procs) | **No** (manual procs) | **Yes** -- computed properties (`get` / `set` / `willSet` / `didSet`) |
| **Ownership encapsulation wall** | **Yes** -- `[LIFE-DECON]` forbids external `deconstruct(other.field)`; only `self.field` can be replaced/freed inside the owning class | **No** (anyone can `free(obj->buf)`) | **Yes** (private `unique_ptr` field) | **Yes** (private owned field) | **No** (fields public; convention only) | **No** (convention) | **No** (convention) | **Yes** (ARC + `private` fields) |
| **Fluent method chaining (`a.b().c()`)** | **Yes** -- returning `self` (e.g. `#setter Counter add(self, i32 d) { ... return self; }`) supports `c.add(5).add(7).get()` across VM, JIT, and native ARM64 | **No** (no methods; nested calls `f(g(x))`) | **Yes** -- return `*this` (`T&`) | **Yes** -- return `&mut self` or `self` (builder pattern) | **Yes** -- method return `*Self` | **No** (no methods; nested calls) | **No** (no methods; nested calls) | **Yes** -- return `Self` (`@discardableResult`) |
| **UFCS / pipe operator (`\|>`)** | **No** (both `obj.m()` and `Class.m(obj)` work, but no free-function UFCS or `\|>`) | **No** | **No** | **No** (extension traits for method chaining) | **No** | **No** | **No** | **No** (`extension` adds methods to types) |
| **Interfaces / Traits / Mixins** | **Yes (reflection mixins)** -- `abstract class` `#reflect` methods adopted via `#implements { Owner::method }` | **No** | Concepts + abstract classes | **Yes** -- `trait` (`impl` / `dyn`) | **No** (comptime duck typing) | **No** (parametric poly) | **No** (parametric poly) | **Yes** -- `protocol` (`any P` / generics) |
| **Enums** | **Yes** -- bare 4-byte (`u32`) FNV-1a IDs (`enum RED, GREEN;`) | Untyped int `enum` (`enum : T` in C23) | `enum class` | Algebraic `enum` | Typed `enum` + `union(enum)` | Typed `enum` + `bit_set` | Typed `enum` + `enum_flags` | Algebraic `enum` |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Classes & default sealing** | **Yes** (1/file, sealed by default) | **Yes** -- open by default (`sealed` opt-in) | **Yes** -- 1 public/file; open (`final`/`sealed` opt-in) | **Yes** -- **final/sealed by default** (`open` opt-in; `sealed class`/`data class`/`value class`) | **No** (`struct` + methods) | **Yes** -- open by default (`final` opt-in) | **No** (`object` / `ref object`) | **No** (`struct` only) | **Yes** -- open dynamic classes (`@final` hint) | **Yes** -- JS/TS classes (open by default) |
| **Encapsulation (`private` / `internal` fields, ctors, methods)** | **Yes** (`private`, `internal`, public default + unused warnings) | **Yes** -- `private`, `internal`, `protected`, `file` | **Yes** -- `private`, package-private, `protected`, `public` | **Yes** -- **public by default**; `internal` (module), `private`, `protected`, `private set` | **Partial** -- package-level capitalization only (no per-type private) | **Yes** -- module-level `private`, `package`, `protected` | **Yes** -- module-private by default (`*` exports) | **Partial** -- `_` convention (no enforced `private` yet) | **Partial** -- `_` convention + `__` name mangling (bypassable) | **Yes** -- TS `private`/`protected` (compile-time) + JS `#field` (runtime private) |
| **Getters & setters** | **Yes** -- `#getter` (compile-time read-only state proof) & `#setter` | **Yes** -- first-class properties (`get; set; init;`, C# 14 `field` keyword) | **No** (convention `getX`/`setX` + immutable `record` accessors) | **Yes** -- first-class `val`/`var` properties with custom `get()`/`set(value)` + `field` + delegates (`by lazy`) | **No** (manual `X()`/`SetX()`) | **Yes** -- `@property` functions (`const` enforces read-only) | **Yes** -- getter + `prop=` setter syntax | **No** (manual methods) | **Yes** -- `@property` + `@x.setter` decorators | **Yes** -- `get x()` / `set x(v)` accessors |
| **Fluent method chaining (`a.b().c()`)** | **Yes** (`return self` -> `c.add(5).add(7).get()`) | **Yes** -- return `this` + LINQ extension chains | **Yes** -- return `this` + Streams (`a.map().filter()`) | **Yes** -- return `this` + scope functions (`.apply { }`, `.also { }`, `.let { }`) | **Yes** -- return `*T` pointer receiver | **Yes** -- return `this` + UFCS chains | **Yes** -- return `self` + UFCS chains | **Yes** -- return `Self` / mutating refs | **Yes** -- return `self` | **Yes** -- return `this` (ubiquitous fluent APIs) |
| **UFCS / pipe operator (`\|>`)** | **No** (`obj.m()` & `Class.m(obj)` only) | **Partial** -- static extension methods (`this T x`) | **No** | **Partial** -- extension functions (`fun T.foo()`) + `infix` calls | **No** | **Yes** -- full UFCS (`x.f().g()`) | **Yes** -- full UFCS (`x.f().g()`) | **No** | **No** | **No** (`\|>` still TC39 proposal) |
| **Interfaces / Traits / Mixins** | **Yes** (`#reflect` + `#implements`) | **Yes** -- `interface` (default + static abstract) | **Yes** -- `interface` (default methods) | **Yes** -- `interface` (default methods + properties) + `by` delegation | **Yes** -- implicit structural `interface` | **Yes** -- `interface` + template/string `mixin` | **Yes** -- `concept` + generics | **Yes** -- `trait` (static) | **Yes** -- multiple inheritance + `Protocol` (structural) | **Yes** -- structural `interface` + type intersection |
| **Enums** | **Yes** (4-byte FNV-1a IDs) | Typed int `enum` + `[Flags]` | Full class-based `enum` | Full `enum class` + `sealed class` ADTs | **No** (`const` + `iota`) | Typed `enum` | Typed `enum` + `set[E]` | **No** native enum keyword | **Yes** (`enum.Enum` class) | **Yes** (`enum` + string literal unions) |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Classes & inheritance** | **Yes** -- sealed `class`, single-chain `abstract class` | **No** (structs + traits, composition) | **No** (Rust-like structs + traits) | **No** (structs + enums + traits) |
| **Encapsulation (`private` / `internal`)** | **Yes** -- `private` (class) & `internal` (package) on fields, ctors, methods, classes | **Yes** -- module visibility (`pub` vs private) | **Yes** -- Rust-style `pub` module encapsulation | **Yes** -- private by default; `pub`, `pub(all)`, `pub(open)`, `priv` |
| **Getters & setters** | **Yes** -- `#getter` (read-only proof) & `#setter` | **No** (manual methods; immutability by default) | **No** (manual methods; `&self` vs `&mut self`) | **Partial** -- `mut` field visibility + `op_get`/`op_set` indexers |
| **Fluent method chaining (`a.b().c()`)** | **Yes** (`c.add(5).add(7).get()`) | **Yes** -- method chaining on receivers | **Yes** -- Rust-style method chaining | **Yes** -- method chaining + **cascade operator `..`** (`buf..write("a")..write("b")`) |
| **UFCS / pipe operator (`\|>`)** | **No** | **No** | **No** | **Yes** -- built-in pipe operator `\|>` |
| **Interfaces / Traits / Mixins** | **Yes** (`#reflect` + `#implements`) | **Yes** -- traits + typed effects | **Yes** -- traits | **Yes** -- `trait` (static & dynamic `impl`) |

---

## 8. Shaders, GPU Compute & `virtual<T>`

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **In-language compute kernels** | **Yes** -- `#discrete` runs on CPU lanes (`Discrete.run`) and lowers to GPU compute | **No** (external CUDA/OpenCL) | **No** (external CUDA/SYCL/HLSL) | **No** (external `rust-gpu` / WGSL) | **Partial** -- experimental SPIR-V/PTX `callconv(.spirv_kernel)` | **No** (external shaders) | **No** (external shaders) | **No** (external MSL) |
| **In-language vertex / fragment / MRT shaders** | **Yes (macOS Metal)** -- `#discrete` vertex + up to 8 merged MRT fragment targets (`VertexCompute`, `FragmentFunction`, `FragmentCompute`, `GraphicsRenderer`) | **No** | **No** | **No** | **No** | **No** | **No** | **No** |
| **Zero-external-compiler GPU binary emission** | **Yes (Metal AIR)** -- Stage B auto-wired `.vexc -> trimmer -> AIR/.metallib` embedded in Mach-O; loads via `newLibraryWithData:` with zero Xcode/CLI tools | **No** | **No** | **No** | **Partial** -- experimental direct SPIR-V (compute only) | **No** | **No** | **No** (needs Xcode `metal`/`metallib` or runtime MSL string compile) |
| **Shader uniform / `param` binding** | **Yes** -- typed `param` packs lower to `[[buffer(0)]]` (MSL), `std140` (GLSL), and `addrspace(2)` (AIR) automatically | **No** | **No** | **No** | **No** | **No** | **No** | **No** |
| **GPU-unified memory primitive** | **Partial** -- `virtual<T>` / `virtual<array<T>>` contiguous GPU buffers + `GraphicsImage` sampling; automatic host-to-VRAM sync still in progress (`KNOWN_GAPS.md`) | **No** | **No** (CUDA `__managed__` ext) | **No** | **No** | **No** | **No** | **No** (`MTLBuffer` API only) |
| **Cross-platform GPU parity** | **Partial (honest gap)** -- macOS Metal compute + MRT + AIR live; MSL/GLSL 450 source emitter live; Linux Vulkan & Windows DX12 surfaces + direct SPIR-V `.spv` pending | External APIs (all OSes) | External APIs (all OSes) | External `wgpu`/`ash` (all OSes) | External APIs (all OSes) | External `vendor:wgpu`/Vulkan/Metal | External APIs | Apple platforms (Metal) |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **In-language compute kernels** | **Yes** (`#discrete` CPU + GPU) | **No** (ComputeSharp source-gen HLSL) | **No** (Babylon/TornadoVM research) | **No** (external LWJGL / Vulkan / Metal) | **No** (external CGO) | **Partial** -- LDC `dcompute` (niche) | **No** | **Yes** -- first-class MLIR GPU kernels (NVIDIA/AMD/Apple) | **No** (Triton/CUDA/PyTorch external DSLs) | **No** (WebGPU/WGSL strings) |
| **In-language vertex / fragment / MRT shaders** | **Yes** (macOS Metal MRT) | **No** | **No** | **No** | **No** | **No** | **No** | **No** (compute/AI kernels, not render pipelines) | **No** | **No** |
| **Zero-external-compiler GPU binary emission** | **Yes** (Metal AIR `.metallib`) | **No** | **No** | **No** | **No** | **No** (LLVM NVPTX) | **No** | **Yes** -- direct MLIR to PTX/AMDGPU/Metal | **No** | **No** |
| **Cross-platform GPU parity** | **Partial** (Metal live; Vulkan/DX12 WIP) | External APIs | External APIs | External APIs (JVM/Native/WebGPU) | External APIs | Niche LDC targets | External APIs | **Strong (compute)** -- CUDA, ROCm, Apple Silicon | External frameworks (CUDA/ROCm/MPS) | WebGPU in browsers |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **In-language GPU compute / shaders** | **Yes (MSL/GLSL/AIR)** -- `#discrete` compute + vertex/fragment MRT + `param` uniforms | **No** (CPU / Wasm only) | **No** (x86-64 Linux CPU only) | **No** (Wasm / JS / CPU native only) |
| **Zero-external-compiler GPU binary emission** | **Yes** (Metal AIR `.metallib`) | **No** | **No** | **No** |

---

## 9. Metaprogramming, Reflection, Documentation & Annotations

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Arbitrary compile-time execution** | **No** (intentionally omitted for fast predictable compiles) | **No** (preprocessor macros) | **Yes** -- `constexpr` / `consteval` | **Partial** -- `const fn` subset | **Yes** -- first-class `comptime` | **Partial** -- `when` + `#config` | **Yes** -- full `#run` arbitrary comptime | **No** |
| **Macros / AST codegen** | **No** | Textual `#define` | Textual macros + templates | **Yes** -- `macro_rules!` + proc macros | **No** (replaced by `comptime`) | **No** (intentionally omitted) | **Yes** -- `#insert` + compiler message loop | **Yes** -- Swift Macros (compiler plugins) |
| **Type-returning compile-time intrinsics** | **Yes** -- `#intrinsic #primitive` (`varutf8(N)`, `varutf16(N)`) monomorphized with zero runtime cost | **No** | Templates (`std::array<T, N>`) | Const generics (`[T; N]`) | **Yes** -- `fn Foo(comptime N: usize) type` | Parametric `$N` | Parametric `$N` | **Partial** -- integer generic params (Swift 6.2) |
| **Runtime reflection & mixins** | **Yes (cold-only)** -- `Class.of(self)`, `Class.fields`, `Field.get<T>`, plus `#reflect` / `#implements` mixins | **No** | **No** (minimal RTTI; C++26 static reflection pending) | **No** (`TypeId`/`Any` only; `#[derive]` macros) | **Compile-time only** (`@typeInfo`) | **Yes** -- `type_info_of` RTTI | **Yes** -- `Type_Info` RTTI | **Partial** -- read-only `Mirror` + macros |
| **Comments & doc enforcement** | `/** ... */` Javadoc + `#document`; `//` allowed in user `.vex` code; `vexlang lint` enforces SPDX/Javadoc/`Example:`/ASCII/zero-`//` on `library/` | `//`, `/* */` (external Doxygen) | `//`, `/* */` (external Doxygen) | `//`, `/* */`, `///`, `//!` + `rustdoc` + `clippy` | `//`, `///`, `//!` (no `/* */`) + `zig fmt` | `//`, `/* */` (`odin doc`) | `//`, `/* */` | `//`, `/* */`, `///` (DocC) |
| **Compiler contract & user annotations** | **Yes** -- `#hotcode`, `#coldcode`, `#discrete`, `#bounded`, `#nonzero`, `#notnull`, `#absolute`, `#closeable`, `#getter`, `#setter`, `#platform_*`, user `Annotation` (7 categories) + `#intention` | **Partial** (C23 `[[nodiscard]]`, etc.) | **Yes** (`[[nodiscard]]`, `[[likely]]`, etc.) | **Yes** (`#[inline]`, `#[must_use]`, proc macro attrs) | **Partial** -- keywords + `@branchHint` / `@setRuntimeSafety` | **Yes** -- `@(private)`, `@(require_results)`, `#bounds_check` | **Yes** -- `#must`, `#no_abc`, `@Note` | **Yes** -- `@available`, `@Sendable`, `@propertyWrapper` |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Arbitrary compile-time execution** | **No** | **No** (Roslyn source gens) | **No** (annotation processors) | **No** (KSP / compiler plugins at build time) | **No** (`go generate`) | **Yes** -- full CTFE | **Yes** -- compile-time VM (`static:`) | **Yes** -- `comptime` / `alias` param interpreter | **No** (runtime metaprogramming) | **Partial** -- Turing-complete type-level computation (erased at runtime) |
| **Macros / AST codegen** | **No** | **Partial** -- Roslyn Source Generators | **Partial** -- Annotation Processors | **Partial** -- KSP + K2 compiler plugins (Compose, Serialization) | **No** | **Yes** -- string & template `mixin` | **Yes** -- hygienic AST `macro` + `template` | **Partial** -- parametric specialization | **No** (decorators + metaclasses at runtime) | **No** (TS compiler plugins external) |
| **Runtime reflection & mixins** | **Yes** (`Class.of`, `#reflect`/`#implements`) | **Yes** -- `System.Reflection` (trimmed under NativeAOT) | **Yes** -- `java.lang.reflect` | **Yes (JVM)** -- `kotlin-reflect` (limited on Native/JS/Wasm) | **Yes** -- `reflect` package | **Partial** -- `TypeInfo` + compile-time `__traits` | **No** (compile-time macros) | **Compile-time only** | **Yes** -- full runtime introspection (`inspect`, `getattr`) | **No** (types erased; runtime JS object reflection only) |
| **Comments & doc enforcement** | `/** ... */`, user `//`, `vexlang lint` on `library/` | `//`, `/* */`, `///` XML docs + analyzers | `//`, `/* */`, `/** */` Javadoc | `//`, nestable `/* */`, `/** */` KDoc (`Dokka`) | `//`, `/* */` + `go doc` + `gofmt`/`go vet` | `//`, `/* */`, `/+ +/`, `///` (`ddoc`) | `#`, `#[ ]#`, `##` (`nim doc`) | `#`, docstrings (`mojo doc`) + `mojo format` | `#`, docstrings (external `ruff`/`sphinx`) | `//`, `/* */`, `/** */` JSDoc/TSDoc (external ESLint) |
| **Compiler contract & user annotations** | **Yes** (30+ `#` contracts + `Annotation` 7 categories) | **Yes** -- custom `[Attribute]` | **Yes** -- `@interface` annotations | **Yes** -- `annotation class`, `@OptIn`, `@JvmInline`, `inline`/`reified` | **Partial** -- struct tags + `//go:*` | **Yes** -- `@safe`, `@nogc`, `pure`, `@UDA` | **Yes** -- `{.noSideEffect, gcsafe, raises.}` + custom pragmas | **Yes** -- `@always_inline`, `@register_passable`, `@parameter` | **Yes** -- runtime `@decorator` + `Annotated[T, ...]` | **Yes** -- ES/TS `@decorator` |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Compile-time execution / macros** | **Partial** (`#intrinsic` `varutf8(N)`, `#reflect` mixins) | **Partial** -- generics + contract/property verification (`pkg/verify`) | **Yes (proof layer)** -- AnTT cubical dependent types at proof time | **Partial** -- generics + conditional compilation; no arbitrary AST macros |
| **Runtime reflection** | **Yes** (cold-only `Class.of`, `Field.get<T>`) | **No** | **No** | **No** (`derive(Show, Eq, ToJson)` at compile time) |
| **Built-in agent / doc ergonomics** | `vexc check/build --json` structured diagnostics, `vexlang lint`, `/** ... */` Javadoc, `#intention`, crisp tagged diagnostics (`[UAF]`, `[ALIAS]`, `[THREAD-*]`, `[W-BIT-VIEW]`) | Bundled `SKILL.md`, structured `--json` compiler/verifier output, SQLite definition graph | Machine-checkable proof obligations & counterexamples | Flat top-to-bottom file layout for LLM streaming, built-in inline `test` & snapshot `inspect` |

---

## 10. Memory Model, Recursive SoA, Thread Doctor & Security Primitives

### Systems Languages

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Default memory strategy** | Compiler-internal **16 KiB** CPU slabs + Doctor auto-deconstruct + escape/SROA + 8-slot `paged<T>` pool (zero GC, zero user `malloc`/`free`) | Manual (`malloc`/`free`) | Stack + RAII + manual | Ownership + borrow checker (zero GC) | Manual + explicit `Allocator` | Manual + implicit `context.allocator` | Manual + implicit `context.allocator` + temp | ARC (reference counting) + `~Copyable` ownership |
| **Automatic Structure-of-Arrays (SoA)** | **Yes (recursive)** -- `array<SealedClass>` flattens automatically into column slabs (`vex_soa_alloc`/`find_col`) across VM, JIT, and native ARM64 | **No** (manual parallel arrays) | **No** (manual / library) | **No** (manual / `soa_derive` crate) | **Partial** -- stdlib `MultiArrayList(T)` | **Yes** -- built-in `#soa [N]T` / `#soa []T` | **Yes** -- built-in `SOA` struct modifier | **No** (manual) |
| **Static UAF / double-free / aliasing proofs** | **Partial (strong & growing)** -- `[UAF]`, `[DOUBLE-FREE]`, `[LEAK-OVERWRITE]`, `[LIFE-DECON]`, and `[ALIAS]` (`ALIAS-001/002/003`); **honest gap:** arbitrary heap-graph & dynamic-dispatch aliasing not yet proved | **No** | **No** (sanitizers / analyzers only) | **Yes** -- full borrow checker across refs & closures | **No** (Debug GPA runtime checks) | **No** (Debug tracking allocator) | **No** | **Partial** -- ARC prevents UAF on classes; `~Copyable` + `borrowing`/`consuming` |
| **Static cross-thread data-race proof** | **Partial (Thread Doctor)** -- `[THREAD-GLOBAL]`, `[THREAD-VIEW]`, and `[THREAD-HANDLE]` statically reject mutable globals, raw `T[]` views, and raw mutable handles crossing `Thread`/`Future`/`Discrete` (including indirect `fn(...)` and `Class::method`); **honest gap:** does not yet prove arbitrary nested heap graphs like Rust/Swift | **No** | **No** | **Yes** -- `Send` / `Sync` traits globally enforced | **No** | **No** | **No** | **Yes** -- Swift 6 strict concurrency (`Sendable` + actors) |
| **Fixed-point & bitfield lane primitives** | **Yes** -- `fix64` (Q32.32), `fix128` (Q64.64), `b16`, `f16`, `bit1..bit64`, and endian-agnostic MSB-first target-typed scalar bit-lane views (`u32 lo = n[1]; n[1] = loU32;`) | **Partial** -- `_BitInt(N)` (C23); no fixed-point | **No** (libraries) | **No** (crates) | **Partial** -- `u1..u65535`, `f16..f128`; no fixed-point | **Partial** -- `f16..f64`, `quaternion`, `bit_field` | **No** | **No** |
| **Secret & burn-once wrappers** | **Yes** -- `secure<T>` (outermost isolation + zero-on-release + Doctor leak/GPU proofs) & `transient<T>` (burn-once, non-escaping) | **No** (`memset_explicit` C23) | **No** (libraries) | **No** (`zeroize` / `secrecy` crates) | **No** (`secureZero`) | **No** | **No** | **No** |
| **Disk-backed paged buffer primitive** | **Yes** -- first-class `paged<T>` (16 KiB base, auto-grow, `Paged.evict`, 8-slot recycle pool) | **No** (manual `mmap`) | **No** (manual `mmap`) | **No** (crate) | **No** (manual `mmap`) | **No** (manual `mmap`) | **No** (manual `mmap`) | **No** (Foundation mapped `Data`) |
| **4-tier wrapper nesting enforcement** | **Yes** -- compile-time nesting matrix (`secure`/`transient` -> `sync`/`atomic`/`mail`/`lazy`/`reactive` -> `future`/`maybe`/`probable`/`try`/`coexist` -> `virtual`/`paged`/`array`) | **No** | **No** | **No** (free composition e.g. `Arc<Mutex<Option<T>>>`) | **No** | **No** | **No** | **No** |

### General-Purpose Languages

| Feature | vexlang | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Default memory strategy** | Zero-GC 16 KiB slabs + Doctor + SROA | Tracing GC + `struct`/`Span<T>` | Tracing GC (ZGC/G1) + Panama off-heap | Tracing GC (JVM / Kotlin/Native concurrent GC) + `value class` inline wrappers | Low-latency tracing GC + escape analysis | Tracing GC default + `@nogc` RAII | Deterministic ARC/ORC (zero STW GC) | Zero-GC ownership + ASAP destruction | Refcount + cyclic GC | JS engine tracing GC (V8/JSC) |
| **Automatic Structure-of-Arrays (SoA)** | **Yes** (`array<SealedClass>`) | **No** (manual / ECS libs) | **No** (manual) | **No** (manual) | **No** (manual) | **No** (library) | **No** (library) | **No** (manual / SIMD tensors) | **No** (NumPy/Polars libs) | **No** (TypedArrays) |
| **Static UAF / double-free / aliasing proofs** | **Partial** (`[UAF]`, `[DF]`, `[ALIAS]`) | GC prevents UAF (`unsafe` unchecked) | GC prevents UAF (Panama `Arena` runtime lifetime) | GC prevents UAF (Native `cinterop` raw pointers unchecked) | GC prevents UAF | GC prevents UAF; `@live` partial | ARC/ORC prevents UAF on `ref` | **Partial** -- ownership/origins evolving | Refcount/GC prevents UAF | GC prevents UAF |
| **Static cross-thread data-race proof** | **Partial** (Thread Doctor `[THREAD-*]`) | **No** (runtime locks) | **No** (runtime locks + Virtual Threads) | **No** (structured `kotlinx.coroutines` concurrency; no static data-race proof) | **No** (runtime `-race` detector) | **Partial** -- `shared` + `immutable` qualifiers | **Partial** -- `{.gcsafe.}` + `Isolated[T]` | **No** (runtime sync) | **No** (GIL; 3.13t free-threaded has no static proof) | **Partial** -- single-threaded event loop; `Worker` isolates memory (except `SharedArrayBuffer`) |
| **Fixed-point & bitfield primitives** | **Yes** (`fix64/128`, `b16`, `f16`, `bit1..64`) | `Half`, `decimal` (base-10), `Int128` | `BigDecimal` class; `Float16` incubating | Unsigned `UByte..ULong` (inline `value class`); no fixed-point | **No** | `bitfields` template | **No** | **Yes (SIMD)** -- `bf16`, `f16`, `f8`, `SIMD[T, N]` | `decimal.Decimal` (heap) | **No** |
| **Secret, burn-once & paged primitives** | **Yes** (`secure<T>`, `transient<T>`, `paged<T>`) | `ZeroMemory` / `MemoryMappedFile` (stdlib) | `FileChannel.map` (stdlib) | JVM/Native stdlib interop (no built-in wrappers) | `syscall.Mmap` (manual) | `std.mmfile` | `std/memfiles` | **No** | `mmap` (stdlib) | **No** |

### Agentic / AI-Era Languages

| Feature | vexlang | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Default memory strategy** | Zero-GC 16 KiB slabs + Doctor + SROA | Zero-GC origin-inferred lexical ownership (no lifetime annotations) | Zero-GC Rust-like ownership (verified against `x86-model/`) | Tracing GC (Wasm-GC / native GC) + `#valtype struct` value types |
| **Automatic Structure-of-Arrays (SoA)** | **Yes** (`array<SealedClass>`) | **No** | **No** | **No** |
| **Static UAF / double-free / aliasing proofs** | **Partial** (`[UAF]`, `[DF]`, `[ALIAS]`) | **Yes (origin-inferred)** -- lexical ownership without explicit `'a` lifetimes (pre-alpha soundness maturing) | **Yes (formal)** -- ownership + proof obligations checked down to machine bytes | GC prevents UAF/double-free |
| **Static cross-thread data-race proof** | **Partial** (Thread Doctor `[THREAD-*]`) | **Partial** -- typed effect system (`needs`) tracks shared-state capabilities | **Partial** -- verified sequential/systems model (concurrency research ongoing) | **No** (Wasm/JS single-threaded primary; native async/threads emerging) |
| **Secret / burn-once / paged primitives** | **Yes** (`secure<T>`, `transient<T>`, `paged<T>`) | **No** (pre-alpha; crypto/TLS explicitly unaudited) | **No** (verified data structures e.g. zlib/Roaring Bitmaps) | **No** |

---

## 11. Compiler Backend & Optimization Architecture

Benchmark headlines ("Language A beats Rust", "Language B beats C") almost always conflate three separate things: **backend maturity** (mature LLVM/GCC vs custom codegen), **safety parity** (elided/disabled checks vs checked loops), and **workload shape** (one vectorizable math loop vs pointer-chasing code). Comparing the actual compiler pipeline tells you what performance is structural versus temporary.

### Systems Languages

| Mechanism | vexlang (v0.1.5) | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Primary native backend** | **Zero-clang custom ARM64 Mach-O** (`vex_macho_arm64.c`) + `.vexc` IR trimmer + Tier-1 computed-goto threaded VM (`--interp`) + Tier-2 ARM64 JIT (`--jit`) + C23 transpiler (`emit`) | Clang/LLVM, GCC, MSVC | Clang/LLVM, GCC, MSVC | LLVM (primary) + Cranelift (fast dev) | LLVM (Release) + custom self-hosted x86-64/Wasm (Debug) | LLVM | Custom fast x64 (dev) + LLVM (Release) | SIL + LLVM |
| **Inlining model** | **Zero-annotation auto-inlining** -- no `#inline` keyword; trimmer/backend auto-inlines small helpers weighted by `#hotcode` and loop depth | `inline` hint + `__attribute__((always_inline))` + LTO | `inline` + `always_inline` + LTO | Auto + `#[inline]` / `#[inline(always)]` + LTO | Auto + explicit `inline fn` / `inline for` | Auto + `#force_inline` | Auto + `#inline` | Auto + `@inlinable` / `@inline(__always)` |
| **Escape analysis, SROA & leaf frames** | **Yes** -- frameless leaf functions, object escape analysis, SROA scalarization, and stack-allocated objects live in native ARM64 | Stack by default + SROA in LLVM/GCC | Stack by default + SROA in LLVM/GCC | Stack by default + MIR/LLVM SROA | Stack by default + LLVM SROA | Stack by default + LLVM SROA | Stack by default + LLVM SROA | Stack `struct` + SIL ARC elimination + stack promotion |
| **Loop optimizations & SIMD auto-vectorization** | **Yes (targeted ARM64)** -- LICM, constant dedup, magic-multiplier `DIV`/`MOD`, fused `FMADD`/`FMSUB`/`FNMSUB`/`MADD`/`MSUB` + `FCSEL`, dead SoA/trace stripping, cold trap outlining, and **4x unrolled Apple Silicon NEON** (`LDP`/`STP q`) on `f64`/`f32`/`i32` + `arr.range` | Full LLVM/GCC auto-vectorizer + polyhedral/LTO/PGO | Full LLVM/GCC auto-vectorizer + LTO/PGO | Full LLVM auto-vectorizer + `noalias` LLVM metadata + PGO | Full LLVM auto-vectorizer + explicit `@Vector` | Full LLVM auto-vectorizer + `[N]T` SIMD | LLVM Release vectorizer + `#asm` | Full LLVM auto-vectorizer + SIL loop opts |
| **Compile speed & external toolchain deps** | **Fast, zero-clang** -- single `vexc` binary builds native ARM64 Mach-O + Metal AIR `.metallib` with zero LLVM/Xcode/linker calls | Fast (C) to moderate (`-O3`/LTO); needs full C toolchain | Slow on template-heavy builds; full C++ toolchain | Moderate-to-slow LLVM Release builds; Cargo incremental | Fast self-hosted Debug; LLVM Release slower; bundles `zig cc` | Fast LLVM compilation (single-pass frontend) | Ultra-fast custom x64 dev builds | Moderate-to-slow (type-checker + SIL + LLVM) |
| **Platform & binary maturity** | **Early** -- macOS ARM64 primary; `difference` bench ~6.1 MB live RSS (7.97 MB peak) vs 2.6 MB C (~2.3x), 330 KB binary vs 261 KB C (1.26x); x86-64 JIT/native pending | **Best-in-class** -- tiny RSS/binaries, all architectures | **Mature** -- all architectures | **Mature** -- all architectures | **Growing** -- tiny binaries, built-in cross-compile | **Growing** -- macOS/Linux/Win | **Closed beta** -- x64/ARM64 | **Mature** -- Apple-first, Linux/Win growing |

### General-Purpose Languages

| Mechanism | vexlang (v0.1.5) | C# 14 | Java 25 | Kotlin 2.x | Go | D | Nim | Mojo 1.0 | Python 3.13 | TypeScript |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Primary backend** | Zero-clang ARM64 Mach-O + threaded VM + ARM64 JIT | RyuJIT (tiered PGO JIT) + NativeAOT | HotSpot C1/C2 JIT + GraalVM AOT | K2 frontend -> JVM bytecode, LLVM (Kotlin/Native), JS, Wasm-GC | Custom fast Go SSA native compiler (no LLVM) | DMD (fast custom), LDC (LLVM), GDC (GCC) | Compiles to C/C++ -> Clang/GCC/MSVC | MLIR + LLVM (CPU + GPU) | CPython bytecode interpreter + experimental copy-and-patch JIT | Erased to JS -> V8/JSC/SpiderMonkey tiered JIT |
| **Inlining model** | Zero-annotation auto-inlining (`#hotcode` + loop depth) | Tiered JIT + `[MethodImpl(AggressiveInlining)]` | Dynamic speculative JIT inlining (devirtualizes interfaces) | Source-level `inline fun` (eliminates lambda allocs!) + JVM JIT / LLVM | Automatic mid-stack inlining (`//go:noinline` opt-out) | Auto + `pragma(inline, true)` | Auto + `{.inline.}` | Auto + `@always_inline` | No general inlining (specializing adaptive interpreter) | Dynamic JIT inlining (V8 TurboFan/Maglev) |
| **Escape analysis & SROA** | **Yes** -- escape analysis + SROA + stack objects | **Yes** -- stack `struct` + .NET 9/10 JIT object stack allocation | **Yes** -- C2 escape analysis + scalar replacement | JVM C2 escape analysis + `inline fun` / `value class` unboxing | **Yes** -- compile-time escape analysis to stack | Stack `struct` + LLVM SROA (LDC) | Stack `object` + C compiler SROA | Value-first `struct` + MLIR/LLVM SROA | **No** (all values heap objects) | **Partial** -- JIT escape analysis / unboxing in hot loops |
| **Loop opts & SIMD** | 4x unrolled Apple Silicon NEON + LICM + FMA + cold traps | JIT auto-vectorization + explicit `Vector<T>` / intrinsics | C2 superword auto-vectorization + Vector API | JVM C2 / LLVM auto-vectorizer (Native) | Minimal auto-vectorization (`simd/archsimd` experimental) | LLVM/GCC vectorizer (LDC/GDC) | C compiler auto-vectorizer | First-class MLIR `SIMD[T, N]` + polyhedral/GPU lowering | **No** (offload to C/NumPy/Cython) | Limited JIT scalar/Wasm SIMD |
| **Compile speed & startup** | Fast zero-clang AOT + instant VM | Fast JIT; slower NativeAOT | Fast javac; JVM warmup overhead | K2 frontend 2x faster than K1; JVM warmup or slower LLVM Native link | Ultra-fast AOT native builds | Ultra-fast DMD; slower LDC | Fast Nim frontend + C compiler time | Moderate-to-slow MLIR/LLVM compiles | Instant startup (interpreted) | Fast transpilation (`tsc`/`esbuild`/`oxc`) |

### Agentic / AI-Era Languages

| Mechanism | vexlang (v0.1.5) | Blood (Anomaly, pre-alpha) | Rattle (Anthropic, Dec 2026 preview) | MoonBit (IDEA) |
| :--- | :--- | :--- | :--- | :--- |
| **Primary backend** | Zero-clang ARM64 Mach-O + threaded VM + ARM64 JIT + direct Metal AIR | **LLVM `-O3`** (x86-64, ARM64, Wasm) | **Custom verified optimizing backend** (zero LLVM in TCB; x86-64 Linux only) | **Multi-backend**: Wasm / Wasm-GC, JS, and Native (C / direct) |
| **Inlining & loop optimizations** | Zero-annotation auto-inliner, frameless leaves, SROA, LICM, FMA, 4x Apple Silicon NEON, cold traps | Full LLVM `-O3` pass pipeline (auto-inlining, SROA, loop vectorization) | Verified register allocation & optimizing passes + verified inline AVX-512 assembly (e.g. zlib) | Whole-program dead-code elimination, closure/struct unboxing, Wasm/C backend optimizations |
| **Incremental rebuild & agent loop** | Fast zero-clang single-binary `vexc check` / `build` / `vm` + `--json` structured diagnostics + `vexlang lint` | **SQLite definition-addressed store** (`.blood/store`, ~0.2s incremental checks) + `--json` | Bazel bootstrap + formal proof checker (slower than unchecked builds, zero runtime surprises) | Flat top-to-bottom files + sub-second incremental build + inline snapshot tests |
| **Why speed headlines differ** | Fast on ARM64 scalar/NEON/SoA loops without LLVM; still lacks full global LLVM alias/PGO/interprocedural passes on arbitrary complex code | Inherits LLVM `-O3` peak throughput automatically (similar ceiling to Rust/C when bounds checks elide) | Eliminates checks via formal proofs and allows verified AVX-512 asm, so verified kernels can match or beat C on x86-64 Linux, at high proof-authoring cost | Fast on Wasm (tiny binaries, minimal runtime overhead); GC-managed on native/Wasm-GC |

---

## 12. Honest Ledger: Where vexlang Leads vs. Where Other Languages Beat It Today

### Where vexlang Has a Genuine Architectural Edge
- **Unified CPU + GPU `#discrete` graphics + compute pipeline with zero-Xcode AIR/`.metallib` emission:** Writing fragment/MRT shaders and flat `param` uniform packs in the same language and compiling them straight from trimmed `.vexc` IR into Apple-verified `.metallib` bytes inside a zero-clang native Mach-O binary is unique across all 19 languages here. Mojo 1.0 beats vexlang on cross-vendor GPU *compute* (CUDA/ROCm/Metal via MLIR), but does not target graphics vertex/fragment/MRT render pipelines.
- **Zero-GC class & encapsulation ergonomics without `*` or `->`:** 1-class-per-file, `private`/`internal` fields/constructors/methods, compile-time read-only `#getter` proofs, `#setter` fluent chaining (`c.add(5).add(7).get()`), sealed-by-default classes, `abstract class` single-chain inheritance, and `/** ... */` Javadoc -- without a JVM, .NET runtime, or tracing GC (unlike Java/C#/Kotlin), while exposing explicit `u64` FFI/FFM addresses via `Object.address()` / `RawAbi.bufferAddress()`.
- **Two-way overloading with `#overload` readability warnings:** Disambiguating `f32`/`f64`/`fix64` overloads by both parameter types and expected return type without caller-side casts beats C, C++, Rust, Zig, Odin, Jai, C#, Java, Kotlin, Go, D, Nim, Mojo, Python, TypeScript, Blood, Rattle, and MoonBit (only Swift shares return-type overloading).
- **Compiler-enforced domain wrappers & zero-overhead hot paths:** `paged<T>`, `secure<T>`, `transient<T>`, `virtual<T>`, `probable<T>`, `try<T>` + `?`, `param` packs, `varutf8(N)`, `#bounded`/`#nonzero`/`#absolute`/`#closeable`, recursive SoA `array<SealedClass>`, `arr.range` bounds-proved loops, live `StackFrame` traces skipped in `#hotcode`, and zero-annotation auto-inlining eliminate boilerplate and footguns at compile time.
- **Tiny 17-keyword surface with zero-clang speed:** Smaller core grammar than Go (25) or Rust (53), yet builds standalone native ARM64 Mach-O binaries + Metal shaders + threaded VM/JIT without installing LLVM, Clang, or Xcode.

### Where Systems, General-Purpose, and Agentic Languages Clearly Beat vexlang Today
- **Full-program soundness & formal proofs (Rust, Swift 6, Rattle):** Rust's borrow checker proves aliasing across arbitrary heap graphs and capturing closures; Rust (`Send`/`Sync`) and Swift 6 prove global data-race freedom; Rattle proves arbitrary mathematical `requires`/`ensures` contracts down to x86-64 machine bytes via AnTT. vexlang's Doctor (`[ALIAS]`, `[LIFE-DECON]`, `[CLOSEABLE]`, Thread Doctor `[THREAD-*]`) covers direct/transitive calls, owned slots, and thread boundaries, but not arbitrary heap graphs or dependent-type formal proofs.
- **Peak cross-workload optimizer maturity (C, C++, Rust, Zig, Odin, Mojo 1.0, Blood):** LLVM/GCC/MLIR bring decades of interprocedural optimization, PGO, LTO, polyhedral/general auto-vectorization, and cross-architecture codegen across x86-64, ARM64, and RISC-V. vexlang's custom zero-clang ARM64 backend already ships auto-inlining, SROA, LICM, FMA, recursive SoA, and 4x Apple Silicon NEON without LLVM bloat, but it does not yet match LLVM `-O3` across every arbitrary workload or CPU architecture.
- **Agent-native incremental tooling & effect/test integration (Blood, MoonBit):** Blood's SQLite definition-addressed incremental store + structured `--json` diagnostics + typed algebraic effects (`needs`/`fails`) + built-in property/model checker, and MoonBit's flat streaming layout + built-in inline `test`/snapshot `inspect` + Wasm/JS/native portability, are purpose-built for automated edit-verify loops.
- **Cross-vendor GPU compute (Mojo 1.0):** Mojo 1.0 lowers in-language compute kernels through MLIR across NVIDIA CUDA, AMD ROCm, and Apple Silicon today; vexlang's GPU backend is currently macOS Metal live with Linux Vulkan and Windows DX12 still pending.
- **Metaprogramming & custom allocators (Zig, Jai, C++, Odin, D, Nim):** Zig `comptime`, Jai `#run`, D CTFE/mixins, Nim hygienic AST macros, C++ templates/`constexpr`, and Odin/Zig explicit allocators give total control over codegen and allocation that vexlang deliberately restricts.
- **Deep pattern matching & capturing closures (Rust, Swift, C# 14, Java 25, Kotlin 2.x, MoonBit, Python, TypeScript):** Deep nested destructuring, match guards (`when`/`where`/`if`), and capturing closures are richer than vexlang's `switch` and captureless lambdas (`(u32 x) { ... }`).
- **Portability, footprint & ecosystem maturity (C, C++, Rust, Zig, Odin, Swift, C#, Java, Kotlin, Go, D, Nim, Python, TypeScript):** vexlang is v0.1.5, macOS ARM64 primary, with ~2.3x live RSS overhead vs C on `difference` (down from 8.3x), pending Linux Vulkan / Windows DX12 / x86-64 native parity, and no self-hosted compiler yet.
