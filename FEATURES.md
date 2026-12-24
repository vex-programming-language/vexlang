# vexlang Features & Language Reference

Code-verified feature inventory and cross-language comparison for **vexlang** (`.vex`), grounded directly in `language/compiler/c23/instance/instance.c`, `library/core/primitive/`, `language/runtime/`, and `library/core/`.

## Table of Contents

1. [Quick Feature Index](#1-quick-feature-index)
2. [Lexical Surface, Keywords & Operators](#2-lexical-surface-keywords--operators)
3. [Primitives (Scalar, Fixed-Point, Bitfield, Text & Math)](#3-primitives-scalar-fixed-point-bitfield-text--math)
4. [Memory, Ownership & Semantic Wrapper Primitives](#4-memory-ownership--semantic-wrapper-primitives)
5. [Control Flow & Loops](#5-control-flow--loops)
6. [Functions, Function Pointers, Lambdas & Variadics](#6-functions-function-pointers-lambdas--variadics)
7. [Classes, Polymorphism, Enums & Generics](#7-classes-polymorphism-enums--generics)
8. [Compiler Annotations (`#`-Prefixed Contracts)](#8-compiler-annotations--prefixed-contracts)
9. [Concurrency, Parallelism & GPU Compute](#9-concurrency-parallelism--gpu-compute)
10. [Memory Model, Static Proofs & Runtime Architecture](#10-memory-model-static-proofs--runtime-architecture)
11. [Standard Library (`library/core/`)](#11-standard-library-librarycore)
12. [Cross-Language Comparison](#12-cross-language-comparison)

## 1. Quick Feature Index

| Feature | Status | Vex Syntax / Summary |
| :--- | :--- | :--- |
| Keywords | Locked (17) | `class`, `abstract`, `struct`, `internal`, `private`, `construct`, `fn`, `self`, `return`, `if`, `else`, `while`, `for`, `switch`, `case`, `break`, `continue` |
| Scalar primitives | Implemented | `u8..u128`, `i8..i128`, `bytes`, `b16`, `f16`, `f32`, `f64`, `fix64`, `fix128`, `bit1..bit64`, `bool`, `utf8`, `rgba8`, `color`, `range`, `any`, `fn`, `void` |
| Strings & inline strings | Implemented | `string` (view + `+=` buffer growth), `utf8[]`, `str256` (32 B inline), `str512` (64 B inline) |
| Compound SIMD/math | Implemented | `vec2<T>`, `vec3<T>`, `vec4<T>`, `mat2<T>`, `mat3<T>`, `mat4<T>`, `rect<T>` (`#scalar T`) |
| Owned buffers & slices | Implemented | `array<T> a = Array(n);` (owned), `T[]` (non-owning view), `a[start, end]` |
| Disk-backed paged buffers | Implemented | `paged<T>` (16 KiB base, auto-16 KiB `Paged.append`, `Paged.evict`/`sync`, 8-slot recycle pool, `Paged.clearCache()`) |
| GPU-unified buffers | Implemented | `virtual<T>`, `virtual<array<T>>` (contiguous GPU memory) |
| `param` (tagged unions & flat packs) | Implemented | Two distinct forms: zero-heap tagged unions (`param Shape { circle(f64 radius), square(f64 side) };`, 16-byte register-pair ABI) for exhaustive `switch`, and flat zero-tag naturally-aligned little-endian `u8[]` uniform packs (`param FireParams { (u32, u32, f32) uniforms; }`) lowering to `[[buffer(0)]]` (MSL) / `layout(std140, binding = 0)` (GLSL) on `#discrete` fragment shaders |
| Semantic wrappers | Implemented | `atomic<T>`, `maybe<T>`, `probable<T>`, `future<T>`, `sync<T>`, `reactive<T>`, `lazy<T>`, `mail<T>`, `secure<T>`, `transient<T>`, `coexist<T>` |
| Function pointers & refs | Implemented | `T(Args...) f = ...;`, `fn(any... params) f = Console::print;`, `Math::sinf` |
| Lambdas | Implemented | Arrowless, captureless: `(u32 x) { return x + 1; }` |
| Variadics | Implemented | Trailing slice param: `fn log(string... args)` |
| Polymorphism | Implemented | Sealed by default (`class`); single-chain `abstract class Base` + `#override`, `#overload` |
| Reflection metaprogramming | Implemented | `#reflect` agnostic methods (`self` as boxed `any`, `Class.of(self)`, `Class.fields`, `Field.get<T>`) adopted via `#implements { Owner::method }` |
| Enums | Implemented | Typed 4-byte FNV-1a `Enum` constants with exhaustive `switch` checks |
| Generics | Implemented | Parameterized classes (`ArrayList<T>`, `HashMap<K, V>`) + `#scalar` constraints |
| `switch` | Implemented | Multi-case `case 1, 2:`, `else:` fallback, zero fallthrough (no `break;` needed) |
| `for` loops (4 forms) | Implemented | Range `[0, n]`, stepped `[0, n, step]`, foreach `T x : arr`, C-style |
| `while` loops | Implemented | `while (cond)` with compile-time `[INFINITE-LOOP]` exit proof |
| Error handling | Implemented | Fail-fast traps for bugs + stack `coexist<T, *Error>` (`IoError`, `ParseError`, etc.) + exhaustive `switch` |
| CPU compute / SIMD | Implemented | `vec2..4<T>`, `mat2..4<T>`, `#discrete` CPU lanes via `Discrete.run(kernel, count, ...args)` |
| GPU compute / shaders | Implemented (MSL/GLSL) / Stage B (AIR) | `#discrete` compute/vertex/fragment MRT (up to 8 targets), `param` fragment uniforms (`[[buffer(0)]]` / `binding = 0`), raw `IOSurface` Metal presentation, plus Stage B direct trimmed `.vexc -> AIR/.metallib` (`vexc metallib`) |
| Static Doctor proofs | Implemented | `[UAF]`, `[DOUBLE-FREE]`, `[LEAK-OVERWRITE]`, `[LIFE-DECON]` (`deconstruct(slot ? repl)` / `deconstruct(slot?)`, no local/foreign-field/if/loop/viral standalone `deconstruct`), `[ALIAS]` (`ALIAS-001/002/003`), `[NULL]` + `if (obj)` narrowing, `[BOUNDS]`, `[HOT]`, `[FINAL]`, `[ATOMIC]`, `[PAGED-SIZE]`, auto-deconstruct |
| C FFI | Implemented | Class-private `#extern "header.h" {}` |
| Backends | Implemented | Native ARM64 Mach-O (zero-clang), `.vexc` IR trimmer (`compactor_trim.{h,c}`), bytecode VM (`vexc run`), C23 transpiler, MSL/GLSL 450 shader emitter, Stage B direct `.vexc -> AIR/.metallib` emitter (`vexc metallib`) |

## 2. Lexical Surface, Keywords & Operators

- **17 Locked Keywords:** `class`, `abstract`, `struct`, `internal`, `private`, `construct`, `fn`, `self`, `return`, `if`, `else`, `while`, `for`, `switch`, `case`, `break`, `continue` (plus boolean literals `true`, `false`).
- **Structural Package Directives:** `#package a.b.c`, `#import a.b.c.Class` (and `#import a.b.c.Outer::Inner`), `#extern "header.h" { ... }`.
- **Forbidden Legacy Keywords:** `public`, `interface`, `inherits`, `final`, `default`, `null`, `deconstruct`, `extern`, `atomic`, `do`, `sizeof`, `alignof`, `asm`, `nullptr`, `->`, and leading `__`.
- **Visibility:** Public by default. Restrict with `internal` (same `#package`) or `private` (same class/file).
- **Numeric Literals:** Underscore digit separators (`1_000_000`, `0xFF_FF`, `0b1010_0101`, `3.14_159`). Plain integer literals without C suffixes (`u`, `ul`, `ull`, `L` are rejected); floats use `f`/`d` (`1.0f`, `2.5d`).
- **Comments:** `/** ... */` Javadoc strictly above declarations in `library/` core files (enforced by `vexlang lint`); `vexc` accepts `//` line comments in user `.vex` files.
- **Operators:** `+ - * / %`, `**` (power), `^` (XOR), `& | ~ << >>`, `&& || !`, `== != < <= > >=`, prefix/postfix `++`/`--`, ternary `cond ? a : b`, compound assignments (`+=`, `-=`, `*=`, `/=`, etc.). Zero arrow (`->`) operator anywhere.

## 3. Primitives (Scalar, Fixed-Point, Bitfield, Text & Math)

### Scalar, Fixed-Point & Bitfield Primitives

| Group | Types | Width / Notes |
| :--- | :--- | :--- |
| Unsigned integers | `u8`, `u16`, `u32`, `u64`, `u128`, `bytes` | `u32` is the default integer; `bytes` is 64-bit unsigned size/offset |
| Signed integers | `i8`, `i16`, `i32`, `i64`, `i128` | Reserved for negative numbers and OS exit codes |
| Floating point | `b16`, `f16`, `f32`, `f64` | `b16` (bfloat16, 2 B), `f16` (half, 2 B), `f32` (4 B), `f64` (8 B) |
| Fixed point | `fix64`, `fix128` | Deterministic Q32.32 (`fix64`, 8 B) and 128-bit (`fix128`, 16 B); no `fix32` currently |
| Bitfields | `bit1`, `bit2`, `bit4`, `bit8`, `bit16`, `bit32`, `bit64` | Exact bit-width unsigned masks (`1..64` bits) |
| Color | `rgba8`, `color` | `rgba8` (4 B packed `u32`), `color` (16 B `float4`) |
| Text | `utf8`, `utf8[]`, `string`, `str256`, `str512` | `utf8` (1 B code unit), `string` (16 B view), `str256` (32 B inline), `str512` (64 B inline) |
| Core / Meta | `bool`, `range`, `any`, `fn`, `void` | `range` (16 B start/end), `any` (8 B dynamic), `fn` (void return / function value) |

### Compound Math & Geometry Primitives (`#primitive class`)

| Type | Backing & Notes |
| :--- | :--- |
| `vec2<T>`, `vec3<T>`, `vec4<T>` | Generic over `#scalar T` (no `vec2f`/`vec3f` aliases); lowers to SIMD / GPU vector types |
| `mat2<T>`, `mat3<T>`, `mat4<T>` | Strict dimension and scalar type matching (`matN<T> * vecN<T>` + scalar broadcast) |
| `rect<T>` | Explicit `#discrete`/`#hotcode` geometry methods (`translate`, `scale`, `inset`, `intersect`, `unite`, `contains`); raw arithmetic rejected |

## 4. Memory, Ownership & Semantic Wrapper Primitives

All zero-import prelude wrappers live in `library/core/primitive/`:

| Wrapper | Semantics & Lifecycle |
| :--- | :--- |
| `array<T>` / `T[]` | Owned heap/slab buffer (`array<u32> a = Array(64);`, released via `deconstruct(a)`) vs. non-owning slice view `T[]` (`a[start, end]`) |
| `paged<T>` | Unlinked-file `mmap(MAP_SHARED)` bulk storage (>= 16 KiB). Starts at 16 KiB inside a 256 MiB `PROT_NONE` reservation, auto-grows in exact 16 KiB increments via `Paged.append(p, slice)`, evicts resident RAM via `Paged.evict(p)` (`msync(MS_SYNC \| MS_INVALIDATE)` + `madvise(MADV_DONTNEED)`), recycles up to 8 warm handles on `deconstruct(p)` (trimmed back to 16 KiB), and drains with `Paged.clearCache()` |
| `virtual<T>` / `virtual<array<T>>` | Contiguous GPU-unified memory shared with `#discrete` compute kernels |
| `transient<T>` | Scoped temporary buffer with explicit `Transient.wipe(t)` |
| `secure<T>` | Secret storage guaranteed to zero memory on release + `Secure.wipe(s)` |
| `atomic<T>` | Lock-free acquire loads, RMW `++`/`--`/`+=`/`-=`, explicit `(atomic)` store cast |
| `maybe<T>` | Explicit optional/nullable wrapper |
| `probable<T>` | Confidence-carrying value wrapper |
| `sync<T>` | Synchronized shared state with reentrancy checks |
| `future<T>` | Asynchronous task/result handle |
| `mail<T>` | Message-passing channel/mailbox |
| `reactive<T>` | Observable reactive value with subscriber hooks |
| `lazy<T>` | On-demand deferred evaluation wrapper |
| `coexist<T>` | Coexisting multi-representation / tagged value wrapper |

### Wrapper Nesting Hierarchy (4-Tier Enforcement)

`vexc` enforces a strict outside-to-inside 4-tier nesting matrix (backed by `compiler.properties` `[GENERIC-BOUND]` / `[PAGED-SIZE]` rules) across locals, fields, module vars, params, and return types:

- **Tier 0a -- Sealed Outermost Domains (`secure<T>`, `transient<T>`):** Must sit at the very top and can never be nested inside another wrapper. `secure<T>` may wrap Tier 1/2/`array<T>` (never `virtual`/`paged`); `transient<T>` may wrap non-async Tier 2 (`maybe`, `probable`, `coexist`) and `array<T>`.
- **Tier 0b -- Hardware/Backing Resource Leaves (`virtual<T>`, `paged<T>`):** May only hold POD scalars/string/`array<POD>` (`paged<T>` requires `array<POD>` >= 16 KiB). May be owned by Tier 1/2 (`future<virtual<array<f32>>>`, `sync<paged<array<u8>>>`), never inside `secure`/`transient`/`atomic`.
- **Tier 1 -- Concurrent (`sync<T>`, `mail<T>`, `lazy<T>`, `atomic<T>`, `reactive<T>`):** `atomic<T>` accepts lock-free scalars or `array<T>` (atomic array pointer swap), distinct from `array<atomic<T>>` (array of atomics). Only `sync<lazy<T>>` is permitted within Tier 1; `reactive<T>` is already atomic with callbacks and cannot wrap other concurrent wrappers.
- **Tier 2 -- Object-Based (`future<T>`, `maybe<T>`, `probable<T>`, `coexist<T...>`):** Directional nesting only (`future<maybe<T>>`, `future<coexist<...>>`, `maybe<probable<T>>`; reverse pairs like `maybe<future<T>>` or `probable<maybe<T>>` are rejected).
- **Free Leaf (`array<T>`):** Does not consume nesting depth and is the only wrapper allowed to self-nest (`array<array<T>>`). Self-nesting (`X<X<T>>`) and `fn`/`void` payloads are forbidden on all other wrappers.

## 5. Control Flow & Loops

### Conditionals (`if` / `else`)

```vex
if (count == 0) return;

if (score >= 90) {
    grade = 1;
} else {
    grade = 2;
}
```

### `switch` (Zero Fallthrough, Multi-Case, `else:`)

```vex
switch (kind) {
    case 0: return 10;
    case 1, 2: return 20;
    case 3: {
        total += 5;
        return total;
    }
    else: return 0;
}
```

### `while` Loops

```vex
u32 i = 0;
while (i < limit) {
    sum += buf[i];
    i++;
}
```

### `for` Loops (All 4 Forms)

```vex
/** 1. Range loop [start, end) */
for (u32 i : [0, len]) {
    sum += arr[i];
}

/** 2. Stepped range loop [start, end, step] */
for (u32 i : [0, len, 2]) {
    evenSum += arr[i];
}

/** 3. Foreach over slice or array */
for (u32 item : arr) {
    sum += item;
}

/** 4. C-style / multi-init loop (step must have a side effect) */
for (u32 i = 0, u32 j = len; i < j; i++) {
    sum += i;
}
```

## 6. Functions, Function Pointers, Lambdas & Variadics

```vex
/** Value-returning function pointer */
f32(u32, f32) transform = Math::sinf;

/** Void function pointer with variadic params */
fn(any... params) logger = Console::print;

/** Arrowless, captureless lambda */
u32(u32) doubleIt = (u32 x) { return x * 2; };

/** Variadic method */
fn logAll(string... lines) {
    for (string line : lines) {
        Console.print(line);
    }
}

/** Explicit return-value discard */
(fn) HashMap.remove(map, key);
```

## 7. Classes, Polymorphism, Enums & Generics

- **One top-level `class` per `.vex` file** matching filename case-sensitively (`Foo.vex` -> `class Foo`).
- **Sealed by default:** Concrete `class` cannot be subclassed. Only `abstract class Base` participates in single-chain inheritance (`abstract -> ... -> concrete`). Subclasses inherit parent `struct {}` fields automatically.
- **Overrides & Overloads:** `#override` and `#overload` are both optional as long as no two methods in the same class share the exact same name and parameter type order; adding `#override` verifies a matching superclass signature.
- **Reflection Metaprogramming (`#reflect` / `#implements`):** An `abstract class` can declare `#reflect` methods that take `self` as a boxed `any` (`VexAny`) and inspect the adopting type's runtime metadata (`Class.of(self)`, `Class.fields(...)`, `Class.functions(...)`, `Field.get<T>(self, f)`) without knowing the concrete class at compile time -- ideal for generic `toString()`, field counters, hashing, or serialization. Any concrete or abstract class adopts them with `#implements { Owner::method, ... }` (and subclasses inherit their parent's `#implements` entries automatically):

```vex
abstract class ReflectTrait {
    #reflect
    bytes fieldCount(self) {
        Field[] fs = Class.fields(Class.of(self));
        return fs.len;
    }
}

class ReflectItem {
    #implements { ReflectTrait::fieldCount }
    struct { #final i32 id, string tag }
}
```

- **Nested Classes:** Declared and imported as `Outer::Inner::Deep`.
- **Enums:** Typed 4-byte FNV-1a constants (`Enum`) verified for exhaustiveness in `switch`.
- **Generics:** Parameterized classes (`class Box<T>`) and `#scalar` numeric constraints (`class Vec3<#scalar T>`).
- **Built-in Reflection:** `Object.size/align/typeName/address/anyNull/allNull/allLive`, `Class.of/name/fullName/size/fields/functions/interfaces/equals`, `Field.get<T>`, `Function.getName/getFullName/isDiscrete/isHotcode/isColdcode/isIntrinsic/address`.

## 8. Compiler Annotations (`#`-Prefixed Contracts)

Annotations are opt-in contracts, filters, and metadata segregated into 7 `AnnotationCategory` groups (`Annotation.vex` + `AnnotationCategory.vex`). `#intrinsic`, `#primitive`, `#scalar`, and `#handle` act as filter annotations (optional in everyday code; used for generic/type filtering and Doctor support), and `#override` / `#overload` are optional as long as no two methods in the same class share the exact same name and parameter type order.

| Category (`AnnotationCategory`) | Annotations |
| :--- | :--- |
| Documentation (`DOCUMENTATION`) | `#document`, `#intention` |
| Value (`VALUE`) | `#intrinsic`, `#primitive`, `#scalar`, `#handle`, `#final` |
| Function (`FUNCTION`) | `#discrete`, `#getter`, `#setter`, `#hotcode`, `#coldcode`, `#override`, `#overload` |
| Platform (`PLATFORM`) | `#platform_macos`, `#platform_apple_silicon`, `#platform_apple_x86`, `#platform_linux`, `#platform_linux_arm`, `#platform_linux_x86`, `#platform_windows`, `#platform_win_arm`, `#platform_win_x86` |
| Metaprogramming (`METAPROGRAMMING`) | `#reflect`, `#implements` |
| Bounds / Check (`CHECK`) | `#nonzero`, `#bounded`, `#notnull`, `#absolute`, `#closeable` |
| Package (`PACKAGE`) | `#package`, `#import`, `#export`, `#extern` |

## 9. Concurrency, Parallelism & GPU Compute

- **`#discrete` Kernels & Shaders (`vex.lang.Discrete`, `vex.graphics`):** Implies `#hotcode`, restricts types to GPU-legal scalars/vectors/slices/virtual buffers/`param` packs, and forbids closures, recursion, and host I/O.
  - CPU lanes: `Discrete.run(kernel, count, ...args)` returns a flat `T[]` (value-returning) or mutates passed slices / `virtual<array<T>>` in place (`fn`-returning); tune with `Discrete.cpuLanes()` / `Discrete.setCPULanes(n)`.
  - GPU shaders: `emit_gpu.c` lowers `#discrete` compute, vertex, and multi-target fragment shaders (up to 8 MRT attachments via `VertexCompute`, `FragmentFunction`, `FragmentCompute`, `GraphicsRenderer`) to MSL and GLSL 450. Typed `param` packs (`param FireParams { (u32, u32, f32) uniforms; }`) lower to `struct _VexParams_<Cls>_<Meth>` at `[[buffer(0)]]` (MSL) / `layout(std140, binding = 0)` (GLSL) and auto-upload to fragment buffer slot 0 in `GraphicsRenderer.executeRender`.
  - Direct AIR/`.metallib` backend (Stage B + auto-wired): `emit_air_metallib.{h,c}` lowers trimmed `.vexc` `#discrete` fragment methods directly into Darwin-wrapped (`0x0B17C0DE`) LLVM/AIR bitcode (constant-buffer `addrspace(2)` `param` loads, `vec4` extract/insert, `Color(...)`, `Math.clamp`, `air.fast_*` math intrinsics, multi-block loops/branches) and packs Apple-verified macOS `MTLB` `.metallib` containers with FIPS 180-4 SHA-256 hashes. `compactor_write.c` embeds the compiled `.metallib` bytes directly into `FragmentFunction` at compile time, and `GraphicsRenderer` / `Metal.renderPipelineCreateAir` loads them at runtime via `newLibraryWithData:error:` with zero external compiler commands (still available standalone via `vexc metallib <file.vexc> -o <out.metallib>`).
- **Threads & Event Loops (`vex.concurrent`):** `Thread`, `Compute`, `Loop`, `TimeScheduler`, plus `atomic<T>`, `sync<T>`, `future<T>`, `mail<T>`.

## 10. Memory Model, Static Proofs & Runtime Architecture

- **16 KiB CPU / Contiguous GPU Law:**
  - CPU runtime slabs allocate in exact **16 KiB** pages with 10 size-class freelists (`16..8192` bytes); allocations `> 8 KiB` `mmap` 16 KiB-aligned chunks and `munmap` immediately on free.
  - `paged<T>` starts at **16 KiB**, grows automatically in **16 KiB** increments over a 256 MiB `PROT_NONE` reservation, and parks up to 8 warm handles in a bounded garbage-manager recycle pool on `deconstruct(p)` until `Paged.clearCache()` or app exit.
  - GPU memory (`virtual<array<T>>`, `GraphicsBuffer`) is allocated as contiguous buffers.
- **Static Doctor Proofs (`vexc check`):** `[UAF]` (branch-sensitive), `[DOUBLE-FREE]`, `[LEAK-OVERWRITE]` (forbids overwriting or nulling a sole live owned handle without `deconstruct` or transfer), `[LIFE-DECON]` (forbids standalone `deconstruct(...)` on locals, foreign fields `other.field`, `#final`/static/`atomic`/`sync` handles, or inside `if`/`switch`/loops virally across calls; use atomic replace `deconstruct(slot ? replacement)` or null-safe idempotent `deconstruct(slot?)`), `[ALIAS]` (`ALIAS-001` call-site `liveGroupId` overlap on mutating/deconstructing callees, `ALIAS-002` owner+handle-field overlap, `ALIAS-003` callee `deconstruct(param)` propagation to caller aliases), `[NULL]` (plus `if (obj)` / `if (!obj)` boolean lowering with flow-sensitive null narrowing), `[BOUNDS]`, `[HOT]`, `[FINAL]`, `[ATOMIC]`, `[PAGED-SIZE]`, `[DISCARD]`, `[EMPTY]`, `[BLOCK]`, `[RETURN]`, `[RECURSION]`, `[INFINITE-LOOP]`, `[FOR-STEP]`, `[IMPORT-CYCLE]`, `[INHERIT]`, `[ABSTRACT]`, `[CYCLE]`, `[VIS]`, and automatic scope-exit `deconstruct` for proven non-escaping locals.
- **Always-On Runtime Traps:** Bounds checks, div/mod-by-zero, freed-handle deref, and `(Class) any` unboxing (`TYPE_FAULT`).
- **Backends & CLI:** Native ARM64 Mach-O zero-clang backend (`vexc build`), shared `.vexc` register-IR trimmer (`compactor_trim.{h,c}`), bytecode VM (`vexc run`), C23 transpiler, MSL/GLSL 450 shader lowering, Stage B direct `.vexc -> AIR/.metallib` emitter (`vexc metallib`), and `vexlang` CLI (`lint`, `check`, `run`, `build`, `doctor`).

## 11. Standard Library (`library/core/` & `library/graphvex/`)

| Package | Key Classes |
| :--- | :--- |
| `vex.primitive` | `Array`, `Paged`, `Virtual`, `Atomic`, `Maybe`, `Probable`, `Future`, `Sync`, `Reactive`, `Lazy`, `Mail`, `Secure`, `Transient`, `Coexist`, `Vec2..4`, `Mat2..4`, `Rect`, `Annotation`, `AnnotationCategory` |
| `vex.lang` | `Discrete`, `Math`, `FastMath`, `StrictMath`, `Stats`, `String`, `UTF8`, `Number`, `Range`, `Struct`, `Console`, `System`, `Object`, `Type`, `Clock`, `DateTime`, `Calendar`, `Timer`, `Nanotime`, `Point`, `Rectangle`, `CoordFrame`, `Compiler`, `ObjC` |
| `vex.structures` | `ArrayList`, `List`, `HashMap`, `IndexMap`, `LinkedHashMap`, `StringMap`, `Map`, `HashSet`, `Set`, `MinHeap`, `SparseSet`, `CircleArray`, `SphereArray`, `Bvh`, `KdTree`, `Octree`, `Spatial`, `SegmentIndex`, `Dijkstra`, `Sort`, `Find`, `Calc`, `Random`, `Spotlight`, `TreeSit` |
| `vex.re` | `ByteBuffer`, `StringBuilder`, `Ring`, `Queue`, `Deque`, `Stack`, `LinkedList`, `ChunkedList`, `BitPool`, `Hash`, `SpinLock`, `SymbolTable` |
| `vex.io` | `File`, `Directory`, `FileWatcher`, `Json`, `Regex`, `Manifest`, `Span`, `CharClass`, `VexHome` |
| `vex.net` | `Http`, `WebSocket`, `Tls`, `Url`, `FrameInbox` |
| `vex.graphics` | `Window`, `GraphicsDevice`, `GraphicsBuffer`, `GraphicsCompute`, `GraphicsImage`, `GraphicsSurface`, `GraphicsRenderer`, `VertexCompute`, `FragmentFunction`, `FragmentCompute`, `ImageIO` (64 KiB multi-IDAT PNG), `Color`, `PixelFormat`, `GraphicsBackend` |
| `vex.concurrent` | `Thread`, `Compute`, `Loop`, `TimeScheduler` |
| `vex.error` | `Error`, `IoError`, `NetError`, `GpuError`, `ParseError`, `SecurityError`, `StateError` |
| `vex.reflection` | `Class`, `Field`, `Function` |
| `vex.terminal` | `Terminal`, `Key`, `KeyMap`, `Mouse`, `Touch`, `Gamepad`, `Gesture`, `Focus` |
| `vex.sys` | `MacOS`, `Linux`, `Windows`, `RawAbi`, `SockAddr`, `Kevent`, `EpollEvent`, `Timespec` |

## 12. Cross-Language Comparison

> Note: This section compares **vexlang** against 9 reference languages in fixed order (`vexlang | c23/c99 | c++ | rust | zig | go | c# | java | odin | jai`). Additional language comparisons (such as Swift, Carbon, or scripting languages) may be added in the future.
>
> Support labels used in the matrix: **Yes** = supported and verified in `vexc` (VM + native ARM64), **Partial** = supported in syntax/VM or limited to specific cases/targets, **No** = intentionally omitted or not yet implemented.

### Feature & Support Matrix

| Feature | vexlang | c23/c99 | c++ | rust | zig | go | c# | java | odin | jai |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Core keywords (grammar vs. full surface)** | 17 core (+ 3 directives, 30+ `#` annotations, built-in type names) | 37 (C99) / 59 (C23) | 92 (C++20/23) | 38 strict + 15 reserved (53) | ~48 reserved + `@builtin` functions | 25 reserved | 79 reserved + ~38 contextual | 51 reserved + 17 contextual (68) | ~42 reserved + `#`/`@` directives | ~35 reserved + `#` directives |
| **Annotations / Attributes** | **Yes** -- `#hotcode`, `#discrete`, `#notnull`, `#scalar`, `#extern`, `#platform_*`, user `Annotation` | **Yes (C23)** -- `[[nodiscard]]`, `[[fallthrough]]`, `[[deprecated]]` (none in C99) | **Yes** -- `[[nodiscard]]`, `[[likely]]`, `[[no_unique_address]]` | **Yes** -- `#[inline]`, `#[repr(C)]`, `#[derive(...)]`, proc macros | **Partial** -- inline modifiers (`inline`, `export`, `packed`, `callconv`, `@...`) | **Partial** -- struct tags (`\`json:"..."\``) + `//go:*` compiler directives | **Yes** -- `[Serializable]`, `[DllImport]`, custom reflection attributes | **Yes** -- `@Override`, `@Deprecated`, runtime & compile-time `@interface` | **Yes** -- `@(private)`, `@(require_results)`, `#packed`, `#bounds_check` | **Yes** -- `#no_abc`, `#must`, `#foreign`, `@Note` compile-time notes |
| **Generics / Templates** | **Yes** -- `class Box<T>` + `#scalar` constraints | **No** (`_Generic` dispatch / macros only) | **Yes** -- templates + C++20 `concept` / `requires` | **Yes** -- monomorphized generics + trait bounds | **Yes** -- `comptime T: type` functions returning types | **Yes** -- type parameters `[T any]` + constraints | **Yes** -- reified runtime generics (`where T : ...`) | **Yes** -- type-erased generics (`<T extends ...>`) | **Yes** -- parametric `$T` (`where`) | **Yes** -- parametric `$T` + `#modify` |
| **Memory model** | **Yes** -- 16 KiB slabs + Doctor auto-deconstruct + `deconstruct(slot ? repl)` / `deconstruct(slot?)` + 8-slot `paged<T>` pool | Manual (`malloc`/`free`) + stack | Stack value types + RAII (`unique_ptr`) + `std::pmr` + manual | Ownership + borrow checker (zero GC) | Manual + explicit `Allocator` param + `defer` / `errdefer` | Tracing GC + escape-analyzed stack values | Tracing GC + stack `struct` / `Span<T>` | Tracing GC (JVM) | Manual + implicit `context.allocator` + `defer` | Manual + implicit `context.allocator` + temp + `defer` |
| **Custom per-call-site allocators** | **No** (intentionally hidden behind 16 KiB runtime slabs) | **Yes** (manual allocator structs) | **Yes** (`std::pmr`, custom allocators) | **Partial** (`GlobalAlloc`; `Allocator` API unstable) | **Yes** (explicit `std.mem.Allocator` everywhere) | **No** (GC; `sync.Pool` opt-in) | **No** (GC; `ArrayPool<T>` opt-in) | **No** (GC; off-heap `Arena` via FFM) | **Yes** (first-class `context.allocator`) | **Yes** (first-class `context.allocator`) |
| **Primitives** | **Yes** -- `u8..u128`, `i8..i128`, `b16/f16/f32/f64`, `fix64/128`, `bit1..64`, `vec/mat/rect`, flat `param` packs (no `fix32`) | **Yes** -- `intN_t`, `uintN_t`, `float`/`double`, `_BitInt(N)` (C23) | **Yes** -- same as C + `std::byte` | **Yes** -- `u8..u128`, `i8..i128`, `f32`/`f64`, `usize`/`isize` | **Yes** -- arbitrary-bit `iN`/`uN` (`u1..u65535`), `f16..f128`, `@Vector` | **Yes** -- `int8..64`, `uint8..64`, `float32/64`, `complex64/128`, `rune` | **Yes** -- `byte..ulong`, `sbyte..long`, `Half/float/double/decimal` | **Partial** -- signed only (`byte..long`, `float`/`double`, `boolean`) | **Yes** -- `u8..u128`, `i8..i128`, `f16..f64`, `quaternion`, `[N]T` SIMD | **Yes** -- `u8..u64`, `s8..s64`, `float32`/`float64` |
| **Slices / Views** | **Yes** -- first-class `T[]` + `a[start, end]` | **No** (pointer + length pair) | **Yes (C++20)** -- `std::span<T>` | **Yes** -- first-class `&[T]` / `&mut [T]` | **Yes** -- first-class `[]T` / `[]const T` + `a[lo..hi]` | **Yes** -- first-class `[]T` + `a[lo:hi]` | **Yes** -- `Span<T>` / `ReadOnlySpan<T>` | **No** (`ByteBuffer` / `List.subList`) | **Yes** -- first-class `[]T` + `a[lo:hi]` | **Yes** -- first-class `[]T` array view |
| **Disk-backed paged buffer** | **Yes** -- first-class `paged<T>` (auto-16 KiB `Paged.append`, `evict`, 8-slot pool) | **No** (manual OS `mmap`/`ftruncate`/`madvise`) | **No** (manual OS or library) | **No** (external crate e.g. `memmap2`) | **No** (manual OS `std.posix.mmap`) | **No** (external `x/exp/mmap` or `syscall.Mmap`) | **Library** (`MemoryMappedFile`) | **Library** (`MappedByteBuffer`) | **No** (manual OS `mmap`) | **No** (manual OS `mmap`) |
| **Null safety** | **Yes** -- compile-time `[NULL]` + `#notnull` + `maybe<T>` + `if (obj)` narrowing | **No** (nullable pointers; `nullptr` in C23) | **Partial** (`std::optional<T>` opt-in; raw pointers nullable) | **Yes** -- `Option<T>` enforced (no null references) | **Yes** -- `?T` optional types enforced (non-null pointers by default) | **No** (nullable pointers, slices, maps, interfaces -> runtime nil panic) | **Partial** -- nullable reference types (`T?`, opt-in warnings) | **No** (`Optional<T>` convention; runtime NPE) | **Partial** -- `Maybe(T)` union (pointers nullable) | **No** (raw pointers nullable) |
| **Bounds checks** | **Yes** -- always-on (hoisted by Doctor `#bounded`) | **No** | **Partial** (`[]` unchecked; `.at()` checked) | **Yes** -- always-on (LLVM elides proven loops) | **Partial** -- on in Debug/ReleaseSafe; off in ReleaseFast | **Yes** -- always-on (compiler BCE elides proven loops) | **Yes** -- always-on (JIT elides proven loops) | **Yes** -- always-on (JIT elides proven loops) | **Yes** -- on by default (`#no_bounds_check` opt-out) | **Yes** -- on by default (`#no_abc` opt-out) |
| **Error handling** | **Yes** -- fail-fast traps (bugs) + stack `coexist<T, *Error>` + exhaustive `switch` + custom hoisting | Return codes / `errno` | Exceptions + `std::expected` (C++23) | `Result<T, E>` + `?` operator + `panic!` | Error unions `E!T` + `try` / `catch` + `errdefer` | Multiple return values `(T, error)` + `if err != nil` + `defer` | Exceptions (`try`/`catch`) | Checked & unchecked exceptions | Multiple return values + `or_return` / `or_else` | Multiple return values + `defer` |
| **Function pointers** | **Yes** -- `T(Args...) f`, `fn(Args...)`, `Class::method` | **Yes** -- `T (*f)(Args...)` | **Yes** -- `T (*f)(Args...)` | **Yes** -- `fn(Args) -> T` | **Yes** -- `*const fn (Args) T` | **Yes** -- `func(Args) T` | **Yes** -- delegates (`Func<>`/`Action<>`) + `delegate*` | **Partial** -- functional interfaces (`Class::method`) | **Yes** -- `proc(Args) -> T` | **Yes** -- `(Args) -> T` |
| **Capturing closures** | **No** (captureless lambdas only: `(u32 x) { ... }`) | **No** | **Yes** -- `[&]`/`[=](args){}` | **Yes** -- `\|x\| ...` (`Fn`/`FnMut`/`FnOnce`) | **No** (non-capturing functions only) | **Yes** -- `func(x T) { ... }` (GC-allocated captures) | **Yes** -- `x => ...` (heap-allocated captures) | **Partial** -- `x -> ...` (effectively-final captures only) | **No** (non-capturing procs only) | **No** (non-capturing procs only) |
| **Polymorphism & interfaces** | **Yes** -- sealed by default; single-chain `abstract class` + `#override`; `#reflect`/`#implements` reflection mixins | **No** (manual vtable structs) | **Yes** -- `virtual` classes + templates | **Yes** -- traits (`impl Trait` static / `dyn Trait` dynamic) | **Partial** -- `comptime` duck typing + manual vtable structs (no classes) | **Yes** -- implicit structural `interface` (no inheritance) | **Yes** -- classes + `interface` + `virtual`/`override` | **Yes** -- classes + `interface` | **Partial** -- parametric poly + tagged `union` (no classes) | **Partial** -- parametric poly + `#as` `using` (no classes) |
| **Enums & tagged unions** | **Yes** -- typed 4-byte FNV-1a `Enum` + `coexist<T>` | **Partial** -- untyped `enum` + manual tagged `union` | **Yes** -- `enum class` + `std::variant` | **Yes** -- first-class algebraic `enum` with payloads | **Yes** -- `enum` + first-class `union(enum)` | **No** (`iota` constants; no native tagged unions) | **Partial** -- `enum` + `record` hierarchies (no native DU yet) | **Partial** -- `enum` + `sealed interface` records | **Yes** -- `enum` + first-class tagged `union` | **Yes** -- `enum` / `enum_flags` + tagged unions |
| **`switch` & pattern matching** | **Partial** -- multi-case `case 1, 2:`, `else:`, zero fallthrough, exhaustive `Enum` (no deep destructuring) | Basic integer `switch` (fallthrough by default) | Basic integer `switch` (fallthrough by default) | **Yes** -- exhaustive `match` with full destructuring & guards | **Yes** -- exhaustive `switch` on values, ranges, tagged unions, no fallthrough | **Partial** -- expression & type `switch`, multi-case, no fallthrough (no exhaustiveness) | **Yes** -- `switch` expressions + property/list patterns | **Yes** -- `switch` expressions + record/type patterns | **Yes** -- `switch` on values & tagged unions, no fallthrough | **Yes** -- `if x ==` / `#complete`, no fallthrough (`#through`) |
| **Loops** | **Yes** -- `while` + 4 `for` forms (`[0, n]`, `[0, n, step]`, foreach, C) | `for`, `while`, `do-while` | `for`, range-`for`, `while`, `do-while` | `loop`, `while`, `for x in iter` | `for` (slices/ranges) + `while` (with optional/error capture & continue expr) | Unified `for` only (C-style, cond, infinite, `range`) | `for`, `foreach`, `while`, `do-while` | `for`, enhanced `for`, `while`, `do-while` | Unified `for` only (range, foreach, cond, C) | `for` (range/array) + `while` |
| **Compile-time execution / Metaprogramming** | **Partial** -- reflection-driven `#reflect`/`#implements` mixins (`Class.of(self)`, `Field.get<T>`) + `Annotation` (no arbitrary comptime code) | Preprocessor macros | **Yes** -- `constexpr` / `consteval` + templates | **Yes** -- `const fn` + declarative & proc macros | **Yes** -- first-class `comptime` execution + `@typeInfo` | **No** (`go generate` external codegen only) | **Partial** -- Roslyn source generators | **Partial** -- annotation processors | **Partial** -- `when` + `#config` (intentionally limited) | **Yes** -- full `#run` arbitrary compile-time execution |
| **CPU compute / SIMD** | **Yes** -- `vec2..4<T>`, `mat2..4<T>`, `#discrete` CPU lanes via `Discrete.run` | **Partial** -- compiler intrinsics / vector extensions | **Partial** -- intrinsics / `std::simd` (C++26) | **Partial** -- `std::arch` intrinsics (`std::simd` nightly) | **Yes** -- built-in `@Vector(N, T)` SIMD + `@shuffle`/`@reduce` | **Partial** -- experimental `simd/archsimd` package (Go 1.26+) | **Yes** -- `System.Numerics.Vector<T>` + HW intrinsics | **Partial** -- Vector API (incubator) | **Yes** -- built-in `[N]T` SIMD, `#simd`, swizzling | **Partial** -- built-in SOA + `#asm` |
| **In-language GPU compute / shaders** | **Yes (MSL/GLSL) / Stage B (AIR)** -- `#discrete` vertex/fragment MRT, `param` uniforms (`[[buffer(0)]]` / `binding = 0`), `virtual<array<T>>`, Stage B direct trimmed `.vexc -> AIR/.metallib` (`vexc metallib`) | **No** -- external (GLSL/HLSL/MSL/OpenCL/CUDA) | **No** -- external (CUDA/SYCL/GLSL/HLSL/MSL) | **No** -- external (`wgpu` + WGSL / `rust-gpu`) | **Partial** -- experimental SPIR-V / PTX backend (`callconv(.spirv_kernel)`) | **No** -- external (CGO / WebGPU / GLSL) | **No** -- external (`ComputeSharp` / HLSL) | **No** -- external (LWJGL / GLSL) | **No** -- external (GLSL/HLSL/MSL/WGSL) | **No** -- external (GLSL/HLSL/MSL) |
| **C FFI** | **Yes** -- class-private `#extern "header.h" {}` | Native C ABI | Native (`extern "C"`) | **Yes** -- `unsafe extern "C"` | **Yes** -- `@cImport` / native C ABI + bundled C compiler (`zig cc`) | **Partial** -- `cgo` (runtime call overhead, breaks pure-Go cross-compile) | **Yes** -- `[DllImport]` / `[LibraryImport]` | **Yes** -- JNI / Foreign Function & Memory API | **Yes** -- `foreign import` (seamless C ABI) | **Yes** -- `#foreign` (seamless C ABI) |
| **Compilation & tooling maturity** | **Early** -- fast zero-clang ARM64 Mach-O + VM + C23 transpiler (`vexlang` CLI); macOS ARM64 primary | **Mature** -- clang/gcc/msvc, all platforms, full debuggers | **Mature** -- clang/gcc/msvc, all platforms, full debuggers | **Mature** -- LLVM/Cranelift, Cargo, rust-analyzer, all platforms | **Growing** -- LLVM + self-hosted backends, `zig build`, cross-compile built in (pre-1.0) | **Mature** -- ultra-fast native compiler, `go` toolchain, all platforms | **Mature** -- .NET JIT + NativeAOT, NuGet, full IDEs | **Mature** -- JVM JIT, Maven/Gradle, full IDEs | **Growing** -- LLVM backend, macOS/Linux/Win, OLS | **Closed beta** -- ultra-fast custom x64 + LLVM backend |

### Side-by-Side Syntax Examples

#### 1. Range Loop (`0` to `n`)

| Language | Code |
| :--- | :--- |
| **vexlang** | `for (u32 i : [0, n]) sum += a[i];` |
| **c23/c99** | `for (uint32_t i = 0; i < n; i++) sum += a[i];` |
| **c++** | `for (uint32_t i = 0; i < n; ++i) sum += a[i];` |
| **rust** | `for i in 0..n { sum += a[i]; }` |
| **zig** | `for (0..n) \|i\| { sum += a[i]; }` |
| **go** | `for i := range n { sum += a[i] }` |
| **c#** | `for (uint i = 0; i < n; i++) sum += a[i];` |
| **java** | `for (int i = 0; i < n; i++) sum += a[i];` |
| **odin** | `for i in 0..<n { sum += a[i] }` |
| **jai** | `for i: 0..n-1 { sum += a[i]; }` |

#### 2. Multi-Case `switch` (No Fallthrough)

| Language | Code |
| :--- | :--- |
| **vexlang** | `switch (k) { case 1, 2: return 10; else: return 0; }` |
| **c23/c99** | `switch (k) { case 1: case 2: return 10; default: return 0; }` |
| **c++** | `switch (k) { case 1: case 2: return 10; default: return 0; }` |
| **rust** | `match k { 1 \| 2 => 10, _ => 0 }` |
| **zig** | `switch (k) { 1, 2 => 10, else => 0 }` |
| **go** | `switch k { case 1, 2: return 10; default: return 0 }` |
| **c#** | `k switch { 1 or 2 => 10, _ => 0 }` |
| **java** | `switch (k) { case 1, 2 -> 10; default -> 0; }` |
| **odin** | `switch k { case 1, 2: return 10; case: return 0 }` |
| **jai** | `if k == { case 1; #through; case 2; return 10; case; return 0; }` |

#### 3. Function Pointer / Callback Type

| Language | Code |
| :--- | :--- |
| **vexlang** | `fn(u32, f32) cb = handler;` |
| **c23/c99** | `void (*cb)(uint32_t, float) = handler;` |
| **c++** | `void (*cb)(uint32_t, float) = handler;` *(or `std::function` for capturing lambdas)* |
| **rust** | `let cb: fn(u32, f32) = handler;` |
| **zig** | `const cb: *const fn (u32, f32) void = handler;` |
| **go** | `var cb func(uint32, float32) = handler` |
| **c#** | `Action<uint, float> cb = Handler;` |
| **java** | `BiConsumer<Integer, Float> cb = Foo::handler;` |
| **odin** | `cb: proc(u32, f32) = handler` |
| **jai** | `cb: (u32, float32) = handler;` |

#### 4. Owned Buffer Allocation & Cleanup

| Language | Code |
| :--- | :--- |
| **vexlang** | `array<u8> b = Array(4096);` *(auto-deconstructed at scope exit; `deconstruct(self.buf ? nextBuf)` for owned fields)* |
| **c23/c99** | `uint8_t *b = malloc(4096); free(b);` |
| **c++** | `std::vector<uint8_t> b(4096);` *(RAII on scope exit)* |
| **rust** | `let b = vec![0u8; 4096];` *(Drop on scope exit)* |
| **zig** | `const b = try alloc.alloc(u8, 4096); defer alloc.free(b);` |
| **go** | `b := make([]byte, 4096)` *(GC)* |
| **c#** | `byte[] b = new byte[4096];` *(GC)* |
| **java** | `byte[] b = new byte[4096];` *(GC)* |
| **odin** | `b := make([]u8, 4096); defer delete(b)` |
| **jai** | `b := NewArray(4096, u8); defer array_free(b);` |

#### 5. Annotations / Attributes on a Function

| Language | Code |
| :--- | :--- |
| **vexlang** | `#hotcode fn step(u32 x) { ... }` |
| **c23/c99** | `[[nodiscard]] int step(uint32_t x) { ... }` *(C23)* |
| **c++** | `[[nodiscard]] int step(uint32_t x) { ... }` |
| **rust** | `#[inline] fn step(x: u32) { ... }` |
| **zig** | `export inline fn step(x: u32) void { ... }` |
| **go** | `//go:noinline` above `func step(x uint32) { ... }` |
| **c#** | `[MethodImpl(MethodImplOptions.AggressiveInlining)] void Step(uint x) { ... }` |
| **java** | `@Override void step(int x) { ... }` |
| **odin** | `@(require_results) step :: proc(x: u32) -> int { ... }` |
| **jai** | `step :: (x: u32) -> s32 #must { ... }` |
