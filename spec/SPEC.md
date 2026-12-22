# vex lang Specification (v0 -- Frozen 23-Keyword Surface)

**vex lang** (`.vex`) is a zero-GC systems language transpiled 1-to-1 to C23 (`.h` + `.c` pairs with `#line` directives). The language stays at **v0** until `vexc` self-hosts (`v1`), and the **language syntax itself never goes to v2** -- only the compiler (`vexc`) and core libraries evolve.

All memory arenas (`re`) live **inside the compiler and runtime**. Every `construct(...)` allocates automatically from the runtime arena, and `deconstruct(obj)` invokes `close(self)` (if present) and frees safely with zero manual `malloc`/`free` or arena-pushing boilerplate.

## 1. The 23 Reserved Words

On Go's counting rule (excluding `true`, `false`, `null`), `vex` has **20 grammar keywords**:

- **Types & structure (3):** `class`, `abstract`, `struct`
- **Visibility & concurrency (3):** `internal`, `private`, `atomic`
- **Lifecycle & FFI (3):** `construct`, `deconstruct`, `extern`
- **Functions & literals (5):** `self`, `return`, `true`, `false`, `null`
- **Control flow (9):** `if`, `else`, `while`, `for`, `switch`, `case`, `default`, `break`, `continue`

`fn` is a first-class primitive type (void return and function value type). Compiler directives (`#package`, `#import`, `#override`, `#native`) and internal `intrinsic` are not user keywords. Removed keywords (`public`, `interface`, `inherits`, `final`, `enum`, `annotation`, `do`, `sizeof`, `push_context`) are rejected with `[LEX-008]`.

## 2. Files, Packages, and Case-Sensitive Naming

- Every `.vex` file defines one top-level `class` whose name matches the filename **case-sensitively** (`Annotation.vex` -> `class Annotation`).
- `#package a.b.c` matches the directory structure relative to the package root.
- `#import a.b.c.ClassName` (and `#import a.b.c.Outer::Inner::Deep` for nested classes) must form an acyclic graph (`[IMPORT-CYCLE]`).

## 3. Primitive Types, Numeric Separators, & Typed Block Pointers

- **Integers (`u32` default):** `u8`, `u16`, `u32`, `u64`, `u128`, `i8`, `i16`, `i32`, `i64`, `i128`, `bytes`. **Use `u32` as the default integer type** for all non-negative counts, indices, lengths, capacities, loops, and return values to prevent sign-flipping bugs; reserve `i32` / `i64` for genuinely negative numbers and OS exit codes (`i32 main(string... args)`).
- **Floats:** `b16`, `f16`, `f32`, `f64`.
- **Numeric `_` separators & suffixes:** Decimal, hex, binary, and float literals accept `_` digit separators (`1_000_000`, `0xFF_FF`, `0b1010_0101`, `3.14_159`). Hyphen separators (`1-000`), C/Java integer suffixes (`1000L`, `1000u`, `1000UL`), and float suffixes on bare integers (`1000f`) are rejected (`[LEX-009]`). Broken string/char literals (`"hello`, `''`, `'ab'`) and non-ASCII smart quotes (U+201C/U+201D) are rejected (`[LEX-010]`, `[LEX-011]`).
- **Text & Slices:** `bool`, `utf8` (8-bit UTF-8 code unit), `utf8[]` (mutable UTF-8 buffer with `UTF8` utility class), `string` (immutable UTF-8 view with `.len`, `s[i]`, `s[first, last]`, `String.sub(s, start, end)`, `String(utf8[] buf)` cloning constructor, `==`/`!=`), `T[]` (typed block pointer instantiated via `T[n]`, cleared with `{}`, copied via `Array.copy(...)`, freed via `deconstruct(t)`).
- **Dynamic, Function, & Sizing:** `any`, `null` (paired with `#notnull`), `fn` (void return / function value primitive), `(fn) call()` (explicitly discards a function call return value; rejected on variables with `[DISCARD]`), and `Object.size(T)` / `Object.size(expr)` returning `bytes`.
- **First-Class SIMD & Generic Value Primitives:** Standalone generic `#primitive class` math/geometry types constrained to numeric `#scalar T` (`vec2<T>`..`vec4<T>` in `vex.primitive.Vec2..Vec4`, `mat2<T>`..`mat4<T>` in `vex.primitive.Mat2..Mat4`, and `rect<T>` in `vex.primitive.Rect`). There are no shorthand type aliases (`vec2f`, `mat3f`, `mat4f`, `rectu`, etc. are not part of the language -- always spell the generic form `<T>`). `vecN<T>` lowers to Clang `ext_vector_type(N)` in C23 and native GPU vectors on `#discrete` targets. Operators on `vecN<T>` and `matN<T>` require matching dimensions and scalar type (`[OP-MATH]`); `rect<T>` rejects raw arithmetic operators (`[OP-RECT]`) and uses explicit `#discrete`/`#hotcode` methods with unsigned-safe clamping on `inset`/`fromBounds`.
- **`#primitive class` Symmetry & Constructor Contract (`[PRIMITIVE]`, `[PRIM-CTOR]`):** Any class declaring a `#primitive alias { ... }` layout must be declared `#primitive class Name` (`[PRIMITIVE]`). Lowercase `#primitive` aliases are type-position only; calling `vec2<u32>(...)`, `rect<u32>(...)`, `array<u32>(...)`, or `mail<u32>(...)` is a compile-time error (`[PRIM-CTOR]`). Every constructible `#primitive class` must declare `construct(...)` or `#intrinsic construct(...)` in its `.vex` source (no hardcoded compiler constructors). Generic constructor calls (`Vec2(23, 23)`, `Rect(0, 0, w, h)`, `Mat2(...)`, `Array(233)`) infer `<T>` from variable declarations, assignments, parameters, and return types; explicit `Vec3<f32>(...)` remains valid when no target type is present. Single-field `#primitive` classes (`primitiveFieldCount == 1`) without `construct(...)` initialize directly by value (`mail<u32> stuff = 32;`) and act as transparent wrappers with `call(self)`; multi-field `#primitive` classes (`primitiveFieldCount >= 2`) are compound value primitives with `self` methods and zero auto-wrapping or auto-unwrapping.

## 4. Qualifiers, Immutability, Atomics, & Visibility

- **Effectively final + `#final`:** The compiler automatically infers finality for variables that are never reassigned. Attach `#final` (an `Annotation`) to locals, parameters, fields, or methods for explicit compile-time immutability (`[FINAL]`).
- **`atomic`:** Reading an `atomic` variable or field into a non-atomic expression automatically performs a cached acquire load (`atomic_load_explicit(..., memory_order_acquire)`). Writing a non-atomic value into an `atomic` slot requires an explicit `(atomic)` cast (`[ATOMIC]`). Prefix/postfix `++` and `--` plus `+=` / `-=` on `atomic` slots lower to atomic RMW instructions.
- **Visibility:** Everything is **public by default** (`public` is removed). Restrict with `internal` (same `#package`) or `private` (same class/file).

## 5. Class Anatomy, Inheritance, `Enum`, `Annotation`, & Lambdas

- **Sealed by default:** `class Name {}` cannot be inherited (`[INHERIT]`). Only `abstract class Base {}` can be inherited in a single acyclic downward chain (`abstract -> ... -> concrete`, `[CYCLE]`, `[ABSTRACT]`). Subclass `struct {}` blocks inherit parent fields automatically without an `inherits` keyword.
- **`Enum` as a class:** Declare enum constants as static `Enum` members inside a class (`Enum RED = 1; Enum GREEN = 2;`), accessed as `Class.RED` with exhaustive `switch` verification.
- **`Annotation` as a class:** Declare annotations as static `Annotation` members (`Annotation #pragma(string... comment);`).
- **Function types, references, & lambdas:** `RetType(ParamTypes...) name`, `Math::sinf`, and arrowless captureless lambdas `(u32 x) { ... }` (zero `->` anywhere).
- **Variadics (`T...`) & intra-class calls:** Any method/function accepts a trailing `T... args` slice; methods within the same class can be called without the class prefix.

## 6. Control Flow, Operators, & Static Safety Checks

- **Loops:** `while (cond)` and unified `for` in four forms -- `for (cond)`, `for (T x : arr)`, `for (init; cond; update)`, `for (init1, init2; cond; update)` -- plus exit-required `for (;;)`.
- **Operators:** `+ - * / %`, `**` (power), `^` (XOR), `& | ~ << >>`, `&& || !`, `== != < <= > >=`, prefix `++i`/`--i`, postfix `i++`/`i--`, ternary `cond ? a : b`, compound assignments.
- **Compile-time checks (`vexc`):** `[UAF]` (including branch-sensitive deconstruct without exit), `[DOUBLE-FREE]`, `[LIFE]`, `[FINAL]`, `[ATOMIC]`, `[DISCARD]`, `[EMPTY]`, `[BLOCK]` (no bare `{}` blocks), `[RETURN]`, `[RECURSION]`, `[INFINITE-LOOP]` (`for (;;)` / `for (true)` / `while (true)` and invariant non-mutated loop conditions must have a reachable `break`/`return`/`System.crash` whose guard does not rely solely on effectively-final variables), `[FOR-STEP]` (`for` step expressions must have a side effect), `[INDEX]` (constant negative block-alloc/index/slice bounds and inverted slice bounds rejected), `[IMPORT-CYCLE]`, `[INHERIT]`, `[ABSTRACT]`, `[CYCLE]`, `[VIS]`, `[HOT]`, `[HOT-COLD]`, `[HOT-CALLS-COLD]`, `[CHAIN-SELF]`, `[SECURE-LEAK]`, `[SECURE-TIMING]`, `[SECURE-GPU]`, `[TRANSIENT-ESCAPE]`, `[TRANSIENT-BURNED]`, `[NULL]`, `[NAME]`. Unused functions are tree-shaken by default during emission and link (`-dead_strip`/`--gc-sections`).
- **`#coldcode`, Strict `(self)` Chaining, Implicit Discard, & Cold `Relational`:** `#coldcode` marks cold-path classes/methods/constructors; calling any `#coldcode` target (directly, transitively, or via `Relational.*`) from `#hotcode`/`#discrete` fails with `[HOT-CALLS-COLD]`. Instance method chaining (`a.b().c()`) is allowed only for methods taking `(self)` as parameter 0 (`[CHAIN-SELF]`), and normal return values discard implicitly at statement boundaries without a `discard` keyword (while `Error`, `coexist`, `secure`, and `#closeable` returns still warn under `W-DEAD-008`). Cold runtime symbol/schema lookup lives under the built-in `#coldcode` `Relational` module (`Relational.define`, `get`, `set`, `has`, `fields`) backed by `VexReTable` (`BE6C` magic + 16-byte generational handles).
- **`secure<T>` & `transient<T>` Proofs & Native ARM64 Lowering:** Doctor statically enforces `[SECURE-LEAK]` (no returning `secure<T>` as non-secure, storing into non-secure fields, or passing to `Console`/`Relational`), `[SECURE-TIMING]` (no branching, ternary, or `switch` on `secure<T>`), `[SECURE-GPU]` (no `secure<T>` inside `#discrete` or `Gpu`/`Buffer` calls), `[TRANSIENT-ESCAPE]` (no returning or storing `transient<T>` into fields), and `[TRANSIENT-BURNED]` (no use after deconstruct/burn). The native ARM64 Mach-O emitter lowers `VEX_OP_SECURE_*` and scrubs local stack frames + scratch registers before `RET` when `VEX_CFN_SCRUB_FRAME` is set.
- **Always-on runtime traps (including `-O2`):** Bounds checks, div/mod-by-zero, handle liveness (`if (obj)` traps on freed handles -- no `Object.freed()`), and `(Class) anyVar` unboxing (`TYPE_FAULT`). No `Try<T>` lenience.

## 7. Consolidated Standard Library (`core/`)

`core/` is organized into **8 packages**:
1. `core.re` -- Runtime memory/OS floor (`Array`, `HashMap`, `File`, `Platform`, `SystemInfo`, `HardwareInfo`, ...)
2. `core.lang` -- `String`, `UTF8`, `Vec`, `Mat`, `Console`, `System`, `Object`, `Enum`, `Annotation`, `Math`, `StrictMath`, `FastMath`, `Time`, `DateTime`, `Reflection`, ...
3. `core.structures` -- `ArrayList<T>`, `Reactive<T>`, `Bvh`, `KdTree`, `Dijkstra`, `Sort`, `MinHeap`, `Octree`, `SparseSet`, `Spotlight`, ...
4. `core.io` -- `VexHome`, `Http`, `WebSocket`, `Json`, `Tls`, `Url`, `Regex`, ...
5. `core.concurrent` -- `Thread`, `Compute`, `ReactiveThread`, `Dispatch`, `Loop`, ...
6. `core.security` -- `DarkVault`, `SecureThread` (capability-scoped secret storage & zero-on-free)
7. `core.terminal` -- `Terminal`, `ConsoleUi`, `Key`, `Mouse`, `Touch`, `KeyMap`, ...
8. `core.graphics` -- `GraphicsBackend` (Metal / Vulkan / DirectX 12 native binding surface for `graphvex`)
