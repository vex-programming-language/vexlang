# vex lang File, Directory, & Package Rules (v0)

## 1. One Class Per File (`NAME-001`, `NAME-002`)

- Every `.vex` source file must declare **exactly one** top-level `class` (or `abstract class`).
- The `.vex` extension must be lowercase (`.vex`, never `.VEX` or `.Vex`).
- The top-level `class` name must match the filename stem **case-sensitively**:
  - Valid: `Annotation.vex` containing `class Annotation`
  - Invalid: `annotation.vex` containing `class Annotation` -> `[NAME]` error
  - Invalid: `BadCase.vex` containing `class badCase` -> `[NAME]` error
- Multiple top-level classes in one file are forbidden (nested classes use `Outer::Inner` and live inside `Outer.vex`).

## 2. Directory Collision Ban (`NAME-003`)

- No directory may contain two `.vex` files whose names differ only by case (for example `Counter.vex` and `counter.vex` in the same folder).
- This rule is enforced even on case-sensitive Linux filesystems so every vex lang repository stays 100% portable to macOS APFS and Windows NTFS.
- Generated C files are always emitted as `vex_gen_<ClassName>.h` and `vex_gen_<ClassName>.c` so user classes like `Math.vex` or `String.vex` can never shadow system C headers (`<math.h>`, `<string.h>`).

## 3. `#package` as Source of Truth (`PKG-001`, `PKG-002`)

- `#package` must appear at the top of the file before any `#import` or `class`.
- The `#package` path must match the file's directory path relative to the project root (or stdlib root):
  - `core/lang/Annotation.vex` -> `#package core.lang`
  - `core/structures/ArrayList.vex` -> `#package core.structures`
  - `app/ui/Button.vex` -> `#package app.ui`
- Every `#package` segment must match `^[a-z][a-z0-9_]*$` (lowercase only, no leading digits or hyphens).

## 4. `#import` Resolution & Errors (`PKG-003`, `CLASS-001`)

- `#import a.b.c.ClassName` resolves to `<root>/a/b/c/ClassName.vex` (checking local/project root first, then `-L` package roots such as `core/`).
- Nested classes are imported via `::` (`#import a.b.c.Outer::Inner`).
- Wildcard imports (`#import a.b.*`) are forbidden -- every imported class must be named explicitly so dependencies stay greppable.
- Duplicate `#import` lines for the same class are rejected.
- Import cycles (`A -> B -> A`) are rejected (`[IMPORT-CYCLE]`).
- Missing `#import` targets or unknown class names fail with `[IMPORT]` / `[CLASS]` (class not found).
- Importing an `Annotation`-bearing class brings its `#annotationName(...)` directives into scope; name collisions require `#ClassName.annotationName(...)` (`[ANNOT]`).

## 5. CLI Entry Convention (`vexlang run FileName.vex`)

- Entry points are regular `.vex` files declaring `i32 main(string... args) {}` (no separate `.main` file extension).
- Use the `vexlang` CLI driver (`tools/vexlang`) from any project directory:
  - `cd path && vexlang run FileName.vex` resolves transitive `#import` dependencies and `core/shim/*.c|.m` + frameworks automatically, builds into `.vexbuild/<FileName>/`, and executes `main()`.
  - `vexlang build FileName.vex [-o <bin>]` builds an executable or static archive (`--lib`).
  - `vexlang export FileName.vex [-o <dir>]` exports a standalone `c23/` bundle + compiled binary.
