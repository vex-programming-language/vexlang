# Philosophy

**vex lang** (`.vex`) is built around one target: **a boring, predictable systems language that still feels lively to write** -- less verbose where ceremony is noise, still verbose where clarity and safety matter, with clean syntax flavor and strict consistency across the whole stack.

This document explains *why* the language is shaped the way it is. For the exact grammar, types, and diagnostics, see [`spec/SPEC.md`](spec/SPEC.md) and [`spec/LEXICAL_RULES.md`](spec/LEXICAL_RULES.md).

---

## 1. Boring Where It Counts, Lively Where You Write

Systems languages fail in two opposite ways: either they pile on clever syntax and implicit magic until nobody can read a line without running the compiler in their head, or they strip away so much ergonomics that writing ordinary code feels like filling out tax forms.

Vex splits the difference deliberately:

- **Boring semantics:** No garbage collector, no hidden exceptions, no silent narrowing conversions, no implicit operator overloading, no `switch` fallthrough, no macro preprocessor rewriting syntax behind your back. You can read a function top to bottom and know what it allocates, what it calls, and where it exits.
- **Lively ergonomics:** Variadic `Console.print("hello", " ", "world")`, first-class `range` and `for`-in loops (`[0, 10]`, `[0, 10, 2]`), zero-heap `param` tagged unions with exhaustive `switch`, generic SIMD vectors and rectangles (`vec2<f32>`, `Rect(0, 0, 1280, 720)`), truthy conditions, and fluent `(self)` method chaining.

The goal is code that looks calm and readable six months later, while still feeling fast and direct while you are writing it.

## 2. Less Verbose, Still Verbose

Verbosity is not inherently good or bad -- it depends on *what* you are spending characters on.

**Cut ceremony that adds no signal:**

- **Public by default:** There is no `public` keyword. Everything is public unless marked `internal` or `private`.
- **No header files:** One `.vex` file defines the class, its layout, and its methods. No `.h`/`.c` duplication by hand (`vexc` generates the C23 pair 1-to-1 when targeting C23).
- **No manual `malloc`/`free` plumbing:** `construct(...)` allocates from the runtime arena; Doctor proves non-escaping local lifetimes and cleans them up at scope exit, while `deconstruct(x)` handles explicit early release.
- **No `default:` keyword or break boilerplate:** `switch` arms require braces with zero fallthrough, support multi-case lists (`case A, B: { ... }`), and use `else: { ... }` as the fallback.
- **No shorthand alias soup:** Instead of memorizing 26 suffixes (`vec2f`, `vec3d`, `vec4q`, `mat3f`, `rectu`), there is one uniform generic form: `vec2<T>`, `mat3<T>`, `rect<T>`.

**Keep explicitness where bugs hide:**

- **Statically typed by default:** Every binding, parameter, and return type is spelled out. No surprise type coercions or implicit narrowing casts.
- **Explicit `self`, `#overload`, and `#override`:** Instance methods take `self` explicitly; secondary overloads declare `#overload`; overridden abstract methods declare `#override`.
- **Unsigned `u32` as the default integer:** Counts, indices, lengths, and dimensions default to `u32` (and `bytes`/`u64` for memory sizes) instead of signed `int`, eliminating whole classes of negative-index and sign-flip bugs.
- **Structured documentation over stray comments:** Line comments (`//`) are banned. Public classes and methods use Javadoc (`/** ... */`) with explicit `Scope and Limitations` blocks so contracts live right above declarations instead of buried inside function bodies.

## 3. Every File Gets Its Own Identity (Not Heavy OOP)

Every `.vex` file defines one top-level `class` whose name matches the filename case-sensitively (`Vec2.vex` -> `class Vec2`, `Http.vex` -> `class Http`), inside a `#package` that matches its directory path, with an acyclic `#import` graph (`[IMPORT-CYCLE]`).

That looks like Java or C# on the surface, but Vex is **not** heavy OOP:

- A `class` is a **file-scoped identity and module boundary** -- one place that owns one data layout (`struct { ... }`) and the operations on it -- not an invitation to build five-level inheritance trees.
- Prefer flat value `struct`s, `#primitive class` value types (`vec2<T>`, `mat4<T>`, `rect<T>`), `param` tagged unions, `enum` bare tags, and composition over deep class hierarchies.
- When you open any file in a 2,000-file workspace, the filename tells you the exact type name, the directory tells you the exact `#package`, and the file holds the entire surface of that unit.

## 4. 17 Keywords, Annotation-Heavy by Design

Vex keeps its core grammar frozen at **17 reserved keywords** (plus boolean/null literals):

| Group | Keywords |
| :--- | :--- |
| Types & structure (3) | `class`, `abstract`, `struct` |
| Visibility (2) | `internal`, `private` |
| Lifecycle & functions (3) | `construct`, `fn`, `self` |
| Control flow (9) | `return`, `if`, `else`, `while`, `for`, `switch`, `case`, `break`, `continue` |

Everything beyond core control flow and structure lives in **`#annotations`**:

- **Performance & execution tiers:** `#hotcode` (zero-alloc, zero-I/O hot path, enforced transitively), `#coldcode` (cold-only paths that hot code cannot call), `#discrete` (pure CPU/GPU portable math and kernels), `#parallel`, `#packed`.
- **Type & memory contracts:** `#primitive`, `#scalar`, `#handle`, `#nullable`, `#notnull`, `#closeable`, `#bounded`.
- **API & dispatch clarity:** `#overload`, `#override`, `#export`, `#document`, `#manifest`.
- **Platform & FFI seams:** `#platform_macos`, `#platform_linux`, `#platform_windows`, `#extern`, `#intrinsic`.

Keeping the keyword set tiny means the parser stays simple and new identifiers rarely collide with grammar words, while `#annotations` make every compiler contract visible and greppable right above the declaration it governs.

## 5. One Uniform Generic Model

Built-in value primitives and container wrappers follow the exact same generic syntax:

- **Math & geometry (`vex.primitive`):** `vec2<T>`, `vec3<T>`, `vec4<T>`, `mat2<T>`, `mat3<T>`, `mat4<T>`, `rect<T>` (constrained to numeric `#scalar T`).
- **Ownership, concurrency, & safety wrappers (`vex.primitive`):** `array<T>`, `maybe<T>`, `coexist<T...>`, `atomic<T>`, `sync<T>`, `future<T>`, `lazy<T>`, `mail<T>`, `parallel<T>`, `probable<T>`, `reactive<T>`, `secure<T>`, `transient<T>`, `virtual<T>`.

Any class declaring a `#primitive` alias must be declared `#primitive class` (`[PRIMITIVE]`). Lowercase `#primitive` aliases (`vec2<T>`, `rect<T>`, `array<T>`, `mail<T>`) exist in type position only -- calling a lowercase alias as a function is rejected (`[PRIM-CTOR]`). Every constructible `#primitive class` must explicitly declare `construct(...)` or `#intrinsic construct(...)` (no hardcoded compiler constructors), and target-type generic inference lets you write `vec2<u32> x = Vec2(23, 23);` or `array<u32> arr = Array(233);` without repeating `<T>`. Single-value boxed primitives (`mail<u32> stuff = 32;`) declare no `construct(...)` and initialize directly by value; multi-field primitives (`vec2..4<T>`, `mat2..4<T>`, `rect<T>`) are compound value types with zero auto-wrapping or auto-unwrapping.

Operators stay strict: `vecN<T>` and `matN<T>` require matching dimensions and matching scalar types (`vec2<u64> * vec3<f32>` and `vec2<u64> * vec2<f32>` fail with `[OP-MATH]`), and `rect<T>` rejects raw `+ - * /` (`[OP-RECT]`) in favor of explicit methods (`translate`, `scale`, `inset`, `expand`, `intersect`, `unite`, `contains`) with unsigned-safe zero-clamping so `Rect(0, 0, 1280, 720)` never underflows.

## 6. Zero-GC Memory & Compile-Time Proofs

Vex avoids both tracing garbage collectors and manual `malloc`/`free` bookkeeping:

- **Runtime-owned arenas & generational handles:** Objects allocate from the runtime's page-pooled arena with 16-byte generation-checked handles (`id` + `pointer`), catching stale handle dereferences deterministically instead of corrupting memory.
- **Doctor static proofs:** Before codegen, Doctor checks local lifetimes (automatic scope-exit cleanup, use-after-free `[UAF]`, double-free `[DF]`), `#nullable` alias overwrites (`[LEAK-OVERWRITE]`), `#closeable` resource leaks (`[UNCLOSED]`), `#hotcode`/`#coldcode` isolation (`[HOT-COLD]`, `[HOT-CALLS-COLD]`), `secure<T>` constant-time/no-leak rules, `transient<T>` burn/escape rules, and static `substrate` stack/heap footprints.
- **Fail-fast traps:** When a dynamic invariant fails (out-of-bounds index, divide-by-zero, stale handle, invalid shift), the runtime aborts immediately with a structured crash dump pointing to the exact source line.

## 7. Pure Vex First, Thin `#extern` Seams

Standard library features belong in pure `.vex`, not hardcoded inside the compiler:

- **Pure `.vex` by default:** Collections, math, formatting, parsing, networking, and state machines live in `vex.*` as normal Vex classes.
- **Class-private `#extern`:** OS and hardware bindings (`MacOS`, `Linux`, `Windows`, Metal/Vulkan, sockets, threads) use thin, single-call `#extern` declarations that are strictly private to the owning class so C/OS ABI details never leak across package boundaries.
- **Reserved `#intrinsic`:** Only for operations that genuinely require compiler or hardware lowering (`System.*`, `Class.*`, `Object.*`, variadic `Console.print`, GPU/SIMD intrinsics).

## 8. Versioning & Longevity (`v0` to `v1` but never a `v2` itself)

- **Language syntax stays at `v0`** while `vexc` is written in C23 and until `vexc` self-hosts in Vex (`v1`).
- **The language syntax never goes to `v2` on its shape.** Once `v1` locks, syntax stays stable -- only the compiler (`vexc`), native backends, tooling (`vex-lsp`, `vexlang`), and `vex.*` libraries evolve.

## 9. Scope and Limitations

- **Very early in development:** `vex lang` started in December 2026 (`v0.1.0` on 2026-12-06; `v0.1.5` on 2026-12-20) -- it is not even a month old yet, and the roadmap is still long.
- **Primary platform:** macOS ARM64 is the main verified target for C23 `-O2`, `--native` zero-Clang ARM64 Mach-O builds, and Metal `#discrete` GPU kernels. Linux and Windows targets are wired at the binding/emitter level but not yet battle-tested at parity.
- **Self-hosting in progress:** The Vex-in-Vex compiler under `compiler/vex/` is actively being built out alongside the C23 bootstrap compiler (`compiler/c23/`).
- **Expect churn during `v0.1.x`:** Standard library package layouts, diagnostics, and compiler internals will keep tightening as real applications and libraries (`core`, `darling`, `meld`) exercise them.
