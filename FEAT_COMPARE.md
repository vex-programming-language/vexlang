# vexlang Systems & Systems-Adjacent Language Feature Comparisons

Honest, code-verified feature comparisons between **vexlang** (`.vex`, v0.1.5) and 13 languages split into two groups per section so tables stay readable:
- **Native systems (7):** **C23/C99**, **C++23**, **Rust**, **Zig**, **Odin**, **Jai**, and **Swift**.
- **Managed, hybrid & GPU-systems (6):** **C# 14** (.NET 10 / NativeAOT), **Java 25** (LTS + Panama FFM), **Go**, **D**, **Nim**, and **Mojo 1.0**.

> [!WARNING]
> **Notice there are no benchmarks here?** That is by design -- this document is about the language design and compiler capabilities, not "benchmark slop." Early v0.1.5 numbers are a moving target anyway; the compiler gets faster as we polish the gaps in both the backend and the language design.

This document expands on the high-level matrix in `FEATURES.md` (Section 12) by covering features not broken out there -- including two-way overloading and native scalar/primitive overloading, `param` packs and parameter stacking, optionals, error handling, `switch`, in-language shaders, object orientation, metaprogramming, documentation/commenting, annotations, and memory/security primitives. Every **vexlang** claim is grounded in `language/compiler/c23/`, `language/runtime/`, `SPEC.md`, `spec/LANGUAGE.md`, and `KNOWN_GAPS.md`.

## Legend & Honesty Baseline

- **Yes** -- implemented and verified in `vexc` today (VM + native ARM64 Mach-O where applicable).
- **Partial** -- works in specific forms or targets, with explicit boundaries noted in the cell.
- **No** -- intentionally omitted or not yet implemented.
- **v0.1.5 reality check:** vexlang is pre-v1 (macOS ARM64 primary; x86-64 JIT, Linux Vulkan, Windows DX12, and self-hosting are still pending). Where mature languages beat vexlang today, this document says so plainly.

---

## 1. Overloading, Overriding & Scalar/Primitive Overloading

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Parameter overloading** | **Yes** -- same class, disambiguated by param types/arity (`__ov_<params>__r_<ret>` mangling) | **No** (`_Generic` macro dispatch only) | **Yes** -- full ADL + overload resolution | **No** (use distinct names or traits) | **No** (use `comptime` type params or distinct names) | **Yes** -- explicit `proc { a, b }` overload groups | **Yes** -- procedure overloading | **Yes** -- full param + label overloading |
| **Two-way (return-type) overloading** | **Yes** -- disambiguates by both param types AND expected return type (`decl`, `assign`, `return`, `cast`, field/index store, nested arg); unconstrained ties fail `[OVERLOAD]` | **No** | **No** (return type excluded from overload resolution; requires `auto`/proxy tricks) | **Partial** -- no ad-hoc overloading, but trait methods (`From`/`Into`/`Default`/`collect`) infer by expected return type | **No** | **No** (overload groups resolve on params only) | **No** (params only) | **Yes** -- supports return-type overloading from context (can cause slow type-checker backtracking) |
| **Readability marker for overloads** | **Yes (warn)** -- `#overload` recommended; omitting emits non-fatal `[W-OVERLOAD]` | **No** | **No** | **No** | **No** | **Yes (forced)** -- must group explicitly in `proc { ... }` | **No** | **No** |
| **Method overriding** | **Yes** -- single-chain `abstract class` + optional `#override` (verifies matching superclass signature) | **No** (manual function pointer tables) | **Yes** -- `virtual` + `override` (`final` to seal) | **Partial** -- trait default method overrides (no class inheritance) | **No** (manual vtables) | **No** (no classes) | **No** (no classes) | **Yes** -- `override` keyword required on class methods |
| **Operator overloading** | **Partial** -- no arbitrary user operators on general classes; explicitly allow-listed pairs work on built-ins (scalars, `vecN<T>`, `matN<T>`, `matN<T> * vecN<T>` where `lDim == rDim`, scalar broadcast, `string +`; `rect<T>` intentionally forbids raw math ops; `mat4<T> * vec3<T>` not yet wired in `check_types.c`) | **No** | **Yes** -- nearly all operators overloadable | **Yes** -- via `core::ops` traits (`Add`, `Index`, etc.) | **No** (intentionally omitted) | **No** (intentionally omitted; built-in for vectors/matrices/complex) | **Yes** -- `operator +` etc. | **Yes** -- custom + overloaded operators |
| **Implicit numeric widening in overloads** | **Partial** -- literals inherit target type with zero casts (`u32 x = 8`), but variable narrowing/conversion requires explicit casts; overload scoring ranks exact > compatible | Implicit promotions (often bug-prone) | Implicit conversions + complex ranking rules | **No** (explicit `as` / `From` always) | **Partial** -- lossless comptime/peer-type widening only | **Partial** -- untyped constants adapt; explicit casts on typed vars | **Partial** -- autocast (`xx`) opt-in | **No** (explicit initializers; literals adapt via protocols) |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Parameter overloading** | **Yes** (same class) | **Yes** -- params + `ref`/`in`/`out` | **Yes** -- param types/arity | **No** (distinct names only) | **Yes** -- full param + template overloads | **Yes** -- full param overloading + UFCS | **Yes** -- `@overload` / param overloading |
| **Two-way (return-type) overloading** | **Yes** (param + return) | **No** (return type excluded from overload resolution) | **No** (return type excluded) | **No** | **No** (params only) | **No** (params only; generic return inference only) | **No** (params only) |
| **Readability marker for overloads** | **Yes (warn)** (`#overload`) | **No** | **No** | **No** | **No** | **No** | **No** |
| **Method overriding** | **Yes** (`abstract class` + `#override`) | **Yes** -- `virtual` + `override` (`sealed` to stop) | **Yes** -- virtual by default + `@Override` (`final` to seal) | **No** (interfaces + struct embedding) | **Yes** -- `override` required on class methods (`final` to seal) | **Partial** -- deprecated `method` dynamic dispatch (composition preferred) | **No** (structs + traits, no inheritance) |
| **Operator overloading** | **Partial** (allow-listed built-ins) | **Yes** -- `operator +` + C# 14 compound/extension operators | **No** (intentionally omitted; `String +` only) | **No** (intentionally omitted) | **Yes** -- `opBinary` / `opUnary` templates | **Yes** -- custom + overloaded operators | **Yes** -- dunder methods (`__add__`, etc.) |
| **Implicit numeric widening in overloads** | **Partial** (literals adapt; explicit var casts) | **Yes** -- lossless widening + user `implicit operator` | **Yes** -- implicit primitive widening (`int -> long -> double`) | **No** (untyped constants adapt; typed vars require explicit conversion) | **Yes** -- C-like promotions + `alias this` | **Partial** -- lossless int widening + `converter` opt-in | **Partial** -- explicit conversions + `@implicit` constructors |

### Scalar & Native Primitive Overloading in vexlang (Where It Works & Where to Push Further)

With two-way overloading live in `vexc`, a class can declare all four combinations of `f32`/`f64` (or any distinct primitive pair) without forcing caller-side casts:

```vex
#overload f32 sin(f32 x) { ... }
#overload f32 sin(f64 x) { ... }
#overload f64 sin(f64 x) { ... }
#overload f64 sin(f32 x) { ... }
```

| Primitive / Type Family | Works in Two-Way Overloading Today? | Notes & Next Frontier |
| :--- | :--- | :--- |
| **`f32`, `f64`, `f16`, `b16`** | **Yes** (compiler + mangler) | Verified end-to-end for `f32`/`f64` in `TwoWayOverloadTest.vex`. `Math.vex` / `FastMath.vex` / `StrictMath.vex` still use separate names or single-precision paths in places and can now adopt 4-way overloads cleanly. |
| **`u8..u128`, `i8..i128`, `bytes`** | **Yes** (compiler + mangler) | Exact width + sign are part of the mangled signature (`__ov_u32__r_u64`, etc.). Care is needed when mixing bare integer literals across many integer overloads (at high arity, unconstrained literal calls can tie and require a typed binding or cast). |
| **`fix64` (Q32.32), `fix128` (Q64.64)** | **Yes** (compiler + mangler) | `Math.vex` currently overloads `rebase` across `vec2/3/4<fix64>`. Extending `Math` with `fix64` <-> `f32`/`f64` two-way overloads (e.g., `fix64 sin(fix64)`, `f32 sin(fix64)`, `fix64 clamp(...)`) is now unblocked without adding `sinFix64` name spam. |
| **`bit1..bit64`, `rgba8`, `color`, `utf8`, `bool`** | **Yes** (compiler + mangler) | Distinct primitive type names mangle cleanly without colliding with `u32` or `f32`. |
| **`vec2..4<T>`, `mat2..4<T>`, `rect<T>`** | **Yes** | Distinct generic instantiations (`vec2<f32>` vs `vec2<fix64>`) resolve cleanly as overloads. |
| **Owned `array<T>` parameters** | **Partial (known gap)** | Per `KNOWN_GAPS.md`, `#overload` currently erases the element type of owned `array<T>` params (`array<u32>` vs `array<f32>` can collide). Slices `T[]` distinguish element types. |
| **At what point overloading stops paying off** | **Design rule** | Two-way overloading shines for 2x2 / 3x3 numeric matrices (`f32`/`f64`/`fix64` math, unit/color conversions, `parse`). Overloading across all 10 integer widths (`u8..u128` x `i8..i128`) explodes combinatorially (`10x10 = 100` bodies) and makes bare-literal calls ambiguous -- use generic `#scalar T` for width-polymorphic helpers and reserve two-way overloads for domain pairs (`f32`/`f64`/`fix64`). |

---

## 2. Parameter Primitives (`param`) & Parameter Stacking

`param` has two distinct forms in vexlang: **tagged unions with payloads** (`param Shape { circle(f64 radius), square(f64 side) };`, 16-byte register-pair ABI, exhaustive `switch`) and **flat zero-tag uniform packs** (`param FireParams { (u32, u32, f32) uniforms; }`, naturally-aligned little-endian `u8[]` lowering directly to GPU constant buffers).

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Tagged-union `param` payloads** | **Yes** -- `param Shape { circle(f64 radius), square(f64 side) };` (16-byte register-pair ABI, exhaustive `switch`) | **No** (manual tagged `union`) | **Partial** (`std::variant`) | **Yes** -- algebraic `enum` | **Yes** -- `union(enum)` | **Yes** -- tagged `union` | **Partial** -- manual tagged union | **Yes** -- `enum` with associated values |
| **Flat zero-tag `param` packs** | **Yes** -- `param FireParams { (u32, u32, f32) uniforms; }`; naturally-aligned little-endian `u8[]` on CPU, lowers directly to `[[buffer(0)]]` (MSL), `std140` (GLSL), and `addrspace(2)` (AIR) | **No** (manual `struct` + `alignas` / `packed`) | **No** (manual `struct` + `alignas`) | **No** (`#[repr(C)] struct` + `bytemuck`) | **No** (`extern struct` / `packed struct`) | **No** (`struct #packed` / `#align`) | **No** (plain `struct`) | **No** (C-interop `struct`) |
| **Anonymous inline param destructuring** | **Yes** -- `FireParams.uniforms(u32 w, u32 h, f32 t) p` or `param(u32 w, u32 h) p` binds flat pack fields directly in signature | **No** | **No** (structured bindings in body only) | **Partial** -- pattern destructuring in params (`Foo { a, b }: Foo`) | **No** | **No** | **No** | **No** |
| **Shared-type parameter stacking (`a, b: T`)** | **No** -- each parameter declares its type explicitly (`u32 a, u32 b`) | **No** (`int a, int b`) | **No** (`int a, int b`) | **No** (`a: u32, b: u32`) | **No** (`a: u32, b: u32`) | **Yes** -- `a, b, c: u32` | **Yes** -- `a, b, c: u32` | **No** (`a: UInt32, b: UInt32`) |
| **Chained / stacked variable init** | **Partial** -- module vars allow `u32 a = b = 0;` and `for (u32 i = 0, u32 j = n; ...)`; locals declare one var per statement | **Yes** (`int a = 0, b = 0;`) | **Yes** (`int a = 0, b = 0;`) | **Partial** -- tuple destructuring `let (a, b) = (0, 0);` | **No** (one binding per `const`/`var`) | **Yes** (`a, b := 0, 0`) | **Yes** (`a, b := 0, 0`) | **Yes** (`let (a, b) = (0, 0)`) |
| **Variadic parameters** | **Yes** -- trailing `T... args` (lowers to `T[]` slice) + **bounded variadics** `T...N` (max `N` args enforced at compile time) | **Partial** -- untyped C `...` (`va_list`, unsafe) | **Yes** -- parameter packs (`Args...`) + C `...` | **No** (macros only; C-variadic in `extern "C"`) | **No** (comptime tuple `anytype` instead) | **Yes** -- `..T` (typed slice) | **Yes** -- `..T` (typed slice) | **Yes** -- `T...` (typed array) |
| **Default & named arguments** | **No** (use overloads or `param` packs) | **No** (designated struct init `{ .a = 1 }` idiom) | **Partial** -- default args yes; no named args | **No** (builder / struct literal idiom) | **No** (anonymous struct `.{ .a = 1 }` idiom) | **Yes** -- both default and named args | **Yes** -- both default and named args | **Yes** -- both default and named labels |
| **Multiple return values / tuples** | **No** (return a `struct`, `param` pack, or `coexist<T...>`) | **No** (return `struct` or out-params) | **Partial** -- `std::tuple` + structured bindings | **Yes** -- native tuples `(A, B)` | **Partial** -- anonymous structs / tuples `.{ a, b }` | **Yes** -- native multi-return `-> (A, B)` | **Yes** -- native multi-return `-> A, B` | **Yes** -- native labeled tuples `(a: A, b: B)` |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Flat zero-tag `param` packs** | **Yes** (CPU + GPU `param`) | **No** (`[StructLayout(LayoutKind.Sequential)] struct`) | **No** (Panama `MemoryLayout` / `MemorySegment`) | **No** (plain `struct`) | **No** (`align(N) struct`) | **No** (`{.packed.}` `object`) | **No** (plain `struct`) |
| **Anonymous inline param destructuring** | **Yes** (`param(...) p`) | **No** (deconstruction in body only) | **No** (record patterns in `switch`/`instanceof` only) | **No** | **No** | **No** | **No** |
| **Shared-type parameter stacking (`a, b: T`)** | **No** | **No** (`uint a, uint b`) | **No** (`int a, int b`) | **Yes** -- `a, b, c uint32` | **No** (`uint a, uint b`) | **Yes** -- `a, b, c: uint32` | **No** (`a: UInt32, b: UInt32`) |
| **Chained / stacked variable init** | **Partial** (module + `for`) | **Yes** (`int a = 0, b = 0;` + tuple `(a, b) = (0, 0)`) | **Yes** (`int a = 0, b = 0;`) | **Yes** (`a, b := 0, 0`) | **Yes** (`int a = 0, b = 0;`) | **Yes** (`var a, b = 0`, tuple unpack) | **Partial** (tuple unpacking `a, b = 0, 0`) |
| **Variadic parameters** | **Yes** (`T...` + bounded `T...N`) | **Yes** -- `params ReadOnlySpan<T>` / `params T[]` | **Yes** -- `T... args` (allocates array) | **Yes** -- `args ...T` (slice) | **Yes** -- typed `T[] args...` + template variadics | **Yes** -- `varargs[T]` | **Yes** -- `*args: T` / variadic packs |
| **Default & named arguments** | **No** | **Yes** -- both default and named args | **No** (use overloads or builders) | **No** | **Partial** -- default args yes; named args added recently | **Yes** -- both default and named args | **Yes** -- both default and named args |
| **Multiple return values / tuples** | **No** | **Yes** -- `ValueTuple` `(int a, int b)` | **No** (return `record`) | **Yes** -- native multi-return `(T, error)` | **Partial** -- `std.typecons.Tuple` | **Yes** -- native named/unnamed `tuple` | **Yes** -- native `Tuple[...]` |

---

## 3. Optionals, Nullability & Error Handling

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Optional / nullable type** | **Yes** -- `maybe<T>` (Doctor `[MAYBE-EMPTY]`) + `#notnull` + `[NULL]` on handles | **No** (raw nullable pointers) | **Partial** -- `std::optional<T>` opt-in; pointers nullable | **Yes** -- `Option<T>` enforced (no null refs) | **Yes** -- `?T` enforced (pointers non-null by default) | **Partial** -- `Maybe(T)` union; pointers nullable | **No** (raw nullable pointers) | **Yes** -- `T?` enforced everywhere |
| **Flow-sensitive null narrowing** | **Yes** -- `if (obj)` / `if (!obj)` narrows handle nullability across `then`/`else` branches | **No** | **No** | **Partial** -- `if let Some(x) = opt` binding | **Yes** -- `if (opt) \|val\|` capture | **No** | **No** | **Yes** -- `if let x` / `guard let x` |
| **Confidence / probabilistic wrapper** | **Yes** -- built-in `probable<T>` (`[PROB-RANGE]` checked in `[0.0, 1.0]`) | **No** | **No** | **No** (library) | **No** | **No** | **No** | **No** |
| **Typed recoverable errors** | **Yes** -- stack `coexist<T, *Error>` (`IoError`, `NetError`, `ParseError`, etc.) + exhaustive `switch` | Return codes / `errno` | Exceptions + `std::expected<T, E>` (C++23) | **Yes** -- `Result<T, E>` | **Yes** -- error unions `E!T` (inferred error sets) | **Yes** -- multi-return `(T, Err)` | **Yes** -- multi-return `(T, bool/Err)` | **Yes** -- typed `throws(E)` (Swift 6) + `Result<T, E>` |
| **Concise error propagation** | **Partial** -- `switch` on `coexist<T, *Error>` (no `?` / `try` postfix sugar yet) | Manual `if (rc < 0)` | Exceptions unwind; no `?` for `std::expected` | **Yes** -- `?` operator | **Yes** -- `try` / `catch` + `errdefer` | **Yes** -- `or_return` / `or_else` / `or_break` | Manual `if !ok return` | **Yes** -- `try` / `try?` / `do-catch` |
| **Unrecoverable bugs / traps** | **Yes** -- always-on traps (even `-O2`): bounds, div/mod-by-zero, signed overflow, NaN/Inf fault, freed handle, `TYPE_FAULT` | **No** (UB in C) | **No** (UB by default) | **Yes** -- `panic!` (bounds, div0, overflow in debug) | **Yes** -- safety-checked UB in Debug/ReleaseSafe (off in ReleaseFast) | **Yes** -- bounds/nil checks on by default (opt-out `#no_bounds_check`) | **Yes** -- bounds checks on by default (`#no_abc` opt-out) | **Yes** -- always-on traps (`fatalError`, overflow, bounds) |
| **Scoped / branch-safe cleanup** | **Yes** -- auto-deconstruct locals + atomic `deconstruct(slot ? repl)` / null-safe `deconstruct(slot?)`; standalone `deconstruct` banned in `if`/`switch`/loops (`[LIFE-DECON]`) | **No** (manual `goto cleanup`) | **Yes** -- RAII destructors | **Yes** -- `Drop` trait (with drop flags if conditionally moved) | **Yes** -- `defer` / `errdefer` | **Yes** -- `defer` | **Yes** -- `defer` | **Yes** -- ARC + `defer` + `~Copyable` `deinit` |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Optional / nullable type** | **Yes** (`maybe<T>` + `#notnull`) | **Partial** -- `Nullable<T>` for value types + nullable ref annotations `T?` (warnings, not runtime-enforced) | **Partial** -- `Optional<T>` library class; all refs nullable | **No** (nil pointers/interfaces; zero values) | **Partial** -- `Nullable!T` library; pointers/classes nullable | **Partial** -- `Option[T]` stdlib + `not nil` opt-in | **Yes** -- `Optional[T]` (no null structs) |
| **Flow-sensitive null narrowing** | **Yes** (`if (obj)` narrows) | **Yes** -- flow analysis + `if (x is not null)` | **Partial** -- `if (x instanceof T t)` | **No** | **No** | **No** | **Partial** -- explicit unwrap / `if opt:` check |
| **Confidence / probabilistic wrapper** | **Yes** (`probable<T>`) | **No** | **No** | **No** | **No** | **No** | **No** |
| **Typed recoverable errors** | **Yes** (`coexist<T, *Error>`) | Exceptions (unchecked) | Checked + unchecked exceptions | **Yes** -- `(T, error)` multi-return | Exceptions (checked via `nothrow`) | Exceptions (`{.raises: [...].}` tracked) | **Yes** -- typed `raises` (low-overhead alt-return, no stack unwind) |
| **Concise error propagation** | **Partial** (`switch` on `coexist`) | Exceptions unwind | Exceptions unwind | Manual `if err != nil { return ..., err }` | Exceptions unwind | Exceptions unwind | Automatic propagation in `raises` functions |
| **Unrecoverable bugs / traps** | **Yes** (always-on traps) | Runtime exceptions (`IndexOutOfRange`, `checked` overflow) | Runtime exceptions (`NullPointer`, `ArrayIndexOutOfBounds`; int wraps) | `panic` on bounds/nil/div0 (int wraps) | `Error` / `assert` (bounds on unless `-noboundscheck`) | `Defect` / `RangeDefect` (optional `-d:danger` off) | `debug_assert` / runtime checks (bounds opt-in/debug on raw pointers) |
| **Scoped / branch-safe cleanup** | **Yes** (auto-deconstruct + `[LIFE-DECON]`) | **Yes** -- `using` / `IDisposable` (`ref struct` disposable) | **Yes** -- `try-with-resources` (`AutoCloseable`) | **Yes** -- `defer` (function-scoped) | **Yes** -- RAII structs + `scope(exit/failure/success)` | **Yes** -- `defer` + `=destroy` destructors (ARC/ORC) | **Yes** -- RAII `__del__` + ASAP destruction + `with` |

---

## 4. Control Flow, `switch` & Pattern Matching

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`switch` fallthrough** | **Zero fallthrough** (no `break;` needed) | Implicit fallthrough (`[[fallthrough]]` in C23) | Implicit fallthrough (`[[fallthrough]]`) | **Zero fallthrough** (`match`) | **Zero fallthrough** | **Zero fallthrough** (explicit `fallthrough`) | **Zero fallthrough** (explicit `#through`) | **Zero fallthrough** (explicit `fallthrough`) |
| **Multi-case & one-liner arms** | **Yes** -- `case 1, 2: return 10; else: return 0;` (no braces needed on 1-liners; `default` removed) | Stacking `case 1: case 2:` only | Stacking `case 1: case 2:` only | **Yes** -- `1 \| 2 => 10, _ => 0` | **Yes** -- `1, 2 => 10, else => 0` | **Yes** -- `case 1, 2: ... case: ...` | **Partial** -- `case 1; #through; case 2;` | **Yes** -- `case 1, 2: ... default: ...` |
| **Supported `switch` types** | `int`, `utf8`, `string`, `enum`, `coexist<T...>` (compile-time minimal perfect hash for >=6 sparse `enum`/`string` labels, `#hotcode`-safe) | Integers / enums only | Integers / enums only | Any type (values, slices, structs, enums, strings) | Integers, enums, tagged unions, ranges | Integers, strings, enums, tagged unions, types | Integers, enums, strings, types | Any `Equatable` / pattern type |
| **Exhaustiveness checking** | **Yes** on `enum` and `coexist<T...>` (`[SWITCH]`) | **No** (`-Wswitch` warning only) | **No** (compiler warning only) | **Yes** -- enforced on all `match` | **Yes** -- enforced on all `switch` | **Yes** -- `#partial switch` required to omit cases | **Opt-in** (`#complete`) | **Yes** -- enforced on all `switch` |
| **Deep destructuring & match guards** | **No** (flat value / `enum` / `coexist` type cases only) | **No** | **No** | **Yes** -- nested patterns + `if` guards | **Partial** -- payload capture `\|v\|`, no deep nested guards | **Partial** -- union payload binding, no deep guards | **No** | **Yes** -- nested patterns + `where` guards |
| **Loops & ranges** | `while` + 4 `for` forms (`[0, n]`, `[0, n, step]`, foreach, C-style); syntax-only zero-alloc ranges; `[INFINITE-LOOP]` & `[FOR-STEP]` proofs | `for`, `while`, `do-while` | `for`, range-`for`, `while`, `do-while` | `loop`, `while`, `for x in a..b` | `for` (slices/ranges) + `while` (with capture + continue expr) | Unified `for` only (`in 0..<n`, foreach, C, cond) | `for 0..n-1` + `while` | `for x in 0..<n`, `while`, `repeat-while` |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **`switch` fallthrough** | **Zero fallthrough** | **Zero fallthrough** (`goto case` explicit) | **Zero fallthrough** in `->` switch (legacy `:` falls through) | **Zero fallthrough** (explicit `fallthrough`) | Explicit `goto case` required | **Zero fallthrough** (`case`) | **No** `switch`/`match` yet (`if`/`elif` chains) |
| **Multi-case & one-liner arms** | **Yes** (`case 1, 2: ... else:`) | **Yes** -- `switch` expressions (`1 or 2 => 10, _ => 0`) | **Yes** -- `case 1, 2 -> 10; default -> 0;` | **Yes** -- `case 1, 2: ... default:` | **Yes** -- `case 1, 2:` + `case 1: .. case 5:` ranges | **Yes** -- `of 1, 2: ... of 3..5: ... else:` | **No** |
| **Supported `switch` types** | `int`, `utf8`, `string`, `enum`, `coexist` | Any type (primitives, strings, types, records, lists) | Primitives, `String`, `enum`, sealed/record types | Any comparable value + `type switch` | Integers, chars, `string`, `enum` | Ordinals, `enum`, `string`, ranges | **No** |
| **Exhaustiveness checking** | **Yes** (`enum`, `coexist`) | **Partial** -- warning on non-exhaustive `switch` expressions | **Yes** -- enforced on `sealed` hierarchies & `enum` in switch expressions | **No** (external linters only) | **Opt-in** (`final switch` on `enum`) | **Yes** -- enforced on `enum` / ordinals | **No** |
| **Deep destructuring & match guards** | **No** | **Yes** -- nested property/positional/list patterns + `when` guards | **Yes** -- nested record patterns + `when` guards | **No** | **No** | **No** (macro libraries only) | **No** |
| **Loops & ranges** | `while` + 4 `for` forms | `for`, `foreach`, `while`, `do-while` | `for`, enhanced `for`, `while`, `do-while` | Unified `for` only (`for i := range n` in Go 1.22+) | `for`, `foreach (i; 0..n)`, `foreach_reverse`, `while`, `do-while` | `for x in 0..<n`, `while`, custom iterators | `for x in range(n)`, `while` |

---

## 5. Shaders, GPU Compute & `virtual<T>`

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **In-language compute kernels** | **Yes** -- `#discrete` runs on CPU lanes (`Discrete.run`) and lowers to GPU compute | **No** (external CUDA/OpenCL/shaders) | **No** (external CUDA/SYCL/HLSL) | **No** (external `rust-gpu` / WGSL) | **Partial** -- experimental SPIR-V/PTX `callconv(.spirv_kernel)` | **No** (external shaders) | **No** (external shaders) | **No** (external MSL) |
| **In-language vertex / fragment / MRT shaders** | **Yes (macOS Metal)** -- `#discrete` vertex + up to 8 merged MRT fragment targets (`VertexCompute`, `FragmentFunction`, `FragmentCompute`, `GraphicsRenderer`) | **No** | **No** | **No** | **No** | **No** | **No** | **No** |
| **Zero-external-compiler GPU binary emission** | **Yes (Metal AIR)** -- Stage B auto-wired `.vexc -> trimmer -> AIR/.metallib` embedded directly in Mach-O; loads via `newLibraryWithData:` with zero Xcode/CLI tools | **No** | **No** | **No** | **Partial** -- direct SPIR-V emission (compute only, experimental) | **No** | **No** | **No** (requires Xcode `metal`/`metallib` or runtime MSL string compile) |
| **Shader uniform / param binding** | **Yes** -- typed `param` packs lower to `[[buffer(0)]]` (MSL), `std140` (GLSL), and `addrspace(2)` (AIR) automatically | **No** | **No** | **No** | **No** | **No** | **No** | **No** |
| **GPU-unified memory primitive** | **Partial** -- `virtual<T>` / `virtual<array<T>>` contiguous GPU buffers + `GraphicsImage` texture sampling (`getColor`/`sample`); automatic host-to-VRAM sync still in progress (`KNOWN_GAPS.md`) | **No** | **No** (CUDA `__managed__` extension only) | **No** | **No** | **No** | **No** | **No** (`MTLBuffer` API only) |
| **Cross-platform GPU parity** | **Partial (honest gap)** -- macOS Metal compute + MRT + AIR live; MSL/GLSL 450 source emitter live; Linux Vulkan & Windows DX12 surfaces + direct SPIR-V `.spv` still pending | External APIs (all platforms) | External APIs (all platforms) | External `wgpu`/`ash` (all platforms) | External APIs (all platforms) | External `vendor:wgpu`/Vulkan/Metal (all platforms) | External APIs | Apple platforms (Metal) |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **In-language compute kernels** | **Yes** (`#discrete` CPU + GPU) | **No** (external HLSL/ComputeSharp source-gen) | **No** (Project Babylon / TornadoVM research only) | **No** (external CGO/shaders) | **Partial** -- LDC `--mtriple=nvptx` / `dcompute` (niche) | **No** (external shaders) | **Yes** -- first-class MLIR GPU compute kernels (NVIDIA/AMD/Apple) |
| **In-language vertex / fragment / MRT shaders** | **Yes** (macOS Metal MRT) | **No** (external HLSL/SPIR-V) | **No** | **No** | **No** | **No** | **No** (compute/AI kernels, not graphics render pipelines) |
| **Zero-external-compiler GPU binary emission** | **Yes** (Metal AIR `.metallib`) | **No** | **No** | **No** | **No** (needs LLVM NVPTX/SPIR-V backend) | **No** | **Yes** -- direct MLIR lowering to GPU PTX/AMDGPU/Metal kernels |
| **Shader uniform / param binding** | **Yes** (`param` packs) | **No** | **No** | **No** | **No** | **No** | **Partial** -- kernel buffer/scalar args via `DeviceContext` (compute only) |
| **GPU-unified memory primitive** | **Partial** (`virtual<T>`, sync WIP) | **No** | **No** (Panama off-heap `MemorySegment` only) | **No** | **No** | **No** | **Yes** -- `DeviceBuffer` / `HostBuffer` + explicit GPU memory ops |
| **Cross-platform GPU parity** | **Partial** (Metal live; Vulkan/DX12 WIP) | External APIs (all platforms) | External APIs (all platforms) | External APIs | Experimental LDC GPU targets | External APIs | **Strong (compute)** -- NVIDIA CUDA, AMD ROCm, Apple Silicon via MLIR |

---

## 6. Object Orientation, Data Modeling & Polymorphism

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Classes & default sealing** | **Yes** -- 1 top-level `class` per `.vex` file; **sealed by default** (`class` cannot be subclassed) | **No** | **Yes** -- open by default (`final` opt-in) | **No** (`struct` + `impl`) | **No** (`struct` with methods) | **No** (`struct` + free procs) | **No** (`struct` + free procs) | **Yes** -- `class` (open within module; `final` opt-in) + `struct` value types |
| **Inheritance model** | **Single-chain `abstract class` only** (`abstract -> ... -> concrete`); parent `struct {}` fields inherited at offset 0 (no shadowing); `self(...)` delegates to parent `construct` | **No** | Multiple inheritance + virtual bases | **No** (composition + trait supertraits) | **No** | **Partial** -- `using` struct embedding (composition, not OOP) | **Partial** -- `using` / `#as` struct embedding | Single inheritance for `class` only |
| **Interfaces / Traits / Mixins** | **Yes (reflection mixins)** -- no `interface` keyword; `abstract class` `#reflect` methods adopted via `#implements { Owner::method }` | **No** | Concepts (compile-time) + abstract classes | **Yes** -- `trait` (`impl Trait` static / `dyn Trait` dynamic) | **No** (comptime duck typing + manual vtables) | **No** (parametric poly + manual vtables) | **No** (parametric poly + manual vtables) | **Yes** -- `protocol` (static generics + existential `any P`) |
| **Value types vs boxed handles** | **Explicit split** -- Tier 1/2 `#primitive class` (`vecN`, `matN`, `rect`, `array`, wrappers) are value types; Tier 3 `class` are arena-allocated boxed handles | Value `struct` + raw pointers | Value `struct`/`class` + pointers/refs | Value `struct`/`enum` + `Box<T>` explicit | Value `struct` + pointers | Value `struct` + pointers | Value `struct` + pointers | Value `struct`/`enum` + ARC `class` |
| **Visibility default** | **Public by default** (no `public` keyword); restrict with `internal` (package) or `private` (class) | File-global by default (`static` for private) | `private` in `class`, `public` in `struct` | **Private by default** (`pub`, `pub(crate)`) | **Private by default** (`pub`) | **Public by default** (`@(private="file"/"package")`) | **Public by default** (`#scope_file`, `#scope_export`) | **`internal` by default** (`public`, `private`, `fileprivate`) |
| **Enums** | **Yes** -- bare 4-byte (`u32`) FNV-1a IDs (`enum RED, GREEN;`, explicit `= value` forbidden) | Untyped integer `enum` (`enum : T` in C23) | `enum class` (typed integer backing) | Algebraic `enum` with arbitrary payloads | Typed `enum` + `union(enum)` | Typed `enum` + `bit_set` | Typed `enum` + `enum_flags` | Algebraic `enum` with associated values |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Classes & default sealing** | **Yes** (1/file, sealed by default) | **Yes** -- `class` open by default (`sealed` opt-in) | **Yes** -- 1 public class/file; open by default (`final` / `sealed` opt-in) | **No** (`struct` + methods) | **Yes** -- `class` (reference, open by default, `final` opt-in) | **No** (`object` / `ref object` + methods) | **No** (`struct` only; no classes) |
| **Inheritance model** | **Single-chain `abstract class`** | Single class inheritance + multiple interfaces | Single class inheritance + multiple interfaces | **No** (struct embedding only) | Single class inheritance + multiple interfaces | Single `object of Base` inheritance (rarely used) | **No** (composition + traits only) |
| **Interfaces / Traits / Mixins** | **Yes** (`#reflect` + `#implements`) | **Yes** -- `interface` (with default + static abstract members) | **Yes** -- `interface` (with default methods) | **Yes** -- implicit structural `interface` | **Yes** -- `interface` + template/string `mixin` | **Yes** -- `concept` (compile-time) + generics | **Yes** -- `trait` (compile-time static polymorphism) |
| **Value types vs boxed handles** | **Explicit split** (`#primitive` vs `class`) | **Explicit split** -- `struct` / `ref struct` (value) vs `class` (GC heap) | **Partial** -- primitives + heap objects (Valhalla `value class` preview in JDK 26 EA) | **Explicit** -- `struct` value vs `*T` pointer | **Explicit split** -- `struct` (value) vs `class` (heap ref) | **Explicit split** -- `object` (value) vs `ref object` (ARC/ORC) | **Value-first** -- all `struct`s are value types with ownership |
| **Visibility default** | **Public by default** (`internal`, `private`) | **`internal` / `private` by default** (`public`, `protected`, `file`) | **Package-private by default** (`public`, `protected`, `private`) | **Capitalization-based** (`Exported` vs `unexported`) | **Public by default** (`private`, `package`, `protected`) | **Private by default** (`*` suffix exports) | **Public by default** (`_` convention) |
| **Enums** | **Yes** (4-byte FNV-1a IDs) | Typed integer `enum` + `[Flags]` | Full class-based `enum` with fields & methods | **No** (typed `const` + `iota` convention) | Typed `enum` + manifest constants | Typed `enum` + `set[E]` bitsets | **No** native enum keyword (use `struct` constants / `Variant`) |

---

## 7. Metaprogramming, Reflection & Compile-Time Execution

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Arbitrary compile-time execution** | **No** (intentionally omitted to keep compilation fast and predictable) | **No** (preprocessor macros only) | **Yes** -- `constexpr` / `consteval` | **Partial** -- `const fn` (restricted subset) | **Yes** -- first-class `comptime` | **Partial** -- `when` + `#config` (deliberately limited) | **Yes** -- full `#run` arbitrary code at compile time | **No** (proposals only) |
| **Macros / AST codegen** | **No** | Textual `#define` macros | Textual macros + templates | **Yes** -- `macro_rules!` + proc macros | **No** (replaced by `comptime`) | **No** (intentionally omitted) | **Yes** -- `#insert` + compiler message loop AST inspection | **Yes** -- Swift Macros (compiler plugins) |
| **Type-returning compile-time intrinsics** | **Yes** -- `#intrinsic #primitive Class` (`varutf8(N)`, `varutf16(N)`) monomorphized at compile time with zero runtime overhead | **No** | Templates (`std::array<T, N>`) | Const generics (`[T; N]`) | **Yes** -- `fn Foo(comptime N: usize) type` | Parametric `$N` | Parametric `$N` | **Partial** -- integer generic params (Swift 6.2 `InlineArray`) |
| **Runtime reflection** | **Yes (cold-only)** -- `Class.of(self)`, `Class.fields`, `Class.functions`, `Field.get<T>`, `Object.size/align/typeName` | **No** | **No** (C++26 static reflection pending; RTTI minimal) | **No** (`Any`/`TypeId` only; no field reflection) | **Compile-time only** (`@typeInfo`, zero runtime RTTI) | **Yes** -- `type_info_of` RTTI | **Yes** -- `Type_Info` RTTI | **Partial** -- `Mirror` (read-only) |
| **Reflection-driven mixins** | **Yes** -- `#reflect` methods + `#implements { Owner::method }` write generic `toString`/hashing/serialization once without macros | **No** | CRTP / deducing `this` | `#[derive(...)]` proc macros | `comptime` `@typeInfo` loops | Runtime `any` + `type_info` | `#insert` + `Type_Info` | Macros + `Codable` synthesis |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Arbitrary compile-time execution** | **No** (intentionally omitted) | **No** (Roslyn source generators at build time) | **No** (annotation processors at build time) | **No** (`go generate` external tool) | **Yes** -- full CTFE (most of D runs at compile time) | **Yes** -- full compile-time VM (`static:` / `const`) | **Yes** -- compile-time parameter interpreter (`alias` / `comptime`) |
| **Macros / AST codegen** | **No** | **Partial** -- Roslyn Source Generators (C# codegen) | **Partial** -- Annotation Processors | **No** | **Yes** -- `mixin(...)` string mixins + template mixins | **Yes** -- first-class hygienic AST `macro` + `template` | **Partial** -- compile-time specialization (no arbitrary AST macros) |
| **Type-returning compile-time intrinsics** | **Yes** (`#intrinsic`, `varutf8(N)`) | **No** | **No** | **No** | **Yes** -- template type functions (`AliasSeq`, `staticMap`) | **Yes** -- `typedesc` procs & generics | **Yes** -- parametric types (`SIMD[DType, N]`) |
| **Runtime reflection** | **Yes** (cold-only `Class.of`) | **Yes** -- `System.Reflection` (limited under NativeAOT trimming) | **Yes** -- `java.lang.reflect` (full JVM reflection) | **Yes** -- `reflect` package | **Partial** -- `TypeInfo` (compile-time `__traits` is primary) | **No** (compile-time `typeinfo` / macros instead) | **Compile-time only** (zero runtime RTTI) |
| **Reflection-driven mixins** | **Yes** (`#reflect` + `#implements`) | Roslyn Source Generators (`[JsonSerializable]`) | Annotation processors (Lombok / MapStruct) | `go generate` | Compile-time `__traits(allMembers)` + `mixin` | AST macros (`derive`-style) | Compile-time reflection + traits |

---

## 8. Documentation, Commenting & Annotations

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Line comments (`//`)** | **Yes (user code)** -- `vexc` lexer accepts `//` in user `.vex` files; `vexlang lint` bans `//` only as a `library/` core-stdlib style rule | **Yes** (`//`) | **Yes** (`//`) | **Yes** (`//`) | **Yes** (`//` only; no `/* */`) | **Yes** (`//`) | **Yes** (`//`) | **Yes** (`//`) |
| **Block comments (`/* ... */`)** | **Yes** (`/* ... */` non-doc, `/** ... */` Javadoc strictly above declarations) | **Yes** (`/* ... */`, non-nesting) | **Yes** (`/* ... */`, non-nesting) | **Yes** (`/* ... */`, nestable) | **No** (deliberately removed) | **Yes** (`/* ... */`, nestable) | **Yes** (`/* ... */`, nestable) | **Yes** (`/* ... */`, nestable) |
| **Structured doc comments** | **Yes** -- `/** ... */` captured by parser (`VexParser_cleanDoc`) + `#document` package docs | **No** (external Doxygen) | **No** (external Doxygen) | **Yes** -- `///`, `//!` (`rustdoc` + doctests) | **Yes** -- `///`, `//!` (`zig build-docs`) | **Partial** -- `//` above decls (`odin doc`) | **No** (external / comments) | **Yes** -- `///`, `/** ... */` (DocC) |
| **Built-in doc & style enforcement** | **Yes** -- `vexlang lint` enforces SPDX, Javadoc, `Example:` blocks, ASCII-only, and zero `//` for `library/` core files (user code is free to comment its own way) | **No** (external `clang-tidy`) | **No** (external `clang-tidy`) | **Yes** -- `missing_docs` lint + `clippy` + `rustfmt` | **Yes** -- `zig fmt` (no doc lint) | **No** (external tools) | **No** | **No** (external SwiftLint) |
| **Compiler contract annotations** | **Yes** -- `#hotcode` (transitive zero-alloc), `#coldcode`, `#discrete` (GPU-legal), `#notnull`, `#nonzero`, `#bounded`, `#absolute`, `#closeable`, `#final`, `#override`, `#overload`, `#platform_*` | **Partial** (C23 `[[...]]`: `nodiscard`, `deprecated`, `fallthrough`, `unsequenced`) | **Yes** (`[[nodiscard]]`, `[[likely]]`, `[[assume]]`, etc.) | **Yes** (`#[inline]`, `#[must_use]`, `#[cfg(...)]`, `#[repr(...)]`) | **Partial** -- keyword modifiers + `@setRuntimeSafety` / `@branchHint` | **Yes** -- `@(private)`, `@(require_results)`, `#bounds_check`, `when ODIN_OS` | **Yes** -- `#must`, `#no_abc`, `#foreign`, `#if OS` | **Yes** -- `@available`, `@inlinable`, `@Sendable`, `@MainActor`, `#if os(...)` |
| **User-defined annotations** | **Yes** -- `Annotation` class + 7 `AnnotationCategory` groups (`DOCUMENTATION`, `VALUE`, `FUNCTION`, `PLATFORM`, `METAPROGRAMMING`, `CHECK`, `PACKAGE`) + `#intention` | **No** | **No** | **Yes** -- custom attribute proc macros | **No** | **Partial** -- struct field tags (`"json:..."`) | **Yes** -- `@Note` compile-time notes on decls | **Yes** -- `@propertyWrapper` + attached macros |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Line comments (`//`)** | **Yes (user code)** (`lint` bans in `library/`) | **Yes** (`//`) | **Yes** (`//`) | **Yes** (`//`) | **Yes** (`//`) | **Yes** (`#`) | **Yes** (`#`) |
| **Block comments (`/* ... */`)** | **Yes** (`/* */`, `/** */`) | **Yes** (`/* ... */`, non-nesting) | **Yes** (`/* ... */`, non-nesting) | **Yes** (`/* ... */`, non-nesting) | **Yes** (`/* */` + nestable `/+ +/`) | **Yes** (`#[ ... ]#`, nestable) | **Partial** (triple-quoted docstrings) |
| **Structured doc comments** | **Yes** (`/** ... */` + `#document`) | **Yes** -- `///` XML doc comments | **Yes** -- `/** ... */` Javadoc (`javadoc` tool) | **Yes** -- `//` above decls (`go doc` / `pkgsite`) | **Yes** -- `///` / `/** */` (`ddoc` built into compiler) | **Yes** -- `##` (`nim doc` + runnable examples) | **Yes** -- Python-style docstrings (`mojo doc`) |
| **Built-in doc & style enforcement** | **Yes** (`vexlang lint` on `library/`) | **Yes** -- Roslyn analyzers + `dotnet format` | **No** (external Checkstyle / Spotless) | **Yes** -- `gofmt` + `go vet` | **Partial** -- `dmd -D` doc check (external `dfmt`) | **Partial** -- `nimpretty` | **Yes** -- `mojo format` |
| **Compiler contract annotations** | **Yes** (`#hotcode`, `#discrete`, `#notnull`, etc.) | **Yes** -- `[MethodImpl]`, `[SkipLocalsInit]`, `[RequiresUnreferencedCode]`, `#if` | **Partial** -- `@Override`, `@Deprecated`, `@SuppressWarnings`, `@FunctionalInterface` | **Partial** -- `//go:build`, `//go:noinline`, `//go:embed` directives | **Yes** -- `@safe`, `@nogc`, `pure`, `nothrow`, `version(...)` | **Yes** -- `{.noSideEffect, gcsafe, inline, raises: [].}` | **Yes** -- `@always_inline`, `@register_passable`, `@parameter` |
| **User-defined annotations** | **Yes** (`Annotation` + 7 categories) | **Yes** -- custom `[Attribute]` classes (runtime + compile-time) | **Yes** -- `@interface` annotations (source/class/runtime retention) | **Partial** -- struct field tags only (`json:...`) | **Yes** -- `@UDA` (any value/type attachable) | **Yes** -- custom `{.pragma.}` + macro pragmas | **Partial** -- decorator-style compile-time annotations |

---

## 9. Memory Model, Aliasing, Exotic Scalars & Security Primitives

| Feature | vexlang | C23/C99 | C++23 | Rust | Zig | Odin | Jai | Swift |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Default memory strategy** | Compiler-internal **16 KiB** CPU slabs + Doctor auto-deconstruct + 8-slot `paged<T>` pool (zero GC, zero user `malloc`/`free`) | Manual (`malloc`/`free`) | Stack + RAII + manual | Ownership + borrow checker (zero GC) | Manual + explicit `Allocator` | Manual + implicit `context.allocator` | Manual + implicit `context.allocator` + temp | ARC (reference counting) + `~Copyable` ownership |
| **Static UAF / double-free / aliasing proofs** | **Partial (strong & growing)** -- `[UAF]`, `[DOUBLE-FREE]`, `[LEAK-OVERWRITE]`, `[LIFE-DECON]`, and `[ALIAS]` (`ALIAS-001/002/003` live); **honest gap:** indirect `fn(...)`, dynamic dispatch, and heap-graph aliasing not yet proved | **No** | **No** (sanitizers / static analyzers only) | **Yes** -- full borrow checker across references & closures | **No** (runtime GPA leak/safety checks in Debug) | **No** (tracking allocator in Debug) | **No** | **Partial** -- ARC prevents UAF on classes; `~Copyable` + `borrowing`/`consuming` for value ownership |
| **Static cross-thread data-race proof** | **No (known gap)** -- `atomic<T>`, `sync<T>` (`[SYNC-DEADLOCK]`), and `mail<T>` exist, but no static `Send`/`Sync` proof on shared boxed handles yet | **No** | **No** | **Yes** -- `Send` / `Sync` traits enforced at compile time | **No** | **No** | **No** | **Yes** -- Swift 6 strict concurrency (`Sendable` + actors) |
| **Fixed-point & bitfield lane primitives** | **Yes** -- `fix64` (Q32.32), `fix128` (Q64.64), `b16`, `f16`, `bit1..bit64`, and MSB-first `(bitN)` scalar lane views | **Partial** -- `_BitInt(N)` (C23), no native fixed-point | **No** (libraries only) | **No** (crates only) | **Partial** -- arbitrary `u1..u65535`, `f16..f128`; no native fixed-point | **Partial** -- `f16..f64`, `quaternion`, `bit_field`; no fixed-point | **No** (standard ints/floats) | **No** (libraries only) |
| **Secret & burn-once wrappers** | **Yes** -- `secure<T>` (outermost constant-time isolation + zero-on-release + Doctor leak/GPU proofs) & `transient<T>` (burn-once, non-escaping) | **No** (`memset_explicit` in C23) | **No** (libraries) | **No** (`zeroize` / `secrecy` crates) | **No** (`std.crypto.utils.secureZero`) | **No** | **No** | **No** |
| **Disk-backed paged buffer primitive** | **Yes** -- first-class `paged<T>` (16 KiB base, auto-grow, `Paged.evict`, 8-slot recycle pool) | **No** (manual `mmap`) | **No** (manual `mmap`) | **No** (crate) | **No** (manual `mmap`) | **No** (manual `mmap`) | **No** (manual `mmap`) | **No** (Foundation `Data(contentsOf:options:.mappedIfSafe)`) |
| **4-tier wrapper nesting enforcement** | **Yes** -- compile-time nesting matrix (`secure`/`transient` -> `sync`/`atomic`/`mail`/`lazy`/`reactive` -> `future`/`maybe`/`probable`/`coexist` -> `virtual`/`paged`/`array`) | **No** | **No** | **No** (composable freely; e.g. `Arc<Mutex<Option<T>>>`) | **No** | **No** | **No** | **No** |
| **Runtime footprint & backend maturity** | **Early (honest gap)** -- fast zero-clang ARM64 Mach-O; `difference` bench is **~6.1 MB live RSS (`7.97 MB` peak) vs 2.6 MB C (~2.3x; down from 21.7 MB)** and **330 KB vs 261.2 KB binary (1.26x)**; macOS ARM64 primary | **Best-in-class** -- minimal RSS/binary, all platforms | **Mature** -- minimal overhead, all platforms | **Mature** -- minimal overhead, all platforms | **Growing** -- tiny binaries, built-in cross-compile | **Growing** -- small binaries, macOS/Linux/Win | **Closed beta** -- ultra-fast compile, x64/LLVM | **Mature** -- larger runtime/binary, Apple-first |

#### Managed, Hybrid & GPU-Systems

| Feature | vexlang | C# 14 | Java 25 | Go | D | Nim | Mojo 1.0 |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Default memory strategy** | Zero-GC 16 KiB slabs + Doctor | Tracing GC + stack `struct`/`Span<T>` + `unsafe` | Tracing GC (ZGC/G1) + Panama off-heap `MemorySegment` | Low-latency tracing GC + escape analysis | Tracing GC by default + `@nogc` manual/RAII | Deterministic ARC/ORC (zero stop-the-world GC) | Zero-GC ownership + ASAP destruction |
| **Static UAF / double-free / aliasing proofs** | **Partial** (`[UAF]`, `[DF]`, `[ALIAS]`) | GC prevents UAF (unsafe/native pointers unchecked) | GC prevents UAF (Panama `Arena` checks lifetime at runtime) | GC prevents UAF | GC prevents UAF; `@live` / `dip1000` partial in `@nogc` | ARC/ORC prevents UAF on `ref`; raw `ptr` unchecked | **Partial** -- ownership/origins evolving (incomplete vs Rust) |
| **Static cross-thread data-race proof** | **No** (known gap) | **No** (runtime locks/channels) | **No** (runtime locks + Virtual Threads) | **No** (runtime `-race` detector) | **Partial** -- `shared` + `immutable` type qualifiers | **Yes (partial)** -- `{.gcsafe.}` + isolated `Channel` / `Isolated[T]` | **No** (runtime sync) |
| **Fixed-point & bitfield lane primitives** | **Yes** (`fix64/128`, `b16`, `f16`, `bit1..64`) | `Half` (`f16`), `decimal` (base-10), `Int128`; no native fixed-point | **No** (`BigDecimal` heap class; `Float16` incubating) | **No** (standard ints/floats) | **No** (std `bitfields` template) | **No** (libraries) | **Yes (SIMD)** -- `DType` (`bf16`, `f16`, `f8`, `SIMD[T, N]`); no fixed-point |
| **Secret & burn-once wrappers** | **Yes** (`secure<T>`, `transient<T>`) | `CryptographicOperations.ZeroMemory` (manual) | **No** (manual `Arrays.fill`) | **No** (manual zeroing) | **No** | **No** | **No** |
| **Disk-backed paged buffer primitive** | **Yes** (`paged<T>`) | `MemoryMappedFile` (stdlib) | `FileChannel.map` / Panama `MemorySegment` | `syscall.Mmap` (manual) | `std.mmfile` | `std/memfiles` | **No** (manual `mmap`) |
| **4-tier wrapper nesting enforcement** | **Yes** (compile-time matrix) | **No** | **No** | **No** | **No** | **No** | **No** |
| **Runtime footprint & backend maturity** | **Early** (v0.1.5, macOS ARM64) | **Mature** -- JIT + NativeAOT (~2-10 MB trimmed binaries, all OSes) | **Mature** -- JVM/GraalVM (higher RSS/startup, Leyden AOT improving) | **Mature** -- fast compile, ~2-15 MB static binaries, all OSes | **Mature** -- LDC/GDC native binaries, smaller ecosystem | **Mature** -- compiles via C/C++ to tiny native binaries | **v1.0 (Aug 2026)** -- MLIR native/GPU; young ecosystem |

---

## 10. Honest Ledger: Where vexlang Leads vs. Where Other Languages Beat It Today

### Where vexlang Has a Genuine Architectural Edge
- **Unified CPU + GPU `#discrete` graphics + compute pipeline with zero-Xcode AIR/`.metallib` emission:** Writing fragment/MRT shaders and flat `param` uniform packs in the same language and compiling them straight from trimmed `.vexc` IR into Apple-verified `.metallib` bytes inside the native Mach-O binary is unique among these languages. Mojo 1.0 matches and surpasses vexlang on cross-vendor GPU *compute* (CUDA/ROCm/Metal via MLIR), but does not target graphics vertex/fragment/MRT render pipelines.
- **Java/C#-grade class & Javadoc ergonomics with zero GC:** 1-class-per-file, `/** ... */` Javadoc, sealed-by-default classes, `abstract class` single-chain inheritance, and `#override` -- without paying for a JVM, .NET runtime, or tracing GC.
- **Two-way overloading with `#overload` readability warnings:** Disambiguating `f32`/`f64`/`fix64` overloads by both parameter types and expected return type without caller-side casts beats C, C++, Zig, Odin, Jai, C#, Java, Go, D, Nim, and Mojo on numeric ergonomics (only Swift shares return-type overloading).
- **First-class domain wrappers enforced by the compiler:** `paged<T>`, `secure<T>`, `transient<T>`, `virtual<T>`, `probable<T>`, `param` packs, `varutf8(N)`, and `#hotcode` transitive zero-alloc proofs eliminate entire classes of boilerplate and footguns at compile time.
- **Tiny 17-keyword surface with zero-fallthrough `switch`, 4-form `for`, and built-in doc/style linting:** Keeps the grammar small (even smaller than Go's 25 keywords) without sacrificing null narrowing, bounds proofs, or `#reflect`/`#implements` mixins.

### Where Other Languages Clearly Beat vexlang Today
- **Soundness & concurrency proofs (Rust, Swift 6):** Rust's borrow checker proves aliasing across indirect calls, closures, and heap graphs, and both Rust (`Send`/`Sync`) and Swift 6 prove data-race freedom statically. vexlang's `[ALIAS]` and `[LIFE-DECON]` checks cover direct/transitive calls and owned slots, not yet indirect `fn(...)`, heap graphs, or cross-thread handle races.
- **Cross-vendor GPU compute (Mojo 1.0):** Mojo 1.0 lowers in-language compute kernels through MLIR across NVIDIA CUDA, AMD ROCm, and Apple Silicon today; vexlang's GPU backend is currently macOS Metal live with Linux Vulkan and Windows DX12 still pending.
- **Metaprogramming & custom allocators (Zig, Jai, C++, Odin, D, Nim):** Zig `comptime`, Jai `#run`, D CTFE/mixins, Nim hygienic AST macros, C++ templates/`constexpr`, and Odin/Zig explicit allocators give power users total control over codegen and memory layout that vexlang deliberately restricts.
- **Pattern matching & error ergonomics (Rust, C# 14, Java 25, Zig, Odin, Swift):** Deep destructuring, match guards (`when` / `where` / `if`), and `?`/`try`/`or_return` propagation are much more ergonomic than manual `switch` over `coexist<T, *Error>`.
- **Capturing closures (C++, Rust, Swift, C#, Java, Go, D, Nim):** vexlang only supports captureless lambdas (`(u32 x) { ... }`).
- **Footprint, portability & ecosystem maturity (C, C++, Rust, Zig, Odin, Swift, C#, Java, Go, D, Nim):** vexlang is v0.1.5, macOS ARM64 primary, with ~2.3x live RSS overhead vs C on `difference` (down from 8.3x after fixing `vex_runtime.c` and `watch_os.c`), pending Linux Vulkan / Windows DX12 parity, pending `array<T>` overload element preservation, and no self-hosted compiler yet.
