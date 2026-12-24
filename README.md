# vex lang (`vex-programming-language/vexlang`)

**vex lang** (`.vex`) v0.1.5 -- by **vexgraph** -- is a zero-GC, statically typed systems language with **17 reserved keywords**, annotation-driven compiler proofs, and a 1-to-1 C23 transpiler plus native ARM64 Mach-O backend (`vexc`), pure C23 language server (`vex-lsp`), and `.vexc` VM/JIT runtime.

See [`PHILOSOPHY.md`](PHILOSOPHY.md) for the design rationale, [`FEAT_COMPARE.md`](FEAT_COMPARE.md) for code-verified comparisons against 13 languages, [`SECURITY.md`](SECURITY.md) for the safety boundary and threat model, [`KNOWN_GAPS.md`](KNOWN_GAPS.md) for current pre-alpha limits, and [`CHANGELOG.md`](CHANGELOG.md) for release history (`v0.1.0` to `v0.1.5`).

---

## Hello World

```vex
#import vex.lang.Console

class Hello {
    i32 main() {
        Console.print("hello", " ", "world");
        return 0;
    }
}
```

Every `.vex` file defines one top-level `class` whose name matches the filename (`Hello.vex` -> `class Hello`). Everything is **public by default** (there is no `public` keyword; use `internal` or `private` when restricting visibility), and `Console.print(...)` is variadic with zero format-string boilerplate.

---

## What Vex Looks Like

### File Identity, Value Types, & Generic Primitives

Vex is not heavy OOP -- a `class` is simply each file's identity and module boundary. Math and geometry primitives (`vec2<T>`..`vec4<T>`, `mat2<T>`..`mat4<T>`, `rect<T>`) are standalone `#primitive class` value types constrained to numeric `#scalar T` -- no shorthand alias soup (`vec2f`, `mat4f`, `rectu` do not exist).

```vex
#import vex.lang.Console

class ViewportDemo {
    struct {
        rect<u32> bounds;
        vec2<f32> velocity;
    }

    construct(u32 w, u32 h) {
        self.bounds = Rect(0, 0, w, h);
        self.velocity = Vec2(3.0, 4.0);
    }

    #hotcode
    bool isInside(self, u32 px, u32 py) {
        return self.bounds.contains(Vec2(px, py));
    }

    i32 main() {
        ViewportDemo vp = ViewportDemo(1280, 720);
        vec2<f32> dir = vp.velocity.normalize();
        Console.print("inside=", vp.isInside(640, 360), " dir.x=", dir.x);
        return 0;
    }
}
```

- Lowercase `#primitive` aliases (`vec2<T>`, `mat2<T>`, `rect<T>`, `array<T>`, `mail<T>`) are type-position only (`[PRIM-CTOR]`). Construct via PascalCase `ClassName(...)` with target-type inference (`vec2<u32> x = Vec2(23, 23);`, `array<u32> arr = Array(233);`), and initialize single-value boxed primitives directly by value (`mail<u32> stuff = 32;`).
- `vecN<T>` lowers directly to Clang `ext_vector_type(N)` in C23 and native GPU vectors on `#discrete` kernels.
- Mixed-dimension or mixed-scalar math (`vec2<u64> * vec3<f32>`, `vec2<u64> * vec2<f32>`) is a compile-time error (`[OP-MATH]`).
- `rect<T>` rejects raw `+ - * /` (`[OP-RECT]`) and uses explicit `#discrete`/`#hotcode` methods (`translate`, `scale`, `inset`, `expand`, `intersect`, `unite`, `contains`) with unsigned-safe zero-clamping.

### `param` Tagged Unions, Flat Uniform Packs, Exhaustive `switch`, & `for`-in Ranges

`enum` stays strictly for bare tags; `param` supports two distinct forms: zero-heap tagged unions with payloads (`param Shape { circle(f64 radius), square(f64 side) };`, 16-byte register-pair ABI) for exhaustive `switch` with zero fallthrough, and flat zero-tag uniform packs (`param FireParams { (u32, u32, f32) uniforms; }`) for naturally-aligned CPU/GPU shader buffers:

```vex
#import vex.lang.Console

class ShapeDemo {
    param Shape {
        circle(f64 radius),
        square(f64 side)
    };

    #hotcode
    f64 area(Shape s) {
        switch (s) {
            case Shape.circle: {
                return 3.141592653589793 * s.radius * s.radius;
            }
            case Shape.square: {
                return s.side * s.side;
            }
        }
    }

    i32 main() {
        u32 total = 0;
        for (u32 i : [0, 5]) {
            total = total + i;
        }
        Console.print("sum=", total, " circle=", area(Shape.circle(2.0)));
        return 0;
    }
}
```

---

## Core Language Traits

- **17 reserved keywords:** `class`, `abstract`, `struct`, `internal`, `private`, `construct`, `fn`, `self`, `return`, `if`, `else`, `while`, `for`, `switch`, `case`, `break`, `continue` (plus literals `true`, `false`, `null`).
- **Annotation-heavy contracts:** Performance, safety, and dispatch rules live right above declarations (`#hotcode`, `#coldcode`, `#discrete`, `#nullable`, `#notnull`, `#closeable`, `#primitive`, `#scalar`, `#handle`, `#bounded`, `#overload`, `#override`, `#extern`, `#intrinsic`).
- **Statically typed & public by default:** Explicit types and explicit narrowing casts (`u32` is the default integer for non-negative counts and indices); no `public` keyword and no header files. User `.vex` code may use `//` line comments; `vexlang lint` enforces `/** ... */` Javadoc-only style across `library/` core files.
- **Zero-GC memory with Doctor proofs:** Runtime-managed arenas and 16-byte generation-checked handles, paired with static Doctor checks for scope-exit cleanup, use-after-free (`[UAF]`), double-free (`[DF]`), `#nullable` alias leaks (`[LEAK-OVERWRITE]`), `#closeable` leaks (`[UNCLOSED]`), and `#hotcode`/`#coldcode` isolation.
- **Multiple backends from one frontend:** 1-to-1 C23 output (`pure -O2`), zero-Clang native ARM64 Mach-O (`--native` + NEON auto-vectorizer), `.vexc` bytecode VM/JIT, and Metal/GLSL `#discrete` GPU kernels.

Read [`PHILOSOPHY.md`](PHILOSOPHY.md) for the full design philosophy ("boring where it counts, lively where you write; less verbose where ceremony is noise, still verbose where clarity matters").

---

## Repository Map & Layout

| Repository | Role | Source Language |
| :--- | :--- | :--- |
| **[`vex-programming-language/vexlang`](https://github.com/vex-programming-language/vexlang)** (this repo) | Compiler (`vexc`), C23 runtime, specs, corpus, editor bundle & LSP | C23, `.vex` fixtures, Python |
| **[`vex-programming-language/core`](https://github.com/vex-programming-language/core)** | Native `.vex` v0.1.5 stdlib (`vex.primitive`, `vex.lang`, `vex.sys`, `vex.net`, `vex.error`, `vex.re`, `vex.structures`, `vex.graphics`, `vex.concurrent`, `vex.io`) | Pure `.vex` |
| **[`vex-lib/vexspoke`](https://github.com/vex-lib/vexspoke)** | Preserved legacy C23 library snapshot (no `.vex` sources) | C23 |

- `compiler/c23/`: Bootstrap `vexc` compiler in C23 (`base/`, `instance/`, `diag/`, `ast/`, `lex/`, `parse/`, `overseer/`, `mir/`, `doctor/`, `check/`, `substrate/`, `emit/`, `front/`, `cli/`, `main.c`).
- `compiler/vex/`: In-progress self-hosted Vex compiler mirror.
- `lsp/`: Pure C23 `vex-lsp` JSON-RPC 2.0 server linked directly against `libvex_front.a`.
- `runtime/`: Arena runtime (`vex_runtime.{h,c}`), relational cold registry (`vex_relational.{h,c}`), `.vexc` VM (`vex_vm.{h,c}`), ARM64 JIT (`vex_jit_arm64.{h,c}`), and native ARM64 Mach-O emitter (`vex_macho_arm64.{h,c}`).
- `spec/`: Language specifications (`SPEC.md`, `LEXICAL_RULES.md`, `SEMANTIC_RULES.md`, `FILE_AND_PACKAGE_RULES.md`, `ARCHITECTURE_AND_AUDIT.md`).
- `corpus/` & `test/`: Positive/negative compiler corpus fixtures, `test_vex_lsp.py`, and `test_native_obj.py`.
- `editors/vex/`: TextMate grammar and LSP4IJ editor bundle.

---

## Build, Run, & Test

Build `vexc`, `vex-lsp`, and the runtime tools:

```zsh
cmake -S . -B build && cmake --build build -j 4
```

Compile and run a `.vex` file via C23 (`pure -O2`) or natively on macOS ARM64 without `clang` or `cc`:

```zsh
./build/vexc build path/to/App.vex -o build/app
./build/vexc build --native path/to/App.vex -o build/app
./build/vexc run --native path/to/App.vex
./build/vexc obj path/to/App.vexc -o build/App.o
```

Inspect static stack/heap substrate bounds or run the LSP and native ARM64 test suites:

```zsh
./build/vexc footprint -L .. path/to/App.vex
python3 test/test_vex_lsp.py
python3 test/test_native_obj.py
```

---

## Scope and Limitations

- **Still in early development:** `vex lang` started in December 2026 (`v0.1.0` on 2026-12-06) -- it is not even a month old yet, and the roadmap is still long.
- **Versioning rule:** The language syntax stays at `v0` until `vexc` self-hosts (`v1`), and the syntax itself will never go to `v2` -- only the compiler, backends, and `vex.*` libraries evolve.
- **Platform maturity:** macOS ARM64 is the primary verified target for C23 `-O2`, `--native` zero-Clang Mach-O builds, and Metal `#discrete` GPU kernels. Linux and Windows support is in progress and not yet at full test parity.
- **Self-hosting & stdlib churn:** The self-hosted compiler in `compiler/vex/` is still under construction, and `vex.*` library APIs and diagnostics will continue tightening across `v0.1.x` releases.
