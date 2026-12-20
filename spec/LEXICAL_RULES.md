# vex lang Lexical, Spelling, & Literal Rules (v0)

## 1. Source Encoding

- Source files must be valid UTF-8 (no BOM).
- Line endings may be LF (`\n`) or CRLF (`\r\n`).
- Non-ASCII characters are allowed inside string literals and comments only -- never in identifiers, operators, or quote delimiters (`[LEX-011]`).

## 2. Identifiers & Spellings (`LEX-001`, `LEX-002`)

- **Allowed first character:** ASCII letters `a-z`, `A-Z`, or underscore `_`.
- **Forbidden first character:** digits `0-9` and any symbol (`$`, `@`, `-`, `#`, `!`, etc.).
- **Allowed continuation characters:** ASCII letters `a-z`, `A-Z`, digits `0-9`, or underscore `_`.
- **Regex:** `^[A-Za-z_][A-Za-z0-9_]*$`
- **Case sensitivity:** all identifiers, filenames, class names, method names, and field names are strictly case-sensitive (`Console.print` is valid; `Console.Print` is `[METHOD]`).
- **Double-underscore ban (`LEX-002`):** identifiers starting with `__` are reserved for the C23 backend and forbidden in `.vex` user code.

### Naming Conventions (Style)

| Construct | Convention | Example |
| :--- | :--- | :--- |
| Class / File | `PascalCase` (enforced exact match) | `FancyCounter` in `FancyCounter.vex` |
| Package segments | `lowercase` (`PKG-002`) | `#package core.lang` |
| `Enum` members | `UPPER_SNAKE_CASE` static `Enum` fields | `Enum RED = 1;` |
| `Annotation` members | `#camelCase` static `Annotation` fields | `Annotation #final();` |
| Functions / methods | `camelCase` | `setOnChanged`, `clamp` |
| Variables / fields | `camelCase` | `maxCount`, `isReady` |
| Generic type params | Single uppercase letter or `PascalCase` | `T`, `K`, `V`, `Item` |

## 3. The 23 Reserved Words (`LEX-003`)

On Go's counting rule (excluding `true`, `false`, `null`), vex lang has **20 grammar keywords** (23 total reserved words). None may be used as variable, field, class, or function names:

| Category | Reserved Words |
| :--- | :--- |
| Types & structure (3) | `class`, `abstract`, `struct` |
| Visibility & concurrency (3) | `internal`, `private`, `atomic` |
| Lifecycle & FFI (3) | `construct`, `deconstruct`, `extern` |
| Functions & literals (5) | `self`, `return`, `true`, `false`, `null` |
| Control flow (9) | `if`, `else`, `while`, `for`, `switch`, `case`, `default`, `break`, `continue` |

- `fn` is a first-class primitive type (void return and function value type).
- Compiler directives (`#package`, `#import`, `#override`, `#native`) and internal `intrinsic` are not user keywords.

## 4. Reserved Primitive, Slice, & SIMD Type Names (`LEX-004`)

Built-in type names cannot be shadowed by user classes, fields, parameters, or variables (`[LEX-004]`):

- **Unsigned integers (`u32` default):** `u8`, `u16`, `u32`, `u64`, `u128`, `bytes`
- **Signed integers:** `i8`, `i16`, `i32`, `i64`, `i128`
- **Floating point:** `b16` (bfloat16), `f16` (IEEE-754 half), `f32`, `f64`
- **Logical, text, dynamic:** `bool`, `utf8`, `utf8[]`, `string`, `any`, `fn`
- **SIMD vectors:** `vec2<T>`, `vec3<T>`, `vec4<T>` (numeric `#scalar T`, no shorthand aliases)
- **SIMD matrices:** `mat2<T>`, `mat3<T>`, `mat4<T>` (numeric `#scalar T`, no shorthand aliases)
- **2D rectangles:** `rect<T>` (numeric `#scalar T`, no shorthand aliases)

### `u32` Default Integer Rule (`TYPE-001`)

- **`u32` is the default integer type** for all functions, counts, indices, lengths, capacities, and loops where negative values are not semantically possible.
- Using `u32` by default prevents sign-flipping and signed-to-unsigned wrap bugs at API boundaries.
- Reserve `i32` (and `i64`) for genuinely negative values, signed deltas, or OS/C-ABI contracts such as `i32 main(string... args)` exit codes.

## 5. Forbidden Syntax & Removed Keywords (`LEX-005` .. `LEX-008`)

- **`[LEX-005]` Arrow operator `->`:** forbidden everywhere (use `.` for member access and `(u32 x) { ... }` for lambdas).
- **`[LEX-006]` `nullptr`:** forbidden; use `null`.
- **`[LEX-007]` Removed C-era keywords:** `alignof`, `asm` are rejected.
- **`[LEX-008]` Removed v1.1 keywords:** `public`, `interface`, `inherits`, `final`, `annotation`, `do`, `sizeof`, `push_context` (and `enum`, `readonly`, `const`, `volatile`, `chars`) are rejected.
- **Raw C preprocessor macros (`#define`, `#ifdef`, `#include`):** forbidden; use `#package`, `#import`, `#final`, and `extern "header.h" { ... }`.

## 6. Number Literals (`LEX-009`)

- **Valid integer literals:** decimal (`42`, `1_000_000`), hex (`0xFF_FF`), binary (`0b1010_0101`).
- **Valid float literals:** decimal with fraction (`0.0`, `3.14_159`), optional exponent (`1e6`, `1.0e-3`), optional float/double suffix **only when a decimal point or exponent is present** (`1.5f`, `1.5F`, `1.5d`, `1.5D`).
- **Forbidden / invalid number literals (`[LEX-009]`):**
  - **Hyphen separators (`1-000`):** `-` is subtraction (`1 - 000`), never a digit separator. Use `_` (`1_000`).
  - **C/Java integer suffixes (`1000L`, `1000LL`, `1000u`, `1000U`, `1000UL`):** forbidden. Use explicit casts (`(u64) 1000`, `(i64) 1000`).
  - **Float suffix on bare integer (`1000f`, `1000F`, `1000d`, `1000D`):** forbidden without `.` or `e`/`E`. Write `1000.0f` or `(f32) 1000`.
  - **Underscore placement:** leading (`_1000` is an identifier), trailing (`1000_`), consecutive (`1__000`), or adjacent to radix prefix (`0x_FF`, `0b_10`) are invalid.
  - **Empty or invalid radix digits:** `0x`, `0b`, `0b102`, `0x1G` are rejected.

## 7. String & `utf8` Character Literals (`LEX-010`, `LEX-011`)

- **Strings (`string`):** double-quoted UTF-8 (`"hello\n"`) with valid escapes (`\"`, `\'`, `\\`, `\n`, `\r`, `\t`, `\0`, `\xHH`). No `${...}` interpolation.
- **`utf8` character literals (`utf8`):** single-quoted single ASCII/escaped byte (`'a'`, `'\n'`, `'\0'`, `'\x41'`).
- **Broken / invalid literals (`[LEX-010]`, `[LEX-011]`):**
  - **Unterminated string literal (`"hello`):** missing closing `"` before EOF -> compile error (`[LEX-010]`).
  - **Unterminated, empty (`''`), or multi-character (`'ab'`) char literal:** compile error (`[LEX-010]`).
  - **Invalid escape (`"\q"`):** compile error (`[LEX-010]`).
  - **Smart / curly quotes (U+201C/U+201D/U+2018/U+2019):** non-ASCII quote characters are rejected (`[LEX-011]`).

## 8. Comments

- `/* block comment */` and Javadoc `/** ... */` (standard libraries use Javadoc `/** ... */` strictly above declarations).
- `// line comment` is accepted in user `.vex` source, though `core/` standard library files use `/** ... */` Javadoc only.
