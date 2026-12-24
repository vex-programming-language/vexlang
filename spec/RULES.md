# vex lang Rule Index (v0 -- Frozen 23-Keyword Surface)

This directory is the canonical rulebook for **vex lang**. Every rule has a stable ID so compiler diagnostics (`vexc`), the CLI driver (`vexlang`), and negative tests (`language/corpus/err/`) map 1-to-1 to the spec.

## Spec Documents

| File | Scope |
| :--- | :--- |
| `SPEC.md` | High-level v0 specification (frozen 23-keyword surface) and `core/` package map |
| `LEXICAL_RULES.md` | Source encoding, identifiers, spellings, 23 reserved words, `u32` default, numeric/string/char literals, forbidden syntax |
| `FILE_AND_PACKAGE_RULES.md` | One-class-per-file, case-sensitive naming, duplicate-file bans, `#package`, `#import`, and `vexlang run FileName.vex` |
| `SEMANTIC_RULES.md` | `#final`, `atomic`, `u32` default, `re` arenas, `utf8[]`, `T[]`, `deconstruct`, `abstract` inheritance, `Enum`, `Annotation`, `switch`, errors |

## Master Rule ID Table

| Rule ID | Summary | Enforcement |
| :--- | :--- | :--- |
| `LEX-001` | Identifiers must match `^[A-Za-z_][A-Za-z0-9_]*$` (ASCII only, case-sensitive) | `vexc` lex |
| `LEX-002` | Leading `__` double-underscore identifiers are reserved and forbidden | `vexc` lex (`[LEX-002]`) |
| `LEX-003` | Reserved keywords (23) cannot be used as variable, field, class, or function names | `vexc` lex/parse |
| `LEX-004` | Reserved primitive, slice (`utf8[]`), and SIMD/matrix type names cannot be shadowed | `vexc` check (`[LEX-004]`) |
| `LEX-005` | Arrow token `->` is forbidden everywhere in vex lang | `vexc` lex (`[LEX-005]`) |
| `LEX-006` | `nullptr` is forbidden; use `null` | `vexc` lex (`[LEX-006]`) |
| `LEX-007` | Removed C-era keywords (`alignof`, `asm`) are forbidden | `vexc` lex (`[LEX-007]`) |
| `LEX-008` | Removed v1.1 keywords (`public`, `interface`, `inherits`, `final`, `annotation`, `do`, `sizeof`, `push_context`) are rejected | `vexc` lex (`[LEX-008]`) |
| `LEX-009` | Number literals: `_` separators only (not `1-000`); no C/Java suffixes (`1000L`, `1000u`, `1000UL`) or integer float suffixes (`1000f`); valid radix digits only | `vexc` lex/parse (`[LEX-009]`) |
| `LEX-010` | String & `utf8` char literals must be terminated (`"hello` is an error), non-empty (`''`), single-char (`'ab'` forbidden), with valid escapes only | `vexc` lex (`[LEX-010]`) |
| `LEX-011` | Smart/curly quotes (U+201C/U+201D/U+2018/U+2019) and stray non-ASCII characters outside strings/comments are forbidden | `vexc` lex (`[LEX-011]`) |
| `NAME-001` | Exactly one top-level `class` (or `abstract class`) per `.vex` file | `vexc` parse |
| `NAME-002` | Top-level `class` name must match filename stem case-sensitively (`Foo.vex` -> `class Foo`) | `vexc` check (`[NAME]`) |
| `NAME-003` | No two `.vex` files in the same directory may collide case-insensitively (`Foo.vex` vs `foo.vex`) | `vexc` check (`[NAME]`) |
| `PKG-001` | `#package` path must match directory path relative to package root | `vexc` check (`[PKG]`) |
| `PKG-002` | `#package` segments must be lowercase `^[a-z][a-z0-9_]*$` | `vexc` check (`[PKG]`) |
| `PKG-003` | No duplicate/wildcard `#import`; cycles rejected (`[IMPORT-CYCLE]`); missing targets rejected (`[IMPORT]`) | `vexc` check (`[PKG]`/`[IMPORT]`) |
| `CLASS-001` | Referenced class or type must exist and be imported/visible (`class not found`) | `vexc` check (`[CLASS]`/`[TYPE]`) |
| `METHOD-001` | Called method must exist on target class/receiver with matching case (`method not found`) | `vexc` check (`[METHOD]`) |
| `FIELD-001` | Accessed field must exist on target struct/receiver with matching case (`field not found`) | `vexc` check (`[FIELD]`) |
| `IDENT-001` | Referenced variable, parameter, or constant must be declared in scope | `vexc` check (`[IDENT]`) |
| `ARG-001` | Call arguments must match parameter count/types; `T...` must be the final parameter; no ambiguous overloads | `vexc` check (`[ARG]`/`[VARARGS]`/`[OVERLOAD]`) |
| `TYPE-001` | Default integer type is `u32` for all non-negative counts, indices, lengths, and loops (`i32` only when negative values or `main()` exit code are required) | Spec + `core/` |
| `VIS-001` | Public by default; `internal` restricts to `#package`; `private` restricts to owning class/file | `vexc` check (`[VIS]`) |
| `FINAL-001` | Effectively-final is inferred; `#final` forbids reassignment or mutation (`++`, `--`, `+=`, etc.) | `vexc` check (`[FINAL]`) |
| `ATOMIC-001` | Writing non-atomic into `atomic` requires `(atomic)` cast; reading `atomic` into non-atomic performs acquire load; `++`/`--`/`+=`/`-=` emit atomic RMW | `vexc` check/emit (`[ATOMIC]`) |
| `INHERIT-001` | Concrete classes are sealed; only `abstract class` can be inherited in a single acyclic downward chain | `vexc` check (`[INHERIT]`/`[ABSTRACT]`/`[CYCLE]`) |
| `LIFE-001` | No use of a binding or alias after `deconstruct(x)` (including loop back-edges and unreturned branches) | `vexc` check (`[UAF]`) |
| `LIFE-002` | No second `deconstruct(x)` on an already-deconstructed binding without reconstruction | `vexc` check (`[DOUBLE-FREE]`) |
| `LIFE-003` | No raw `T *` array pointers or fixed `T[N]` types; use `T[]` (`T[n]`, `{}`) or `utf8[]` (`UTF8`) | `vexc` parse/check (`[TYPE]`) |
| `LIFE-004` | `deconstruct(x)` accepts class handles or `T[]` blocks only (never primitives or `null`); custom `deconstruct(self)` is forbidden (use `close(self)`) | `vexc` parse/check (`[LIFE]`) |
| `CTRL-001` | `switch` has zero implicit fallthrough and supports arbitrary nesting; `Enum` switch without `default` must be exhaustive | `vexc` parse/check (`[SWITCH]`) |
| `CTRL-002` | `break` / `continue` valid only in loops/switch (`[CTRL]`); `for (;;)` / `while (true)` and invariant-condition loops must have a reachable non-final exit (`[INFINITE-LOOP]`), `for` step expressions must have a side effect (`[FOR-STEP]`), and `if`/`else`/`while`/`for`/`switch` arms accept `{ ... }`, `;`, or a single statement | `vexc` parse/check |
| `RETURN-001` | Non-`fn` functions must return on all paths; no unconditional self-recursion | `vexc` check (`[RETURN]`/`[RECURSION]`) |
| `BLOCK-001` | No empty method/lambda bodies (`[EMPTY]`) and no bare `{}` statement blocks (`[BLOCK]`) | `vexc` check |
| `DISCARD-001` | `(fn) call()` explicitly discards call return values; forbidden on variables/expressions | `vexc` check (`[DISCARD]`) |
| `FFI-001` | `extern "header.h" { ... }` binds static C-ABI functions; `#native` + `intrinsic` ends with `;` | `vexc` parse/emit |
| `ANNOT-001` | `Annotation` members enforce target/retention; collisions require `#ClassName.annot(...)` | `vexc` check (`[ANNOT]`) |
| `SAFE-001` | Always-on runtime traps (including `-O2`) for bounds, div/mod-by-zero, handle liveness, and `(Class) any` unboxing (`TYPE_FAULT`) | `vexc` emit + `vex_runtime` |
| `INIT-001` | Uninitialized bindings are always zero-initialized (`0` / `false` / `null`) | `vexc` emit |
| `CAST-001` | Numeric conversions require explicit `(T) expr`; `string` and `utf8[]` are distinct (`String(buf)` clones) | `vexc` check/emit (`[CAST]`) |
| `EQ-001` | `==` / `!=` apply to primitives (`string` by UTF-8 content) and `null`; class equality uses `Class.equals(a, b)` | `vexc` check (`[EQ]`) |
| `LAMBDA-001` | Arrowless captureless lambdas `() { ... }` / `(u32 x) { ... }` lower to C function pointers | `vexc` parse/emit |
| `HOT-001` | `#hotcode` methods cannot allocate or call `Console.print` / `Console.throw` (checked transitively) | `vexc` check (`[HOT]`) |
| `NULL-001` | Literal `null` cannot be passed/returned to `#notnull`; provably-null locals cannot be dereferenced | `vexc` check (`[NULL]`) |
