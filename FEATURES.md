# vexlang Features & Language Reference

Code-verified feature inventory and cross-language comparison for **vexlang** (`.vex`, v0.1.5), grounded directly in `language/compiler/c23/`, `library/core/primitive/`, `language/runtime/`, and `library/core/`. For the expanded 18-language comparison across Systems, General-Purpose, and Agentic languages, see [FEAT_COMPARE.md](FEAT_COMPARE.md).

## Table of Contents

1. [Quick Feature Index](#1-quick-feature-index)
2. [Lexical Surface, Keywords & Operators](#2-lexical-surface-keywords--operators)
3. [Primitives (Scalar, Fixed-Point, Bitfield, Text & Math)](#3-primitives-scalar-fixed-point-bitfield-text--math)
4. [Memory, Ownership & Semantic Wrapper Primitives](#4-memory-ownership--semantic-wrapper-primitives)
5. [Control Flow, Loops & `arr.range`](#5-control-flow-loops--arrrange)
6. [Functions, Parameters, Chaining, Pointers & Addresses](#6-functions-parameters-chaining-pointers--addresses)
7. [Classes, Encapsulation, Polymorphism, Enums & Generics](#7-classes-encapsulation-polymorphism-enums--generics)
8. [Error Handling & Live Structured Stack Traces](#8-error-handling--live-structured-stack-traces)
9. [Compiler Annotations (`#`-Prefixed Contracts & Check Rules)](#9-compiler-annotations--prefixed-contracts--check-rules)
10. [Concurrency, Thread Doctor & GPU Compute](#10-concurrency-thread-doctor--gpu-compute)
11. [Memory Model, Static Proofs & Backend Optimizations](#11-memory-model-static-proofs--backend-optimizations)
12. [Standard Library (`library/core/` & `library/graphvex/`)](#12-standard-library-librarycore--librarygraphvex)
13. [Cross-Language Quick Matrix](#13-cross-language-quick-matrix)

## 1. Quick Feature Index

| Feature | Status | Vex Syntax / Summary |
| :--- | :--- | :--- |
| Keywords | Locked (17) | `class`, `abstract`, `struct`, `internal`, `private`, `construct`, `fn`, `self`, `return`, `if`, `else`, `while`, `for`, `switch`, `case`, `break`, `continue` |
| Scalar primitives | Implemented | `u8..u128`, `i8..i128`, `bytes`, `b16`, `f16`, `f32`, `f64`, `fix64`, `fix128`, `bit1..bit64`, `bool`, `utf8`, `rgba8`, `color`, `range`, `any`, `fn`, `void` |
| Strings & inline buffers | Implemented | `string` (view + `+=` buffer growth), `utf8[]`, `str256` (32 B inline), `str512` (64 B inline), `varutf8(N)` / `varutf16(N)` compile-time sized inline UTF buffers |
| Compound SIMD/math | Implemented | `vec2<T>`, `vec3<T>`, `vec4<T>`, `mat2<T>`, `mat3<T>`, `mat4<T>`, `rect<T>` (`#scalar T`) |
| Owned buffers, slices & SoA | Implemented | `array<T> a = Array(n);` (owned; `Array()` zero-arg emits `W-MEM-009`), `T[]` (non-owning view), `a[start, end]`, recursive SoA `array<SealedClass>` column slabs |
| Disk-backed paged buffers | Implemented | `paged<T>` (16 KiB base, auto-16 KiB `Paged.append`, `Paged.evict`/`sync`, 8-slot recycle pool, `Paged.clearCache()`) |
| GPU-unified buffers | Implemented | `virtual<T>`, `virtual<array<T>>` (contiguous GPU memory) |
| `param` (tagged unions & flat packs) | Implemented | Two distinct forms: zero-heap tagged unions (`param Shape { circle(f64 radius), square(f64 side) };`, 16-byte register-pair ABI) for exhaustive `switch`, and flat zero-tag naturally-aligned little-endian `u8[]` uniform packs (`param FireParams { (u32, u32, f32) uniforms; }`) lowering to `[[buffer(0)]]` (MSL) / `layout(std140, binding = 0)` (GLSL) / `addrspace(2)` (AIR) on `#discrete` fragment shaders, plus inline `param(...)` signature destructuring |
| Semantic wrappers | Implemented | `atomic<T>`, `maybe<T>`, `probable<T>`, `future<T>`, `sync<T>`, `reactive<T>`, `lazy<T>`, `mail<T>`, `secure<T>`, `transient<T>`, `coexist<T...>`, `try<T>` |
| Error handling & stack traces | Implemented | `try<T>` + postfix `?` (`[TRY-PROP]`, `[TRY-UNCHECKED]`, `if (res)` narrowing), `coexist<T, *Error>` + exhaustive `switch`, live `StackFrame` (`Error.frames()`, `frameCount()`, `getStackTrace()`) skipped in `#hotcode`/`#discrete`, 6 concrete `Error` subclasses, always-on bug traps |
| Pointers & raw addresses | Implemented | Tier-3 `class` values are opaque arena handles (no `*` or `->` anywhere); unary `&expr` and `Object.address(v)` return plain `u64` only (`Object x = &y;` forbidden; standard precedence `(&x)[1]`), alongside `Function.address(f)` and `RawAbi.bufferAddress(buf)` |
| Function pointers, lambdas & chaining | Implemented | `T(Args...) f`, `fn(any... params) f = Console::print;`, captureless lambdas `(u32 x) { return x + 1; }`, variadic `T...` + bounded `T...N`, fluent method chaining (`c.add(5).add(7).get()`) |
| Overloading & overriding | Implemented | Two-way param + return-type overloading (`#overload`, `[W-OVERLOAD]`), sealed-by-default `class`, single-chain `abstract class` + `#override` |
| Encapsulation | Implemented | Public by default; `internal` (package) and `private` (class) on `struct {}` fields, constructors, methods, and classes; compile-time enforced `#getter` (read-only state check) & `#setter` (`self` + >=1 param); `[LIFE-DECON]` blocks `deconstruct(other.field)` |
| Reflection metaprogramming | Implemented | `#reflect` agnostic methods (`self` as boxed `any`, `Class.of(self)`, `Class.fields`, `Field.get<T>`) adopted via `#implements { Owner::method }` |
| Enums & generics | Implemented | Typed 4-byte FNV-1a `Enum` constants with exhaustive `switch`; parameterized classes (`ArrayList<T>`, `HashMap<K, V>`) + `#scalar` constraints |
| `switch` | Implemented | Multi-case `case 1, 2:`, `else:` fallback, zero fallthrough (no `break;` needed), minimal perfect hash for >=6 sparse `enum`/`string` arms |
| `for` & `while` loops | Implemented | Range `[0, n]`, stepped `[0, n, step]`, `arr.range` & `[arr.range, step]` (with Doctor `0 <= i < arr.len` bounds proof), foreach `T x : arr`, C-style `for`, `while (cond)` with `[INFINITE-LOOP]` proof |
| CPU compute, SIMD & Thread Doctor | Implemented | `vec2..4<T>`, `mat2..4<T>`, `#discrete` CPU lanes via `Discrete.run`, 4x unrolled Apple Silicon NEON loops, Thread Doctor (`[THREAD-GLOBAL]`, `[THREAD-VIEW]`, `[THREAD-HANDLE]`) |
| GPU compute & shaders | Implemented (AIR/SPIR-V/PTX/DXIL + MSL/GLSL) | `#discrete` compute/vertex/fragment MRT (up to 8 targets), `param` fragment uniforms, raw `IOSurface` Metal presentation, plus direct zero-toolchain binary emitters: Metal AIR/`.metallib` (`vexc metallib`), Vulkan SPIR-V 1.3 (`vexc spirv`, Khronos `spirv-val` verified), CUDA PTX 7.5 (`vexc ptx`), and DX12 DXBC/DXIL (`vexc dxil`) |
| Static Doctor proofs | Implemented | `[UAF]`, `[DOUBLE-FREE]`, `[LEAK-OVERWRITE]`, `[LIFE-DECON]`, `[ALIAS]` (`ALIAS-001/002/003`), `[NULL]` + `if (obj)` narrowing, `[BOUNDS]`, `[HOT]`, `[FINAL]`, `[ATOMIC]`, `[PAGED-SIZE]`, `[CLOSEABLE]`, `[THREAD-*]`, `PROVED_BOUNDS`/`PROVED_DIV`/`PROVED_LIVE`/`PROVED_SLICE`, auto-deconstruct |
| C FFI | Implemented | Class-private `#extern "header.h" {}` + `RawAbi` (`bufferAddress`, `callPtr`, `readI32`) |
| Backends & execution modes | Implemented | Zero-clang native ARM64 Mach-O (`vexc build` / `vexc run`) + shared zero-clang x86-64 emitters for macOS Mach-O (`--target=macos-x86_64`, Rosetta 2 verified), Linux ELF64 (`vexc elf` / `--target=linux-x86_64`), and Windows PE32+ `.exe` (`vexc pe` / `--target=windows-x86_64`), `.vexc` IR trimmer (`compactor_trim`), Tier-1 computed-goto threaded VM (`vexc vm --interp`), Tier-2 ARM64 JIT (`vexc vm --jit`), `--json` structured diagnostics, C23 transpiler (`vexc emit`), MSL/GLSL 450 & direct AIR/SPIR-V/PTX/DXIL emitters |

## 2. Lexical Surface, Keywords & Operators

- **17 Locked Keywords:** `class`, `abstract`, `struct`, `internal`, `private`, `construct`, `fn`, `self`, `return`, `if`, `else`, `while`, `for`, `switch`, `case`, `break`, `continue` (plus boolean literals `true`, `false`).
- **Structural Package Directives:** `#package a.b.c`, `#import a.b.c.Class` (and `#import a.b.c.Outer::Inner`), `#extern "header.h" { ... }`.
- **Forbidden Legacy Keywords:** `public`, `interface`, `inherits`, `final`, `default`, `null`, `deconstruct`, `extern`, `atomic`, `do`, `sizeof`, `alignof`, `asm`, `nullptr`, `->`, and leading `__`.
- **Visibility:** Public by default. Restrict with `internal` (same `#package`) or `private` (same class/file).
- **Numeric Literals:** Underscore digit separators (`1_000_000`, `0xFF_FF`, `0b1010_0101`, `3.14_159`). Plain integer literals without C suffixes (`u`, `ul`, `ull`, `L` are rejected); floats use `f`/`d` (`1.0f`, `2.5d`).
- **Comments:** `/** ... */` Javadoc strictly above declarations in `library/` core files (enforced by `vexlang lint`); `vexc` accepts `//` line comments in user `.vex` files.
- **Operators:** `+ - * / %`, `**` (power), `^` (XOR), `& | ~ << >>` (binary `&` bitwise AND; unary `&expr` returns `u64` address only), `&& || !`, `== != < <= > >=`, prefix/postfix `++`/`--`, ternary `cond ? a : b`, postfix `?` (`try<T>` error propagation), compound assignments (`+=`, `-=`, `*=`, `/=`, etc.). Zero `*` dereference or `->` pointer operators anywhere.

## 3. Primitives (Scalar, Fixed-Point, Bitfield, Text & Math)

### Scalar, Fixed-Point & Bitfield Primitives

| Group | Types | Width / Notes |
| :--- | :--- | :--- |
| Unsigned integers | `u8`, `u16`, `u32`, `u64`, `u128`, `bytes` | `u32` is the default integer; `bytes` is 64-bit unsigned size/offset |
| Signed integers | `i8`, `i16`, `i32`, `i64`, `i128` | Reserved for negative numbers and OS exit codes |
| Floating point | `b16`, `f16`, `f32`, `f64` | `b16` (bfloat16, 2 B), `f16` (half, 2 B), `f32` (4 B), `f64` (8 B) |
| Fixed point | `fix64`, `fix128` | Deterministic Q32.32 (`fix64`, 8 B) and Q64.64 (`fix128`, 16 B); no `fix32` currently |
| Bitfields | `bit1`, `bit2`, `bit4`, `bit8`, `bit16`, `bit32`, `bit64` | Exact bit-width unsigned masks (`1..64` bits) + endian-agnostic MSB-first target-typed scalar bit-lane views (`u32 lo = packed[1];`, `packed[1] = loU32;`, explicit `(bitN)` override, `[W-BIT-VIEW]` on redundant 1-lane `[0]`) |
| Color | `rgba8`, `color` | `rgba8` (4 B packed `u32`), `color` (16 B `float4`) |
| Text | `utf8`, `utf8[]`, `string`, `str256`, `str512`, `varutf8(N)`, `varutf16(N)` | `utf8` (1 B code unit), `string` (16 B view), `str256` (32 B inline), `str512` (64 B inline), `varutf8(N)`/`varutf16(N)` compile-time sized inline UTF buffers (`varutf16 -> string` rejected in `#hotcode` to avoid cold allocation) |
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
| `array<T>` / `T[]` | Owned heap/slab buffer (`array<u32> a = Array(64);`, zero-arg `Array()` allowed with `W-MEM-009` warning; auto-deconstructed on scope exit) vs. non-owning slice view `T[]` (`a[start, end]`). `array<SealedClass>` lowers recursively to Structure-of-Arrays (SoA) column slabs |
| `paged<T>` | Unlinked-file `mmap(MAP_SHARED)` bulk storage (>= 16 KiB). Starts at 16 KiB inside a 256 MiB `PROT_NONE` reservation, auto-grows in exact 16 KiB increments via `Paged.append(p, slice)`, evicts resident RAM via `Paged.evict(p)` (`msync(MS_SYNC \| MS_INVALIDATE)` + `madvise(MADV_DONTNEED)`), recycles up to 8 warm handles on `deconstruct(p)` (trimmed back to 16 KiB), and drains with `Paged.clearCache()` |
| `virtual<T>` / `virtual<array<T>>` | Contiguous GPU-unified memory shared with `#discrete` compute kernels |
| `transient<T>` | Scoped burn-once temporary buffer with explicit `Transient.wipe(t)` |
| `secure<T>` | Outermost secret storage guaranteed to zero memory on release + `Secure.wipe(s)` |
| `atomic<T>` | Lock-free acquire loads, RMW `++`/`--`/`+=`/`-=`, explicit `(atomic)` store cast |
| `maybe<T>` | Explicit optional/nullable wrapper (`[MAYBE-EMPTY]` / `W-MEM-004` checks) |
| `probable<T>` | Confidence-carrying value wrapper (`[PROB-RANGE]` checked in `[0.0, 1.0]`) |
| `try<T>` | Typed recoverable result (`T` or `Error`) with postfix `?`, plain value/`Error` returns, `[TRY-UNCHECKED]`, and `if (res)` narrowing |
| `coexist<T...>` | Multi-representation tagged value wrapper with exhaustive `switch` |
| `sync<T>` | Synchronized shared state with reentrancy/deadlock checks (`[SYNC-DEADLOCK]`) |
| `future<T>` | Asynchronous task/result handle |
| `mail<T>` | Message-passing channel/mailbox |
| `reactive<T>` | Observable reactive value with subscriber hooks (`W-MEM-006`) |
| `lazy<T>` | On-demand deferred evaluation wrapper |

### Wrapper Nesting Hierarchy (4-Tier Enforcement)

`vexc` enforces a strict outside-to-inside 4-tier nesting matrix (backed by `compiler.properties` `[GENERIC-BOUND]` / `[PAGED-SIZE]` rules) across locals, fields, module vars, params, and return types:

- **Tier 0a -- Sealed Outermost Domains (`secure<T>`, `transient<T>`):** Must sit at the very top and can never be nested inside another wrapper. `secure<T>` may wrap Tier 1/2/`array<T>` (never `virtual`/`paged`); `transient<T>` may wrap non-async Tier 2 (`maybe`, `probable`, `coexist`) and `array<T>`.
- **Tier 0b -- Hardware/Backing Resource Leaves (`virtual<T>`, `paged<T>`):** May only hold POD scalars/string/`array<POD>` (`paged<T>` requires `array<POD>` >= 16 KiB). May be owned by Tier 1/2 (`future<virtual<array<f32>>>`, `sync<paged<array<u8>>>`), never inside `secure`/`transient`/`atomic`.
- **Tier 1 -- Concurrent (`sync<T>`, `mail<T>`, `lazy<T>`, `atomic<T>`, `reactive<T>`):** `atomic<T>` accepts lock-free scalars or `array<T>` (atomic array pointer swap), distinct from `array<atomic<T>>` (array of atomics). Only `sync<lazy<T>>` is permitted within Tier 1; `reactive<T>` is already atomic with callbacks and cannot wrap other concurrent wrappers.
- **Tier 2 -- Object-Based (`future<T>`, `maybe<T>`, `probable<T>`, `try<T>`, `coexist<T...>`):** Directional nesting only (`future<maybe<T>>`, `future<coexist<...>>`, `maybe<probable<T>>`; reverse pairs like `maybe<future<T>>` or `probable<maybe<T>>` are rejected).
- **Free Leaf (`array<T>`):** Does not consume nesting depth and is the only wrapper allowed to self-nest (`array<array<T>>`). Self-nesting (`X<X<T>>`) and `fn`/`void` payloads are forbidden on all other wrappers.

## 5. Control Flow, Loops & `arr.range`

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

### `for` Loops (Range, `arr.range`, Foreach & C-Style)

`arr.range` iterates `0 .. arr.len - 1` directly and `[arr.range, step]` stacks a stride onto the range view. Both carry a built-in Doctor proof (`0 <= i < arr.len`), letting `arr[i]` skip redundant bounds checks and unlock 4x unrolled Apple Silicon NEON vectorization on hot scalar loops.

```vex
/** 1. Range loop [start, end) */
for (u32 i : [0, len]) {
    sum += arr[i];
}

/** 2. Stepped range loop [start, end, step] */
for (u32 i : [0, len, 2]) {
    evenSum += arr[i];
}

/** 3. Array-backed index range (Doctor proves 0 <= i < arr.len) */
for (i32 i : arr.range) {
    sum += arr[i];
}

/** 4. Stepped array-backed index range */
for (i32 i : [arr.range, 2]) {
    evenSum += arr[i];
}

/** 5. Foreach over slice or array */
for (u32 item : arr) {
    sum += item;
}

/** 6. C-style / multi-init loop (step must have a side effect) */
for (u32 i = 0, u32 j = len; i < j; i++) {
    sum += i;
}
```

## 6. Functions, Parameters, Chaining, Pointers & Addresses

### Function Pointers, Lambdas, Variadics & Returns

- **Two-way overloading:** Methods on the same class can overload on both parameter types and expected return type (`#overload`; omitting emits `[W-OVERLOAD]`).
- **Void & explicit discards:** Void functions return `fn`; ignoring a non-void return value requires explicit `(fn) expr;` (`[DISCARD]`).
- **Variadics & bounded variadics:** Trailing `T... args` lowers to a `T[]` slice; `T...N` enforces a compile-time maximum argument count `N` (used by `#discrete` threadgroup dimensions `u32...3`).
- **`param` packs & inline destructuring:** `param Name { (T1, T2) pack; }` defines flat zero-tag naturally-aligned packs whose fields can be bound directly in a signature via `Name.pack(T1 a, T2 b) p` or `param(T1 a, T2 b) p`.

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

### Fluent Method Chaining

Instance methods take `self` explicitly and can be called with either `obj.method(...)` or `Class.method(obj, ...)`. Returning `self` (or any object/slice) supports fluent call chains end-to-end across VM (`--interp`, `--jit`) and native ARM64 (`vexc build`):

```vex
Counter c = Counter(10);
i32 out = c.add(5).add(7).get();
```

vexlang does not have UFCS for arbitrary free functions or a `|>` pipe operator.

### Pointers, Handles & Raw Addresses

- **Everything boxed is already a handle (no `*` or `->`):** Every Tier-3 `class` instance is an opaque arena-allocated handle (a reference/pointer under the hood). Tier-1/2 `#primitive` types (`u32`, `f64`, `vecN<T>`, `matN<T>`, `rect<T>`, `param`, slices `T[]`, `array<T>` handles) pass as value types.
- **No raw pointer types or `*` / `->`:** There is no `*T`, no dereference operator, no `->`, and no pointer arithmetic in user `.vex` code.
- **Numeric `u64` addresses (`&expr` & `Object.address`) for FFI / Java-FFM-style interop:** Unary `&expr` (shorthand for `Object.address(expr)`) returns a plain `u64` (`0` when null) -- never a reference or pointer type, so `Object x = &y;` and `(Object) &y` are rejected at compile time. Standard unary precedence applies (`&arr[1]` takes element 1's address, `&obj.field` takes field's address, and `(&obj)[1]` reads the lower 32-bit lane of `obj`'s `u64` address):
  - `&expr` / `Object.address(val)` -- raw `u64` address of a class handle payload, slice/array buffer, string, boxed `any`, scalar local (pinned stack slot), scalar field (`ptr + offset`), or scalar array element (`ptr + idx * size`).
  - `Function.address(fnRef)` -- raw `u64` function address (`0` for bodyless `#intrinsic`).
  - `RawAbi.bufferAddress(buf)` -- O(1) raw `u64` backing pointer of a `u8[]` slice or `array<u8>`.

## 7. Classes, Encapsulation, Polymorphism, Enums & Generics

- **One top-level `class` per `.vex` file** matching filename case-sensitively (`Foo.vex` -> `class Foo`).
- **Sealed by default:** Concrete `class` cannot be subclassed. Only `abstract class Base` participates in single-chain inheritance (`abstract -> ... -> concrete`). Subclasses inherit parent `struct {}` fields automatically at offset 0.
- **Encapsulation (`private`, `internal`, `#getter`, `#setter`, `[LIFE-DECON]`):**
  - Public by default (no `public` keyword); restrict `struct {}` fields, constructors, methods, and nested/top-level classes with `internal` (same `#package`) or `private` (enclosing class only). Unused `private` fields and methods emit warnings.
  - `#getter` is enforced at compile time (`overseer.c`, `check.c`): must be a non-abstract instance method taking `self` with a non-`fn` return type, cannot combine with `#setter` or `#intrinsic`, and **cannot mutate object state**.
  - `#setter` is enforced at compile time (`overseer.c`): must be a non-abstract instance method taking `self` plus at least one value parameter, and cannot combine with `#getter` or `#intrinsic`.
  - `[LIFE-DECON]` enforces an ownership encapsulation wall: external callers cannot `deconstruct(other.field)` -- only `self.field` may be replaced/deconstructed inside the owning class.

```vex
class Counter {
    struct {
        private i32 val,
        internal i32 tag
    }

    construct(i32 v) {
        self.val = v;
        self.tag = 1;
    }

    #getter
    i32 get(self) {
        return self.val;
    }

    #setter
    Counter add(self, i32 delta) {
        self.val += delta;
        return self;
    }
}
```

- **Overrides & Overloads:** `#override` and `#overload` are optional when signatures are unique; `#override` verifies a matching superclass signature, and omitting `#overload` emits non-fatal `[W-OVERLOAD]`.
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

## 8. Error Handling & Live Structured Stack Traces

vexlang separates **programmer bugs** (always-on fail-fast traps) from **recoverable domain failures** (`try<T>` and `coexist<T, *Error>`) with zero exceptions and zero stack unwinding:

- **`try<T>` + postfix `?`:** Functions returning `try<T>` return either a plain `T` value or an `Error` subclass directly. Callers propagate errors with postfix `?` (`[TRY-PROP]`, running scoped auto-drops automatically) or branch with flow-sensitive `if (res)` / `if (!res)` narrowing (`[TRY-UNCHECKED]` prevents blind unwrapping).
- **`coexist<T, *Error>`:** Multi-domain tagged result checked by exhaustive `switch` when callers match distinct error classes.
- **6 Concrete `Error` Subclasses (`vex.error`):** `IoError`, `NetError`, `ParseError`, `SecurityError`, `GpuError`, and `StateError` extending `abstract class Error`.
- **Live Structured Stack Traces (`StackFrame`):**
  - Non-`#hotcode` and non-`#discrete` methods emit lightweight thread-local trace push/pop frames (up to 64 deep) and update line/column coordinates at call sites.
  - `#hotcode` and `#discrete` methods skip trace instrumentation completely for zero overhead in hot loops.
  - Every `Error` subclass calls `Error.captureTrace(self)` on the cold failure path, populating `array<StackFrame>` via `StackFrame.capture()`.
  - Callers inspect `err.frameCount()`, `err.frames()[i].format()`, `err.getMessage()`, and `err.getStackTrace()` with identical output across `vexc vm --interp`, `vexc vm --jit`, and native ARM64 (`vexc build`).

```vex
try<i32> parsePort(string raw) {
    if (raw.len == 0) {
        return ParseError(ParseError.SYNTAX, "empty port", raw);
    }
    return 8080;
}

try<i32> loadPort(string raw) {
    i32 p = parsePort(raw)?;
    return p;
}
```

## 9. Compiler Annotations (`#`-Prefixed Contracts & Check Rules)

Annotations are opt-in contracts, filters, and metadata segregated into 7 `AnnotationCategory` groups (`Annotation.vex` + `AnnotationCategory.vex`). `#intrinsic`, `#primitive`, `#scalar`, and `#handle` act as filter annotations; `#override` / `#overload` are optional when signatures do not collide.

| Category (`AnnotationCategory`) | Annotations |
| :--- | :--- |
| Documentation (`DOCUMENTATION`) | `#document`, `#intention` |
| Value (`VALUE`) | `#intrinsic`, `#primitive`, `#scalar`, `#handle`, `#final` |
| Function (`FUNCTION`) | `#discrete`, `#getter`, `#setter`, `#hotcode`, `#coldcode`, `#override`, `#overload` |
| Platform (`PLATFORM`) | `#platform_macos`, `#platform_apple_silicon`, `#platform_apple_x86`, `#platform_linux`, `#platform_linux_arm`, `#platform_linux_x86`, `#platform_windows`, `#platform_win_arm`, `#platform_win_x86` |
| Metaprogramming (`METAPROGRAMMING`) | `#reflect`, `#implements` |
| Bounds / Check (`CHECK`) | `#nonzero`, `#bounded`, `#notnull`, `#absolute`, `#closeable` |
| Package (`PACKAGE`) | `#package`, `#import`, `#export`, `#extern` |

### Check & Proof Contracts (`CHECK`)

- `#bounded` -- slice/array parameter contract feeding Doctor bounds-check proofs (`VEX_CIFLAG_PROVED_BOUNDS`, `VEX_CIFLAG_PROVED_SLICE`).
- `#nonzero` -- non-zero divisor/parameter contract feeding Doctor div/mod-by-zero proofs (`VEX_CIFLAG_PROVED_DIV`).
- `#notnull` -- non-null handle contract feeding Doctor liveness/null proofs (`VEX_CIFLAG_PROVED_LIVE`, `[NULL]`).
- `#absolute` -- non-negative (`>= 0`) domain contract on integer values and parameters.
- `#closeable` -- enforces `#override bool close(self)` on resource classes and statically verifies every local handle is closed along all exit paths (`[CLOSEABLE]`).

## 10. Concurrency, Thread Doctor & GPU Compute

- **`#discrete` Kernels & Shaders (`vex.lang.Discrete`, `vex.graphics`):** Implies `#hotcode`, restricts types to GPU-legal scalars/vectors/slices/virtual buffers/`param` packs, and forbids closures, recursion, and host I/O.
  - CPU lanes: `Discrete.run(kernel, count, ...args)` returns a flat `T[]` (value-returning) or mutates passed slices / `virtual<array<T>>` in place (`fn`-returning); tune with `Discrete.cpuLanes()` / `Discrete.setCPULanes(n)`.
  - GPU shaders: `emit_gpu.c` lowers `#discrete` compute, vertex, and multi-target fragment shaders (up to 8 MRT attachments via `VertexCompute`, `FragmentFunction`, `FragmentCompute`, `GraphicsRenderer`) to MSL and GLSL 450. Typed `param` packs (`param FireParams { (u32, u32, f32) uniforms; }`) lower to `struct _VexParams_<Cls>_<Meth>` at `[[buffer(0)]]` (MSL) / `layout(std140, binding = 0)` (GLSL) and auto-upload to fragment buffer slot 0 in `GraphicsRenderer.executeRender`.
  - Direct zero-toolchain GPU binary emitters (trimmed `.vexc` -> binary):
    - **Metal AIR / `.metallib` (`emit_air_metallib.{h,c}`, `vexc metallib`):** Stage B auto-wired lowering of `#discrete` methods into Darwin-wrapped (`0x0B17C0DE`) LLVM/AIR bitcode and Apple-verified `MTLB` `.metallib` containers with FIPS 180-4 SHA-256 hashes; embedded into `FragmentFunction` and loaded via `newLibraryWithData:error:` with zero Xcode/external tools.
    - **Vulkan SPIR-V 1.3 (`emit_spirv.{h,c}`, `vexc spirv`):** Direct zero-`glslang` lowering of `#discrete` compute and fragment shaders (`GLSL.std.450` math, SSBOs + `OpArrayLength`, `_VexParams`, `OpLoopMerge`/`OpSelectionMerge`, `gl_FragCoord`), verified with Khronos `spirv-val --target-env vulkan1.1` and `vulkan1.2`.
    - **CUDA PTX 7.5 (`emit_ptx.{h,c}`, `vexc ptx`):** Direct zero-`nvcc` lowering of `#discrete` compute kernels to typed PTX 7.5 (`.reqntid`, `mad.lo.u32` global ID, `ld.global.*`/`st.global.*`, `sin.approx.f32`/`abs.f32`/`fma.rn.f32`, `@!%p bra`, configurable `--arch=sm_75|sm_86|...`) loadable via `cuModuleLoadData()`; structurally inspected on macOS (pending live NVIDIA GPU run).
    - **DirectX 12 DXBC/DXIL (`emit_dxil.{h,c}`, `vexc dxil`):** Direct zero-`dxc` lowering reusing `VexAirBitWriter` to emit LLVM 3.7 DXIL bitcode (`dx.op.threadId.i32`, `dx.op.createHandle`, `dx.op.rawBufferLoad/Store`, `dx.op.cbufferLoadLegacy`, `dx.op.unary/binary/tertiary.f32`, `!dx.version`/`!dx.shaderModel`/`!dx.entryPoints`) wrapped in a `DXBC` container (`SFI0` + `PSV0` + `DXIL`) with the Agility SDK 1.615+ `BYPASS` hash sentinel (`16 x 0x01`); structurally validated on macOS (pending live Windows DX12 run).
- **Threads, Event Loops & Thread Doctor (`vex.concurrent`):** `Thread`, `Compute`, `Loop`, `TimeScheduler`, plus `atomic<T>`, `sync<T>`, `future<T>`, `mail<T>`. Thread Doctor statically enforces thread-boundary isolation across `Thread`, `Future`, and `Discrete` (including indirect `fn(...)` and `Class::method` targets): `[THREAD-GLOBAL]` (mutable globals), `[THREAD-VIEW]` (raw `T[]` slice views), and `[THREAD-HANDLE]` (raw mutable class handles).

## 11. Memory Model, Static Proofs & Backend Optimizations

- **16 KiB CPU / Contiguous GPU Law:**
  - CPU runtime slabs allocate in exact **16 KiB** pages with 10 size-class freelists (`16..8192` bytes); allocations `> 8 KiB` `mmap` 16 KiB-aligned chunks and `munmap` immediately on free.
  - `paged<T>` starts at **16 KiB**, grows automatically in **16 KiB** increments over a 256 MiB `PROT_NONE` reservation, and parks up to 8 warm handles in a bounded recycle pool on `deconstruct(p)` until `Paged.clearCache()` or app exit.
  - `array<SealedClass>` flattens recursively into Structure-of-Arrays (SoA) column slabs across VM, JIT, and native ARM64 (`vex_soa_alloc` / `vex_soa_find_col` / `vex_soa_copy_from_handle`).
  - GPU memory (`virtual<array<T>>`, `GraphicsBuffer`) is allocated as contiguous buffers.
- **Static Doctor Proofs (`vexc check`):** `[UAF]` (branch-sensitive), `[DOUBLE-FREE]`, `[LEAK-OVERWRITE]`, `[LIFE-DECON]` (forbids standalone `deconstruct(...)` on locals, foreign fields `other.field`, `#final`/static/`atomic`/`sync` handles, or inside `if`/`switch`/loops virally across calls; use atomic replace `deconstruct(slot ? replacement)` or null-safe idempotent `deconstruct(slot?)`), `[ALIAS]` (`ALIAS-001/002/003`), `[NULL]` + `if (obj)` narrowing, `[BOUNDS]`, `[HOT]`, `[FINAL]`, `[ATOMIC]`, `[PAGED-SIZE]`, `[CLOSEABLE]`, `[TRY-UNCHECKED]`, `[TRY-PROP]`, `[THREAD-GLOBAL]`, `[THREAD-VIEW]`, `[THREAD-HANDLE]`, `[DISCARD]`, `[EMPTY]`, `[BLOCK]`, `[RETURN]`, `[RECURSION]`, `[INFINITE-LOOP]`, `[FOR-STEP]`, `[IMPORT-CYCLE]`, `[INHERIT]`, `[ABSTRACT]`, `[CYCLE]`, `[VIS]`, `W-MEM-009` (`Array()` zero-arg), and automatic scope-exit `deconstruct` for proven non-escaping locals.
- **Always-On Runtime Traps:** Bounds checks, div/mod-by-zero, freed-handle deref, and `(Class) any` unboxing (`TYPE_FAULT`) remain active when not statically proved by Doctor (`PROVED_*` flags skip proved checks cleanly, and unproved traps are outlined to cold blocks off hot loops).
- **Native ARM64 & VM Optimization Pipeline:**
  - **Zero-annotation auto-inlining:** No C-style `#inline` keyword needed -- the trimmer/backend auto-inlines small callees weighted by `#hotcode` and call-site loop depth.
  - **Frameless leaf functions:** Leaf methods skip frame setup/teardown and stack spills when registers suffice.
  - **Escape analysis, SROA & stack objects:** Non-escaping short-lived objects scalarize into registers or stack slots, avoiding heap slab allocation.
  - **Loop optimizations & Apple Silicon NEON:** LICM, register coalescing, constant deduplication, magic-multiplier integer `DIV`/`MOD` strength reduction, fused `FMADD`/`FMSUB`/`FNMSUB`/`MADD`/`MSUB` + `FCSEL`, dead SoA/trace stripping, and 4x unrolled Apple Silicon NEON (`LDP`/`STP q`) on `f64`/`f32`/`i32` loops (including `arr.range`).
  - **Execution tiers & CLI:** Zero-clang native ARM64 Mach-O (`vexc build` / `vexc run`), shared zero-clang multi-unit x86-64 codegen (`vex_x86_64_codegen.c` with BFS reachability, callee-saved GPR regalloc, SSE2 `f32`/`f64`, `BIT_WINDOW`, `Object.address`, objects/slices/`coexist`) targeting macOS Mach-O (`--target=macos-x86_64`, Rosetta 2 live-verified), static Linux ELF64 (`vexc elf` / `--target=linux-x86_64`), and Windows PE32+ `.exe` (`vexc pe` / `--target=windows-x86_64`, `kernel32.dll` IAT), shared `.vexc` register-IR trimmer (`compactor_trim.{h,c}`), Tier-1 computed-goto threaded VM (`vexc vm --interp`), Tier-2 ARM64 JIT (`vexc vm --jit`), C23 transpiler (`vexc emit`), direct GPU emitters (`vexc metallib`, `vexc spirv`, `vexc ptx`, `vexc dxil`), and `vexlang` CLI (`lint`, `check`, `run`, `build`, `doctor`).

## 12. Standard Library (`library/core/` & `library/graphvex/`)

| Package | Key Classes |
| :--- | :--- |
| `vex.primitive` | `Array`, `Paged`, `Virtual`, `Atomic`, `Maybe`, `Probable`, `Try`, `Future`, `Sync`, `Reactive`, `Lazy`, `Mail`, `Secure`, `Transient`, `Coexist`, `Vec2..4`, `Mat2..4`, `Rect`, `Annotation`, `AnnotationCategory` |
| `vex.lang` | `Discrete`, `Math`, `FastMath`, `StrictMath`, `Stats`, `String`, `UTF8`, `Number`, `Range`, `Struct`, `Console`, `System`, `Object`, `Type`, `Clock`, `DateTime`, `Calendar`, `Timer`, `Nanotime`, `Point`, `Rectangle`, `CoordFrame`, `Compiler`, `ObjC` |
| `vex.structures` | `ArrayList`, `List`, `HashMap`, `IndexMap`, `LinkedHashMap`, `StringMap`, `Map`, `HashSet`, `Set`, `MinHeap`, `SparseSet`, `CircleArray`, `SphereArray`, `Bvh`, `KdTree`, `Octree`, `Spatial`, `SegmentIndex`, `Dijkstra`, `Sort`, `Find`, `Calc`, `Random`, `Spotlight`, `TreeSit` |
| `vex.re` | `ByteBuffer`, `StringBuilder`, `Ring`, `Queue`, `Deque`, `Stack`, `LinkedList`, `ChunkedList`, `BitPool`, `Hash`, `SpinLock`, `SymbolTable` |
| `vex.io` | `File`, `Directory`, `FileWatcher`, `Json`, `Regex`, `Manifest`, `Span`, `CharClass`, `VexHome` |
| `vex.net` | `Http`, `WebSocket`, `Tls`, `Url`, `FrameInbox` |
| `vex.graphics` | `Window`, `GraphicsDevice`, `GraphicsBuffer`, `GraphicsCompute`, `GraphicsImage`, `GraphicsSurface`, `GraphicsRenderer`, `VertexCompute`, `FragmentFunction`, `FragmentCompute`, `ImageIO` (64 KiB multi-IDAT PNG), `Color`, `PixelFormat`, `GraphicsBackend` |
| `vex.concurrent` | `Thread`, `Compute`, `Loop`, `TimeScheduler` |
| `vex.error` | `StackFrame`, `Error`, `IoError`, `NetError`, `GpuError`, `ParseError`, `SecurityError`, `StateError` |
| `vex.reflection` | `Class`, `Field`, `Function` |
| `vex.terminal` | `Terminal`, `Key`, `KeyMap`, `Mouse`, `Touch`, `Gamepad`, `Gesture`, `Focus` |
| `vex.sys` | `MacOS`, `Linux`, `Windows`, `RawAbi`, `SockAddr`, `Kevent`, `EpollEvent`, `Timespec` |

## 13. Cross-Language Quick Matrix

> Note: This compact table compares **vexlang** against 9 core reference languages (`vexlang | c23/c99 | c++ | rust | zig | go | c# | java | odin | jai`). For the full **19-language comparison** organized into **Systems**, **General-Purpose**, and **Agentic / AI-Era** languages (including Swift, Kotlin 2.x, D, Nim, Mojo 1.0, Python 3.13, TypeScript, Blood, Rattle, and MoonBit) plus deep breakdowns of bounds/checks, pointers/addresses, encapsulation, chaining, and backend optimizations, see [FEAT_COMPARE.md](FEAT_COMPARE.md).
>
> Support labels: **Yes** = supported and verified in `vexc` (VM + native ARM64), **Partial** = supported in specific forms/targets, **No** = intentionally omitted or not yet implemented.

### Feature & Support Matrix

| Feature | vexlang | c23/c99 | c++ | rust | zig | go | c# | java | odin | jai |
| :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- | :--- |
| **Core keywords (grammar vs. full surface)** | 17 core (+ 3 directives, 30+ `#` annotations, built-in type names) | 37 (C99) / 59 (C23) | 92 (C++20/23) | 38 strict + 15 reserved (53) | ~48 reserved + `@builtin` functions | 25 reserved | 79 reserved + ~38 contextual | 51 reserved + 17 contextual (68) | ~42 reserved + `#`/`@` directives | ~35 reserved + `#` directives |
| **Annotations / Attributes** | **Yes** -- `#hotcode`, `#discrete`, `#bounded`, `#nonzero`, `#notnull`, `#absolute`, `#closeable`, `#getter`, `#setter`, `#platform_*`, user `Annotation` | **Yes (C23)** -- `[[nodiscard]]`, `[[fallthrough]]`, `[[deprecated]]` (none in C99) | **Yes** -- `[[nodiscard]]`, `[[likely]]`, `[[no_unique_address]]` | **Yes** -- `#[inline]`, `#[repr(C)]`, `#[derive(...)]`, proc macros | **Partial** -- inline modifiers (`inline`, `export`, `packed`, `callconv`, `@...`) | **Partial** -- struct tags (`\`json:"..."\``) + `//go:*` compiler directives | **Yes** -- `[Serializable]`, `[DllImport]`, custom reflection attributes | **Yes** -- `@Override`, `@Deprecated`, runtime & compile-time `@interface` | **Yes** -- `@(private)`, `@(require_results)`, `#packed`, `#bounds_check` | **Yes** -- `#no_abc`, `#must`, `#foreign`, `@Note` compile-time notes |
| **Generics / Templates** | **Yes** -- `class Box<T>` + `#scalar` constraints | **No** (`_Generic` dispatch / macros only) | **Yes** -- templates + C++20 `concept` / `requires` | **Yes** -- monomorphized generics + trait bounds | **Yes** -- `comptime T: type` functions returning types | **Yes** -- type parameters `[T any]` + constraints | **Yes** -- reified runtime generics (`where T : ...`) | **Yes** -- type-erased generics (`<T extends ...>`) | **Yes** -- parametric `$T` (`where`) | **Yes** -- parametric `$T` + `#modify` |
| **Memory model** | **Yes** -- 16 KiB slabs + Doctor auto-deconstruct + escape/SROA + recursive SoA + 8-slot `paged<T>` pool | Manual (`malloc`/`free`) + stack | Stack value types + RAII (`unique_ptr`) + `std::pmr` + manual | Ownership + borrow checker (zero GC) | Manual + explicit `Allocator` param + `defer` / `errdefer` | Tracing GC + escape-analyzed stack values | Tracing GC + stack `struct` / `Span<T>` | Tracing GC (JVM) | Manual + implicit `context.allocator` + `defer` | Manual + implicit `context.allocator` + temp + `defer` |
| **Custom per-call-site allocators** | **No** (intentionally hidden behind 16 KiB runtime slabs) | **Yes** (manual allocator structs) | **Yes** (`std::pmr`, custom allocators) | **Partial** (`GlobalAlloc`; `Allocator` API unstable) | **Yes** (explicit `std.mem.Allocator` everywhere) | **No** (GC; `sync.Pool` opt-in) | **No** (GC; `ArrayPool<T>` opt-in) | **No** (GC; off-heap `Arena` via FFM) | **Yes** (first-class `context.allocator`) | **Yes** (first-class `context.allocator`) |
| **Primitives** | **Yes** -- `u8..u128`, `i8..i128`, `b16/f16/f32/f64`, `fix64/128`, `bit1..64`, `varutf8/16(N)`, `vec/mat/rect`, flat `param` packs (no `fix32`) | **Yes** -- `intN_t`, `uintN_t`, `float`/`double`, `_BitInt(N)` (C23) | **Yes** -- same as C + `std::byte` | **Yes** -- `u8..u128`, `i8..i128`, `f32`/`f64`, `usize`/`isize` | **Yes** -- arbitrary-bit `iN`/`uN` (`u1..u65535`), `f16..f128`, `@Vector` | **Yes** -- `int8..64`, `uint8..64`, `float32/64`, `complex64/128`, `rune` | **Yes** -- `byte..ulong`, `sbyte..long`, `Half/float/double/decimal` | **Partial** -- signed only (`byte..long`, `float`/`double`, `boolean`) | **Yes** -- `u8..u128`, `i8..i128`, `f16..f64`, `quaternion`, `[N]T` SIMD | **Yes** -- `u8..u64`, `s8..s64`, `float32`/`float64` |
| **Slices / Views** | **Yes** -- first-class `T[]` + `a[start, end]` + `arr.range` | **No** (pointer + length pair) | **Yes (C++20)** -- `std::span<T>` | **Yes** -- first-class `&[T]` / `&mut [T]` | **Yes** -- first-class `[]T` / `[]const T` + `a[lo..hi]` | **Yes** -- first-class `[]T` + `a[lo:hi]` | **Yes** -- `Span<T>` / `ReadOnlySpan<T>` | **No** (`ByteBuffer` / `List.subList`) | **Yes** -- first-class `[]T` + `a[lo:hi]` | **Yes** -- first-class `[]T` array view |
| **Disk-backed paged buffer** | **Yes** -- first-class `paged<T>` (auto-16 KiB `Paged.append`, `evict`, 8-slot pool) | **No** (manual OS `mmap`/`ftruncate`/`madvise`) | **No** (manual OS or library) | **No** (external crate e.g. `memmap2`) | **No** (manual OS `std.posix.mmap`) | **No** (external `x/exp/mmap` or `syscall.Mmap`) | **Library** (`MemoryMappedFile`) | **Library** (`MappedByteBuffer`) | **No** (manual OS `mmap`) | **No** (manual OS `mmap`) |
| **Null safety** | **Yes** -- compile-time `[NULL]` + `#notnull` + `maybe<T>` + `if (obj)` narrowing | **No** (nullable pointers; `nullptr` in C23) | **Partial** (`std::optional<T>` opt-in; raw pointers nullable) | **Yes** -- `Option<T>` enforced (no null references) | **Yes** -- `?T` optional types enforced (non-null pointers by default) | **No** (nullable pointers, slices, maps, interfaces -> runtime nil panic) | **Partial** -- nullable reference types (`T?`, opt-in warnings) | **No** (`Optional<T>` convention; runtime NPE) | **Partial** -- `Maybe(T)` union (pointers nullable) | **No** (raw pointers nullable) |
| **Bounds & static checks** | **Yes** -- always-on traps; Doctor elides proved checks (`#bounded`, `#nonzero`, `#absolute`, `arr.range`) | **No** | **Partial** (`[]` unchecked; `.at()` checked) | **Yes** -- always-on (LLVM elides proven loops) | **Partial** -- on in Debug/ReleaseSafe; off in ReleaseFast | **Yes** -- always-on (compiler BCE elides proven loops) | **Yes** -- always-on (JIT elides proven loops) | **Yes** -- always-on (JIT elides proven loops) | **Yes** -- on by default (`#no_bounds_check` opt-out) | **Yes** -- on by default (`#no_abc` opt-out) |
| **Error handling & stack traces** | **Yes** -- `try<T>` + `?` + `coexist<T, *Error>` + live `StackFrame` (`#hotcode` zero-overhead) + always-on bug traps | Return codes / `errno` | Exceptions + `std::expected` (C++23) | `Result<T, E>` + `?` + `panic!` (`Backtrace` opt-in) | Error unions `E!T` + `try` / `catch` + error return traces | Multiple return values `(T, error)` + `if err != nil` + `defer` | Exceptions (`try`/`catch` + stack traces) | Checked & unchecked exceptions + stack traces | Multiple return values + `or_return` / `or_else` | Multiple return values + `defer` |
| **Pointers & raw addresses** | **Handles + `u64`** -- opaque handles (no `*`/`->`); `&expr` & `Object.address()`, `Function.address()`, `RawAbi.bufferAddress()` -> plain `u64` (`Object x = &y;` forbidden) | Raw `*T`, `&x`, pointer arithmetic | Raw `*T`, refs `&T`, smart pointers | `&T`/`&mut T` refs + `unsafe` `*const T`/`*mut T` | Single `*T`, many `[*]T`, slices `[]T` | Typed `*T` (no arithmetic outside `unsafe.Pointer`) | Managed refs + `ref`/`in`/`out` + `unsafe` `*T` | Managed refs only (Panama `MemorySegment` for off-heap) | `^T` single + `[^]T` multi-pointer | `*T` raw pointers |
| **Encapsulation & chaining** | **Yes** -- `private`/`internal` fields/ctors/methods, enforced `#getter`/`#setter`, `[LIFE-DECON]` field wall, fluent `a.b().c()` | **No** (opaque struct in `.c` only) | **Yes** -- `private`/`protected`/`public` + chaining | **Yes** -- module-private fields (`pub`) + fluent chaining | **Partial** -- file-level `pub` only (no per-field `private`) | **Partial** -- package-level capitalization + chaining | **Yes** -- `private`/`internal`/`protected` + properties + chaining | **Yes** -- `private`/package/`protected` + chaining | **Partial** -- file/package `@(private)` (no per-field private) | **Partial** -- `#scope_file` (no per-field private) |
| **Function pointers** | **Yes** -- `T(Args...) f`, `fn(Args...)`, `Class::method` | **Yes** -- `T (*f)(Args...)` | **Yes** -- `T (*f)(Args...)` | **Yes** -- `fn(Args) -> T` | **Yes** -- `*const fn (Args) T` | **Yes** -- `func(Args) T` | **Yes** -- delegates (`Func<>`/`Action<>`) + `delegate*` | **Partial** -- functional interfaces (`Class::method`) | **Yes** -- `proc(Args) -> T` | **Yes** -- `(Args) -> T` |
| **Capturing closures** | **No** (captureless lambdas only: `(u32 x) { ... }`) | **No** | **Yes** -- `[&]`/`[=](args){}` | **Yes** -- `\|x\| ...` (`Fn`/`FnMut`/`FnOnce`) | **No** (non-capturing functions only) | **Yes** -- `func(x T) { ... }` (GC-allocated captures) | **Yes** -- `x => ...` (heap-allocated captures) | **Partial** -- `x -> ...` (effectively-final captures only) | **No** (non-capturing procs only) | **No** (non-capturing procs only) |
| **Polymorphism & interfaces** | **Yes** -- sealed by default; single-chain `abstract class` + `#override`; `#reflect`/`#implements` reflection mixins | **No** (manual vtable structs) | **Yes** -- `virtual` classes + templates | **Yes** -- traits (`impl Trait` static / `dyn Trait` dynamic) | **Partial** -- `comptime` duck typing + manual vtable structs (no classes) | **Yes** -- implicit structural `interface` (no inheritance) | **Yes** -- classes + `interface` + `virtual`/`override` | **Yes** -- classes + `interface` | **Partial** -- parametric poly + tagged `union` (no classes) | **Partial** -- parametric poly + `#as` `using` (no classes) |
| **Enums & tagged unions** | **Yes** -- typed 4-byte FNV-1a `Enum` + `param` tagged unions + `coexist<T...>` | **Partial** -- untyped `enum` + manual tagged `union` | **Yes** -- `enum class` + `std::variant` | **Yes** -- first-class algebraic `enum` with payloads | **Yes** -- `enum` + first-class `union(enum)` | **No** (`iota` constants; no native tagged unions) | **Partial** -- `enum` + `record` hierarchies | **Partial** -- `enum` + `sealed interface` records | **Yes** -- `enum` + first-class tagged `union` | **Yes** -- `enum` / `enum_flags` + tagged unions |
| **`switch` & pattern matching** | **Partial** -- multi-case `case 1, 2:`, `else:`, zero fallthrough, exhaustive `Enum`/`coexist`/`param` (no deep destructuring) | Basic integer `switch` (fallthrough by default) | Basic integer `switch` (fallthrough by default) | **Yes** -- exhaustive `match` with full destructuring & guards | **Yes** -- exhaustive `switch` on values, ranges, tagged unions, no fallthrough | **Partial** -- expression & type `switch`, multi-case, no fallthrough (no exhaustiveness) | **Yes** -- `switch` expressions + property/list patterns | **Yes** -- `switch` expressions + record/type patterns | **Yes** -- `switch` on values & tagged unions, no fallthrough | **Yes** -- `if x ==` / `#complete`, no fallthrough (`#through`) |
| **Loops** | **Yes** -- `while` + `[0, n]`, `[0, n, step]`, `arr.range`, `[arr.range, step]`, foreach, C-style `for` | `for`, `while`, `do-while` | `for`, range-`for`, `while`, `do-while` | `loop`, `while`, `for x in iter` | `for` (slices/ranges) + `while` (with optional/error capture & continue expr) | Unified `for` only (C-style, cond, infinite, `range`) | `for`, `foreach`, `while`, `do-while` | `for`, enhanced `for`, `while`, `do-while` | Unified `for` only (range, foreach, cond, C) | `for` (range/array) + `while` |
| **Compile-time execution / Metaprogramming** | **Partial** -- reflection-driven `#reflect`/`#implements` mixins + `#intrinsic` (`varutf8(N)`) (no arbitrary comptime code) | Preprocessor macros | **Yes** -- `constexpr` / `consteval` + templates | **Yes** -- `const fn` + declarative & proc macros | **Yes** -- first-class `comptime` execution + `@typeInfo` | **No** (`go generate` external codegen only) | **Partial** -- Roslyn source generators | **Partial** -- annotation processors | **Partial** -- `when` + `#config` (intentionally limited) | **Yes** -- full `#run` arbitrary compile-time execution |
| **CPU compute / SIMD** | **Yes** -- `vec2..4<T>`, `mat2..4<T>`, `#discrete` CPU lanes, 4x unrolled Apple Silicon NEON | **Partial** -- compiler intrinsics / vector extensions | **Partial** -- intrinsics / `std::simd` (C++26) | **Partial** -- `std::arch` intrinsics (`std::simd` nightly) | **Yes** -- built-in `@Vector(N, T)` SIMD + `@shuffle`/`@reduce` | **Partial** -- experimental `simd/archsimd` package (Go 1.26+) | **Yes** -- `System.Numerics.Vector<T>` + HW intrinsics | **Partial** -- Vector API (incubator) | **Yes** -- built-in `[N]T` SIMD, `#simd`, swizzling | **Partial** -- built-in SOA + `#asm` |
| **In-language GPU compute / shaders** | **Yes (AIR/SPIR-V/PTX/DXIL + MSL/GLSL)** -- `#discrete` compute + vertex/fragment MRT, `param` uniforms, `virtual<array<T>>`, direct `.vexc -> AIR/SPIR-V/PTX/DXIL` | **No** -- external (GLSL/HLSL/MSL/OpenCL/CUDA) | **No** -- external (CUDA/SYCL/GLSL/HLSL/MSL) | **No** -- external (`wgpu` + WGSL / `rust-gpu`) | **Partial** -- experimental SPIR-V / PTX backend (`callconv(.spirv_kernel)`) | **No** -- external (CGO / WebGPU / GLSL) | **No** -- external (`ComputeSharp` / HLSL) | **No** -- external (LWJGL / GLSL) | **No** -- external (GLSL/HLSL/MSL/WGSL) | **No** -- external (GLSL/HLSL/MSL) |
| **C FFI** | **Yes** -- class-private `#extern "header.h" {}` + `RawAbi` | Native C ABI | Native (`extern "C"`) | **Yes** -- `unsafe extern "C"` | **Yes** -- `@cImport` / native C ABI + bundled C compiler (`zig cc`) | **Partial** -- `cgo` (runtime call overhead, breaks pure-Go cross-compile) | **Yes** -- `[DllImport]` / `[LibraryImport]` | **Yes** -- JNI / Foreign Function & Memory API | **Yes** -- `foreign import` (direct C ABI) | **Yes** -- `#foreign` (direct C ABI) |
| **Compilation & tooling maturity** | **Early** -- zero-clang ARM64 Mach-O + x86-64 Mach-O/ELF64/PE32+ + threaded VM/JIT + C23 transpiler (`vexlang` CLI); macOS ARM64 & Rosetta x86-64 live-verified | **Mature** -- clang/gcc/msvc, all platforms, full debuggers | **Mature** -- clang/gcc/msvc, all platforms, full debuggers | **Mature** -- LLVM/Cranelift, Cargo, rust-analyzer, all platforms | **Growing** -- LLVM + self-hosted backends, `zig build`, cross-compile built in (pre-1.0) | **Mature** -- ultra-fast native compiler, `go` toolchain, all platforms | **Mature** -- .NET JIT + NativeAOT, NuGet, full IDEs | **Mature** -- JVM JIT, Maven/Gradle, full IDEs | **Growing** -- LLVM backend, macOS/Linux/Win, OLS | **Closed beta** -- ultra-fast custom x64 + LLVM backend |

### Side-by-Side Syntax Examples

#### 1. Array-Indexed Loop (`0` to `a.len - 1`)

| Language | Code |
| :--- | :--- |
| **vexlang** | `for (i32 i : a.range) sum += a[i];` *(or `for (i32 i : [a.range, 2])`)* |
| **c23/c99** | `for (uint32_t i = 0; i < n; i++) sum += a[i];` |
| **c++** | `for (uint32_t i = 0; i < n; ++i) sum += a[i];` |
| **rust** | `for i in 0..a.len() { sum += a[i]; }` |
| **zig** | `for (0..a.len) \|i\| { sum += a[i]; }` |
| **go** | `for i := range len(a) { sum += a[i] }` |
| **c#** | `for (int i = 0; i < a.Length; i++) sum += a[i];` |
| **java** | `for (int i = 0; i < a.length; i++) sum += a[i];` |
| **odin** | `for i in 0..<len(a) { sum += a[i] }` |
| **jai** | `for i: 0..a.count-1 { sum += a[i]; }` |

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
| **vexlang** | `#hotcode fn step(u32 x) { ... }` *(auto-inlined without an `#inline` keyword)* |
| **c23/c99** | `[[nodiscard]] int step(uint32_t x) { ... }` *(C23)* |
| **c++** | `[[nodiscard]] int step(uint32_t x) { ... }` |
| **rust** | `#[inline] fn step(x: u32) { ... }` |
| **zig** | `export inline fn step(x: u32) void { ... }` |
| **go** | `//go:noinline` above `func step(x uint32) { ... }` |
| **c#** | `[MethodImpl(MethodImplOptions.AggressiveInlining)] void Step(uint x) { ... }` |
| **java** | `@Override void step(int x) { ... }` |
| **odin** | `@(require_results) step :: proc(x: u32) -> int { ... }` |
| **jai** | `step :: (x: u32) -> s32 #must { ... }` |
