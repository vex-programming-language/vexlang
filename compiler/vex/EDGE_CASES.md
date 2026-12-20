# Stage 0 (`compiler/c23/`) Compiler Edge Cases Log

This log records Stage 0 C23 compiler (`language/build/vexc`) edge cases encountered while porting and bootstrapping the self-hosted Vex compiler in `language/compiler/vex/`. Per the rewrite freeze rule, `compiler/c23/` was not modified for these cases; they are tracked here so they can be fixed cleanly in `compiler/vex/` (Stage 1+) or patched selectively in Stage 0 if needed to link `vexc_stage1`.

## Parser & Type-Checker (`check/` & `parse/`)

1. **Function-pointer parameter types reject generic type arguments (`[PARSE]`)**
   - **Trigger:** Declaring a function-pointer parameter such as `bool(CheckScope, ArrayList<u32>) stmtChecker`.
   - **Behavior:** Stage 0 parser rejects `<u32>` inside function-pointer parameter lists, and stripping `<u32>` to raw `ArrayList` emits `ArrayList` (unmonomorphized) in C headers.
   - **Vex-side workaround applied:** Passed concrete non-generic `AstExpr` (`bool(CheckScope, AstExpr) stmtChecker`) in `ExprChecker.vex` and `Checker.vex`.

2. **MIR `[PROOF]` bounds checker does not track length aliases**
   - **Trigger:** `bytes n = s.len; if (n == 0) { return false; } ... s[0]`.
   - **Behavior:** `[PROOF]` fails to prove `s[0]` is in bounds because the guard checks alias `n` instead of `s.len`.
   - **Vex-side workaround applied:** Guard `if (s.len < 1) { return false; }` directly before indexing.

3. **MIR `[PROOF]` does not extract bounds facts across compound `||` early returns**
   - **Trigger:** `if (h.len == 0 || h[0] == (utf8) '/') { return false; }` or `if (!hasExpr(...) || outVal.len == 0) { return false; }`.
   - **Behavior:** `[PROOF]` flags `h[0]` / `outVal[0]` as unproved despite short-circuiting.
   - **Vex-side workaround applied:** Split into standalone `if (h.len < 1) { return false; }` guards.

4. **MIR `[PROOF]` does not propagate `i + 1 < arr.len` across `i = i + 1`**
   - **Trigger:** `if (i + 1 >= args.len) { return false; } i = i + 1; string v = args[i];`.
   - **Behavior:** `[PROOF]` flags `args[i]` as unproved after mutating `i`.
   - **Vex-side workaround applied:** Bind `bytes valIdx = i + 1; if (valIdx >= args.len) { return false; } string v = args[valIdx]; i = valIdx;`.

5. **MIR `[PROOF]` parallel-slice loop bounds require each slice's `.len` in the loop guard**
   - **Trigger:** Allocating multiple equal-length slices (`before`, `afterThen`, `beforeNull`, `afterThenNull`) and looping `for (bytes k = 0; k < snapN && k < before.len; k++)`.
   - **Behavior:** `[PROOF]` proves `before[k]` but flags the sibling slices as unproved.
   - **Vex-side workaround applied:** Include `&& k < sibling.len` in the loop condition in `Checker.vex`.

6. **MIR `[PROOF]` shift-count proofs require range guard before shift**
   - **Trigger:** `((u32) 1 << bMin)` evaluated on the LHS of `&& bMin < 12`, or `>> shift` where `shift` came from an `ArrayList<u32>`.
   - **Behavior:** `[PROOF]` rejects shift counts not statically bounded in `[0, 32)` / `[0, 64)`.
   - **Vex-side workaround applied:** Reordered `bMin < 12 && ((u32) 1 << bMin) ...` and masked dynamic shifts (`shift & 31`, `(u32) laneW & 63`) in `CEmitter.vex` and `CEmitExpr.vex`.

## C23 Emitter (`emit/`) -- Patched in Stage 0 (Stage 1 Binary Linked)

Before patching Stage 0, `build/vexc build compiler/vex/cli/VexcMain.vex -o build/vexc_stage1 --emit-dir build/gen_stage1 --obj-dir build/obj_stage1` emitted 159 C23 translation units with **137/159 passing** and **22/159 failing** across three emitter bugs (plus 1 line in `TypeChecker.vex:992`). All three Stage 0 emitter bugs are now patched in `compiler/c23/emit/{emit_c_expr.c,emit_c_types.c}` and `build/vexc_stage1` compiles and links cleanly (`-O2`, **159/159 C23 units pass**):

7. **[PATCHED in `emit_c_expr.c`] `Array_1(n)` emitted for `T[] x = Array(n)` slice allocations**
   - **Trigger:** `u8[] buf = Array(n);` or `utf8[] buf = Array(slen);`.
   - **Fix:** `VEX_STMT_VAR_DECL` and `VEX_STMT_ASSIGN` now emit `vex_slice_alloc_raw(...)` for `Array(n)` assigned to a slice target.
   - **Previously affected (7):** `BinReader.vex`, `Checker.vex`, `DocMethodCtx.vex`, `DocState.vex`, `Doctor.vex`, `ExprChecker.vex`, `ProofEngine.vex`.

8. **[PATCHED in `emit_c_expr.c`] `ArrayList_1(n)` emitted for `self.field = ArrayList(n)` inside constructors**
   - **Trigger:** Assigning `self.items = ArrayList(8);` directly to a generic `ArrayList<T>` field inside `construct()`.
   - **Fix:** `VEX_STMT_ASSIGN` now resolves generic type arguments via `VexEmit_resolveExprGenericArgs` and emits `ArrayList_<T>_1(vex_ctx_arena(), n)`.
   - **Previously affected (3):** `CliOptions.vex`, `DiagBag.vex`, `ImportLoader.vex`.

9. **[PATCHED in `emit_c_expr.c` & `emit_c_types.c`] Chained field access on method return values omits handle dereference (`(*expr.ptr).field`)**
   - **Trigger:** Accessing a struct field directly on a function/method call returning a class handle, e.g. `AstFile.exprAt(cf, id).kind`, `ParseCursor.peek(cur).kind`, `CheckScope.varAt(sc, k).state`, `Overseer.fileAt(ov, idx).className`.
   - **Fix:** `VexEmit_inferExprType` now resolves both explicit-self static calls (`ClassName.method(instance, ...)`) and instance method calls (`obj.method(...)`), and `VEX_EXPR_MEMBER` dereferences reference-class non-identifier bases via `(*(<obj>).ptr).<field>`.
   - **Previously affected (13):** `CEmitExpr.vex`, `CEmitter.vex`, `CfgBuilder.vex`, `CheckPlannedCtx.vex`, `Checker.vex`, `CompLowerExpr.vex`, `CompWriter.vex`, `DoctorAnalyzer.vex`, `ExprChecker.vex`, `ParseCursor.vex`, `ParseExpr.vex`, `ParseStmt.vex`, `Parser.vex`, `ProofEngine.vex`, `TypeChecker.vex`.

## Stage 1 Runtime Smoke-Test Findings (`vexc_stage1`)

- `vexc_stage1 lex compiler/vex/cli/VexcMain.vex` -- PASS (tokens printed cleanly).
- `vexc_stage1 parse compiler/vex/cli/VexcMain.vex` -- PASS (AST printed cleanly).
- `vexc_stage1 check ../core/sys/MacOS.vex` -- PASS (`vexc: checked 1 file(s) -- OK`).
- `vexc_stage1 emit -o /tmp/stage1_macos_out ../core/sys/MacOS.vex` -- PASS (emits `vex_gen_MacOS.c`, `vex_gen_MacOS.h`, `vex_gpu_shaders.h`).
- `vexc_stage1 check compiler/vex/cli/VexcMain.vex` -- **FAILS (Stage 1 -> Stage 2 next step)**: Stage 1's `Checker.vex` / `TypeChecker.vex` currently flags `core/` `#intrinsic` / `#hotcode` / `#final` annotations, `Doctor.vex` `#export`, and `File.vex` `coexist` checks when checking the full 125-file compiler graph.
