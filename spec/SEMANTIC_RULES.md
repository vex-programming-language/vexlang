# vex lang Semantic, Memory, & Control-Flow Rules (v0)

## 1. Visibility, `#final`, & `u32` Default (`VIS-001`, `FINAL-001`, `TYPE-001`)

- **Public by default:** `public` is removed (`[LEX-008]`). Declarations are public unless marked `internal` (same `#package`) or `private` (same class/file). Cross-package `internal` or external `private` access fails with `[VIS]`.
- **Effectively final + `#final`:** `vexc` infers finality for locals/parameters that are never reassigned. Attach `#final` explicitly to lock locals, parameters, fields, or methods (`[FINAL]`).
- **`u32` default integer rule (`TYPE-001`):** Use `u32` as the default integer type for all non-negative counts, indices, lengths, capacities, loops, and return values to prevent sign-flipping bugs. Reserve `i32` / `i64` for genuinely negative numbers and OS exit codes (`i32 main(string... args)`).

## 2. `atomic` Concurrency Rules (`ATOMIC-001`)

- Reading an `atomic` variable or field into a non-atomic expression performs a cached acquire load (`atomic_load_explicit(..., memory_order_acquire)`).
- Writing a non-atomic expression into an `atomic` slot requires an explicit `(atomic)` cast (`[ATOMIC]`):
  - Valid: `x = (atomic) (nonAtomic + 33);`
  - Invalid: `x = nonAtomic + 33;` -> `[ATOMIC]`
- `x++`, `x--`, `++x`, `--x`, `x += n`, `x -= n` on `atomic` slots emit true atomic RMW instructions.

## 3. Compiler-Internal `re` Arenas, `utf8[]`, `T[]`, & Lifetimes (`LIFE-001` .. `LIFE-004`)

- **Compiler-internal `re` arenas:** Arenas (`VexArena`, `16 KiB` pages on Apple Silicon, `4 KiB` elsewhere, 32-byte payload alignment, 32-byte `VexMemoryHeader`) live inside `vex_runtime.c`. There is no user-facing `push_context` or `context` boilerplate.
- **Text & slices (`utf8[]` vs `string`):**
  - `utf8` is an 8-bit UTF-8 code unit; `utf8[]` is a mutable UTF-8 slice backed by `core.lang.UTF8`.
  - `string` is an immutable UTF-8 view (`s.len`, `s[i]`, `s[first, last]`, `String.sub(s, start, end)`, `String(utf8[] buf)`).
- **No raw array pointers or fixed `T[N]` types (`LIFE-003`):** Use `T[]` (`T[n]`, cleared via `{}`, copied via `Array.copy(src)`).
- **Universal `deconstruct(...)` intrinsic (`LIFE-004`):**
  - **[LIVE]** Custom `deconstruct(self)` declarations are forbidden; classes owning OS resources define `close(self)`, which `deconstruct(obj)` invokes automatically before poisoning the block.
  - **[LIVE]** `deconstruct(x)` accepts class handles or `T[]` blocks only (`[LIFE]` on primitives/null). Use after `deconstruct(x)` (including aliases, loop back-edges, and unreturned branches) is `[UAF]`; double `deconstruct(x)` without reconstruction is `[DOUBLE-FREE]`.
  - **[DESIGN]** Compile-time-only deconstruction contract (Doctor):
    - **No local `deconstruct(localVar)`:** Local variables are compiler-managed and auto-deconstruct at scope exit; manual `deconstruct` on locals is forbidden (use an inner scope or helper function for early release).
    - **No conditional, loop, or concurrent standalone `deconstruct`:** Standalone `deconstruct(...)` is illegal inside `if`, `switch`, `for`, `while`, and `atomic`/`sync` blocks. This restriction is viral across calls: any function that deconstructs a parameter cannot be called inside branches, loops, or concurrent blocks.
    - **No `deconstruct` on pinned or escaped handles:** `static`, `#final`, and container/field-escaped handles cannot be manually deconstructed; pinned handles tear down at exit and escaped handles are reclaimed by their owning container/region prune pass.
    - **Atomic replace-deconstruct & null-safe intrinsics:** `deconstruct(slot ? replacement)` (destroy old value if non-null and install `replacement` atomically) and `deconstruct(slot?)` (idempotent null-safe destroy) are legal on unaliased owned `self.field`s and container slots inside `if` or `close()`, eliminating "maybe-dead" branch states without runtime drop flags.
- **Nullability & object-as-boolean conditions (`NULL-001`):** Use `#notnull` on parameters/returns; literal `null` or provably-null dereferences fail with `[NULL]`. In `if`/`while` conditions, class handles, `fn` variables, and `any` are valid booleans (`if (obj)` lowers to `obj != null`, `if (!obj)` lowers to `obj == null`) with flow-sensitive null narrowing across `then`/`else` branches.

## 4. Inheritance, `Enum`, & `Annotation` (`INHERIT-001`, `ANNOT-001`)

- **Sealed by default:** Concrete `class Name {}` cannot be inherited (`[INHERIT]`). Only `abstract class Base {}` can be inherited in a single acyclic downward chain (`[CYCLE]`, `[ABSTRACT]`).
- **Inherited struct fields & no shadowing:** A subclass automatically inherits its parent's `struct {}` fields at offset 0 (no local `struct {}` block is required when adding no new fields). Redeclaring a field name that already exists in a parent class is rejected with `[SCOPE]`.
- **Parent constructor delegation (`self(...)`):** Inside a subclass `construct(...)`, `self(args...)` delegates directly to the parent class's matching `construct(...)` (zero extra keywords; `#override` is for overridden methods, not constructors). Polymorphic base handles (`Base x = Sub(...)`) dispatch overridden `#override` methods dynamically across native ARM64, bytecode VM, and ARM64 JIT.
- **`Enum` as a class:** Static `Enum` members inside a class (`Enum RED = 1;`) accessed as `Class.RED`, with exhaustive `switch` checking (`[SWITCH]`).
- **`Annotation` as a class:** Static `Annotation` members (`Annotation #pragma(string... comment);`).

## 5. Lookup, Resolution, & Call Errors (`CLASS-001`, `METHOD-001`, `FIELD-001`, `IDENT-001`, `ARG-001`)

- **Class not found (`[CLASS]` / `[IMPORT]`):** Unknown or unimported class/type reference.
- **Method not found (`[METHOD]`):** Calling a missing or wrongly-cased method on a class or instance (`obj.missing()`, `Console.Print(...)`).
- **Field not found (`[FIELD]`):** Reading/writing a missing or wrongly-cased field on `self` or an object.
- **Undeclared identifier (`[IDENT]`):** Using an undeclared local, parameter, or constant.
- **Arguments & varargs (`[ARG]` / `[VARARGS]` / `[OVERLOAD]`):** Mismatched arity/types, `T...` not in trailing position, or ambiguous overloads.
- **Two-way overloading & `#overload` (`[OVERLOAD]` / `[W-OVERLOAD]`):** Overloaded methods on a class are disambiguated by both parameter types and expected return type (propagated from variable declarations, assignments, field/index stores, `return` statements, nested call parameter types, and explicit casts). Two methods collide only when both parameter signature and return type are identical. Unconstrained calls that still tie fail with `[OVERLOAD]`. Annotating overloaded methods with `#overload` is recommended for readability -- omitting it emits a non-fatal `[W-OVERLOAD]` warning.

## 6. Control Flow, Blocks, & Safety (`CTRL-001`, `CTRL-002`, `RETURN-001`, `BLOCK-001`, `SAFE-001`)

- **Loops & `switch`:** `while (cond)`, four `for` forms (`for (cond)`, `for (T x : arr)`, `for (init; cond; update)`, `for (init1, init2; cond; update)`), and exit-required `for (;;)` (`[INFINITE-LOOP]` if no reachable non-final exit). `switch` has zero implicit fallthrough and checks `Enum` exhaustiveness (`[SWITCH]`).
- **Blocks & returns:** No empty method/lambda bodies (`[EMPTY]`), no bare `{}` blocks (`[BLOCK]`), all paths in non-`fn` functions must return (`[RETURN]`), and unconditional self-recursion is rejected (`[RECURSION]`).
- **Call-only `(fn)` discard (`DISCARD-001`):** `(fn) call()` discards a return value; rejected on variables (`[DISCARD]`).
- **Always-on runtime traps (including `-O2`):** Bounds checks, div/mod-by-zero, handle liveness (`if (obj)` traps on freed handles), and `(Class) anyVar` unboxing (`TYPE_FAULT`).
