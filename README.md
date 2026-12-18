# vex-programming-language/vexlang

The **vexlang** (`.vex`) v0.1.3 compiler (`vexc`), C23 runtime, pure C23 LSP server (`vex-lsp`), language specifications, compiler corpus, `core.re` verification suite, and editor TextMate/LSP4IJ bundle.

## Repository Map

| Repository | Role | Source Language |
| :--- | :--- | :--- |
| **[`vex-programming-language/vex`](https://github.com/vex-programming-language/vex)** (this repo) | Compiler (`vexc`), C23 runtime, specs, corpus, editor bundle & LSP | C23, `.vex` fixtures, Python |
| **[`vex-programming-language/core`](https://github.com/vex-programming-language/core)** | Native `.vex` v0.1.3 stdlib (`core.annotation`, `core.lang`, `core.math`, `core.re`, `core.reactive`, `core.graphics`) & platform modules + thin shims | `.vex` + C23/ObjC shims |
| **[`vex-lib/vexspoke`](https://github.com/vex-lib/vexspoke)** | Preserved legacy C23 library snapshot (no `.vex` sources) | C23 |

## What's New in v0.1.3

- **`instance/` single-source word tables:** All language keywords, annotations, operators, primitives, and built-in methods live in `compiler/c23/instance/` (`grammar.h`, `annotation.h`, `operator.h`, `primitive.h`, `method.h`, `instance.c`) with zero stale removed-keyword tables.
- **`substrate/` static footprint analyzer:** Computes 64-bit ABI struct layouts (`size`, `align`, `padding`, `#packed`, `#scalar`), per-function local frame and call-graph `min..max` stack and heap/arena bounds (with recursion cycle detection), and whole-application lowest/largest substrate footprint via `vexc footprint <file.vex>` or `--substrate` on `check`/`emit`/`build`/`run`.
- **`bytes == u64` equivalence:** `bytes` and `u64` interoperate transparently without casts.
- **Two color primitives (`rgba8` and `color`):** `rgba8` is a 4-byte packed `u32` (`0xRRGGBBAA`, `.r/.g/.b/.a` as `u8`, usable in `rgba8[]` / `array<rgba8>`); `color` is a 16-byte `VexColor` (`f32 r, g, b, a`) with hex literals and explicit `(rgba8)` / `(color)` casts.
- **`#closeable` compile-time enforcement:** Classes annotated with `#closeable` must implement `#override bool close(self)` (`[CLOSEABLE]`), and CFG dataflow in `doctor/` rejects unclosed locals (`[UNCLOSED]`), double close (`[DOUBLE-CLOSE]`), and use-after-close (`[CLOSEABLE]`), while permitting escape via `return` or `self.field = obj`.
- **Chained declaration initializers:** Supported for both module-level declarations (`#final color white = WHITE = 0xFFFFFFFF;`) and locals (`i32 x = y = z = 42;`).
- **Modular C23 compiler layout:** Split `compiler/c23/` into `base/`, `instance/`, `diag/`, `ast/`, `lex/`, `parse/`, `overseer/`, `mir/`, `doctor/`, `check/`, `substrate/`, `emit/`, `cli/`, and a 12-line plugboard `main.c`, with zero `->`, zero `//`, zero `static inline` in compiler headers, and zero top-level `typedef struct`/`typedef enum` in compiler `.c` files.

- **Pure C23 Language Server (`vex-lsp`):** Built in `lsp/` (`lsp_json.{h,c}`, `lsp_server.{h,c}`, `vex_lsp_main.c`) directly on `libvex_front.a` (`vex_front_analyze_source`) with zero external JSON or Python dependencies. Provides live diagnostics from `lex`, `parse`, `overseer`, `doctor`, and `check`, document symbols, hover with Javadoc, go-to-definition, signature help, and dot-member completion.
- **Native ARM64 Object Emitter, NEON Auto-Vectorizer & Zero-Clang Build (`vexc obj`, `vexc build --native`, `vexc run --native`):** Emits relocatable ARM64 `MH_OBJECT` (`.o`) files with `LC_SEGMENT_64`, `LC_BUILD_VERSION`, `LC_SYMTAB`, and `ARM64_RELOC_*` relocations, supporting 16-byte object and slice register-pair ABI across params, returns, and nested struct fields, cross-class field access and signed narrow loads, `#extern` C library calls, `f64`/`f32`, `fix64`, `BITCAST`, `SLICE_SUB`, `System.exit`, and `Console.eprint`/`Console.eprintln`, linking executables directly via `/usr/bin/ld` without invoking `clang` or `cc`. Includes a built-in **ARM64 NEON 128-bit auto-vectorizer** (`runtime/vex_arm64_enc.{h,c}`, `runtime/vex_macho_arm64.c`) that recognizes counted slice loops over `f64[]`, `fix64[]`, `i64[]`/`u64[]`, and `i32[]`/`u32[]` (slice-slice maps, slice-scalar maps, AXPY `y[i] = y[i] + a[i] * k`, sum reductions, and dot products) and emits guarded 128-bit NEON loops (`ldr q`/`str q`, `fadd.2d`/`fmul.2d`/`fmla.2d`/`faddp.2d`, `add.2d`/`addp.2d`, `mul.4s`/`add.4s`/`addv.4s`) with runtime bounds and slice-overlap alias guards plus automatic fall-through to the scalar loop for tails and fallback.
- **Exact Q32.32 Fixed-Point (`fix64`), `vec2q`/`vec3q`/`vec4q`, `Math.rebase`, and `bit2`:** Completes the power-of-two bit-lane primitive family (`bit1`, `bit2`, `bit4`, `bit8`, `bit16`, `bit32`, `bit64`) with MSB-first lane reads/writes and zero-cost `fix64`/`bit64` bitcasting. Wires `fix64` end-to-end across C emission, bytecode compactor, VM (`vexrun --interp`), ARM64 JIT (`vexrun --jit`), and zero-Clang native ARM64 (`MUL` + `SMULH` + `EXTR #32`, inline 128-by-64 restoring division helper, and 128-bit NEON `fix64[]` vectorization). Adds `vec2q`, `vec3q`, and `vec4q` fixed-point vectors plus `Math.rebase(pos, origin)` for jitter-free floating-point camera-relative conversion (`vec2f`/`vec3f`/`vec4f`), and lowers `fix64`/`vec*q`/`Math.rebase` in `#discrete` GPU kernels to Metal (`mulhi`, `long2`/`long3`/`long4`) and GLSL (`GL_ARB_gpu_shader_int64`, `i64vec2`/`i64vec3`/`i64vec4`).
- **`#coldcode` Enforcement, Strict `(self)` Chaining, `secure<T>`/`transient<T>` Proofs & `Relational` Cold Registry:** Adds `#coldcode` (`Function.isColdcode`, `[HOT-COLD]`, transitive `[HOT-CALLS-COLD]`), strict `(self)` instance method chaining (`[CHAIN-SELF]`) with implicit statement discard (keeping `W-DEAD-008` for `Error`, `coexist`, `secure`, and `#closeable`), Doctor static proofs (`[SECURE-LEAK]`, `[SECURE-TIMING]`, `[SECURE-GPU]`, `[TRANSIENT-ESCAPE]`, `[TRANSIENT-BURNED]`) plus native ARM64 Mach-O lowering for `VEX_OP_SECURE_*` and `VEX_CFN_SCRUB_FRAME`, `#extern` `.rs` (`rustc --crate-type=cdylib`) and `.framework` linking in `cli.c`, and the cold `Relational` builtin (`define`, `get`, `set`, `has`, `fields`) backed by `runtime/vex_relational.{h,c}` (`BE6C` `VexReTable` + 16-byte generational `VexReHandle`).

## Directory Layout

- `compiler/c23/`: `vexc` C23 implementation organized by phase (`base/`, `instance/`, `diag/`, `ast/`, `lex/`, `parse/`, `overseer/`, `mir/`, `doctor/`, `check/`, `substrate/`, `emit/`, `front/`, `cli/`, `main.c`), plus `compiler/compiler.properties` and `compiler/vex.tmLanguage.json`.
- `lsp/`: Pure C23 `vex-lsp` JSON-RPC 2.0 server (`lsp_json.{h,c}`, `lsp_server.{h,c}`, `vex_lsp_main.c`) linked against `libvex_front.a`.
- `runtime/`: `vex_runtime.{h,c}`, `vex_os_shim.{h,c}`, `vex_relational.{h,c}`, `vex_vm.{h,c}`, `vex_jit_arm64.{h,c}`, and `vex_macho_arm64.{h,c}` (direct `MH_EXECUTE` via `vexc macho` and relocatable `MH_OBJECT` via `vexc obj` / `--native`).
- `spec/`: `SPEC.md`, `RULES.md`, `LEXICAL_RULES.md`, `SEMANTIC_RULES.md`, `FILE_AND_PACKAGE_RULES.md`.
- `corpus/`: Positive suites and negative compiler rule tests (`[LEX-*]`, `[DISCARD]`, `[UAF]`, `[DOUBLE-FREE]`, `[UNCLOSED]`, `[DOUBLE-CLOSE]`, `[NULL]`, `[HOT]`, etc.).
- `test/`: `test/re/Main.vex` native `core.re` verification suite, `test/test_vex_lsp.py`, `test/test_native_obj.py`, and diagnostic checklists.
- `editors/`: `editors/vex/` TextMate bundle, `install_clion.sh`, and `install_ij.sh` wiring `build/vex-lsp` (see [`editors/vex/README.md`](editors/vex/README.md)).
- `build/`: Gitignored local CMake build output (`build/vexc`, `build/vex-lsp`).

## Build & Usage

```zsh
cmake -S . -B build && cmake --build build -j 4
```

Build and run a `.vex` program natively on macOS arm64 without `clang` or `cc`, or emit a standalone `.o` object file:

```zsh
./build/vexc build --native path/to/App.main -o build/app
./build/vexc run --native path/to/App.main
./build/vexc obj path/to/App.vexc -o build/App.o
```

Run the C23 LSP and native ARM64 object verification suites:

```zsh
python3 test/test_vex_lsp.py
python3 test/test_native_obj.py
```

When compiling `.vex` programs that import `core.*`, pass `-L <parent_dir_containing_core>` to `./build/vexc`. To inspect static substrate bounds:

```zsh
./build/vexc footprint -L .. path/to/App.vex
```
