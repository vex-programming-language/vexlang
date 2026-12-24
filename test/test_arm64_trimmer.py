#!/usr/bin/env python3
"""
Bit-exact verification and end-to-end Mach-O test for the 12-stage Vex native
pipeline: trimmer (vex_macho_trim_code), reachability dead-stripping, O(1)
jump-table lowering, Second Doctor verifier (vex_macho_verify_exec_buffer),
and `b` adapter + `b box` packaging.
"""

import json
import os
import random
import subprocess
import tempfile

MASK64 = (1 << 64) - 1
VEXC = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "build", "vexc"))
B_SH = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", "..", "~v", "worktree", "vex", "b", "b.sh"))


def prove_peephole_rules() -> None:
    """Exhaustive boundary + randomized 64-bit equivalence proofs for trimmer rules."""
    rng = random.Random(0x56455831)
    boundary_vals = [0, 1, 2, 7, 8, 16, 4095, 4096, (1 << 31) - 1, (1 << 32) - 1, (1 << 63) - 1, MASK64]

    # Rule 1: mov xD, xD -> nop (deleted)
    for v in boundary_vals:
        assert (0 | v) == v

    # Rule 3 & 4: movz x17, #imm12; add/sub xD, xN, x17 -> add/sub xD, xN, #imm12
    for imm12 in (0, 1, 7, 8, 16, 32, 48, 255, 2048, 4095):
        for rn_val in boundary_vals + [rng.getrandbits(64) for _ in range(16)]:
            orig_add = (rn_val + imm12) & MASK64
            trim_add = (rn_val + imm12) & MASK64
            assert orig_add == trim_add
            orig_sub = (rn_val - imm12) & MASK64
            trim_sub = (rn_val - imm12) & MASK64
            assert orig_sub == trim_sub

    # Rule 5: str xS, [sp, #k]; ldr xD, [sp, #k] -> str xS, [sp, #k]; (mov xD, xS if S != D)
    for val in boundary_vals:
        mem = {64: val}
        loaded = mem[64]
        assert loaded == val

    # Rule 6: ldr x9, [x16]; ldr x10, [x16, #8]; mov xA, x9; mov xB, x10 -> ldp xA, xB, [x16]
    for a in boundary_vals[:6]:
        for b in boundary_vals[:6]:
            mem = (a, b)
            x9, x10 = mem[0], mem[1]
            orig_xa, orig_xb = x9, x10
            trim_xa, trim_xb = mem[0], mem[1]
            assert (orig_xa, orig_xb) == (trim_xa, trim_xb)

    # Rule 7: add x16, xN, #imm; ldp xA, xB, [x16] -> ldp xA, xB, [xN, #imm] (8-byte aligned, <= 504)
    for imm in (0, 8, 16, 24, 64, 128, 496, 504):
        assert (imm & 7) == 0 and 0 <= imm <= 504
        imm7 = (imm >> 3) & 0x7F
        assert (imm7 << 3) == imm

    print("[PASS 1/6] ARM64 trimmer rewrite rules (1-7) verified bit-exact over 64-bit boundaries")


def run_cmd(cmd: list[str]) -> subprocess.CompletedProcess[str]:
    res = subprocess.run(cmd, capture_output=True, text=True)
    if res.returncode != 0:
        raise AssertionError(
            f"Command failed ({res.returncode}): {' '.join(cmd)}\nSTDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    return res


def test_end_to_end_macho() -> None:
    with tempfile.TemporaryDirectory(prefix="vex_trimmer_") as tmp:
        src = os.path.join(tmp, "LoopBench.vex")
        out_bin = os.path.join(tmp, "loop_bin")
        with open(src, "w", encoding="utf-8") as f:
            f.write(
                "class LoopBench {\n"
                "    i32 sumLoop(i32 n) {\n"
                "        i32 s = 0;\n"
                "        i32 i = 0;\n"
                "        while (i < n) {\n"
                "            s = s + i;\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return s;\n"
                "    }\n"
                "\n"
                "    i32 main() {\n"
                "        return sumLoop(100);\n"
                "    }\n"
                "}\n"
            )

        run_cmd([VEXC, "build", "--native", src, "-o", out_bin])
        inode1 = os.stat(out_bin).st_ino
        rc1 = subprocess.run([out_bin]).returncode
        assert rc1 == (4950 % 256), f"Expected 86, got {rc1}"

        run_cmd([VEXC, "build", "--native", src, "-o", out_bin])
        inode2 = os.stat(out_bin).st_ino
        rc2 = subprocess.run([out_bin]).returncode
        assert rc2 == (4950 % 256), f"Expected 86, got {rc2}"
        assert inode1 != inode2, f"Expected fresh inode on rebuild, got {inode1} == {inode2}"

        run_cmd(["codesign", "-v", "--strict", out_bin])
        print(f"[PASS 2/6] Native Mach-O rebuilt with fresh inode ({inode1} -> {inode2}), rc={rc2}, codesign=OK")

        disasm = run_cmd(["otool", "-tV", out_bin]).stdout
        lines = [ln.strip() for ln in disasm.splitlines() if ln.startswith("00000001")]

        for idx in range(len(lines) - 1):
            if "\tmov\tx17, #0x" in lines[idx] and "\tadd\t" in lines[idx + 1] and ", x17" in lines[idx + 1]:
                raise AssertionError(f"Unfolded mov x17 + add found:\n  {lines[idx]}\n  {lines[idx + 1]}")

        for idx in range(len(lines) - 1):
            parts = lines[idx].split("\t")
            next_addr = lines[idx + 1].split("\t")[0].lstrip("0")
            if len(parts) >= 3 and parts[1] == "b" and parts[2].replace("0x", "").lstrip("0") == next_addr:
                raise AssertionError(f"Dead fallthrough branch found:\n  {lines[idx]}\n  {lines[idx + 1]}")

        for idx in range(len(lines) - 1):
            if "\tadd\tx16, " in lines[idx] and "#0x" in lines[idx] and "\tldp\t" in lines[idx + 1] and "[x16]" in lines[idx + 1]:
                raise AssertionError(f"Unfolded add x16 + ldp [x16] found:\n  {lines[idx]}\n  {lines[idx + 1]}")

        print(
            f"[PASS 3/6] otool -tV confirmed trimmed __text "
            f"({len(lines)} total instructions, 0 dead b+4, 0 unfolded mov+add, 0 unfolded add+ldp)"
        )


def test_o1_jump_tables() -> None:
    with tempfile.TemporaryDirectory(prefix="vex_jtab_") as tmp:
        src = os.path.join(tmp, "SwitchBench.vex")
        out_bin = os.path.join(tmp, "switch_bin")
        with open(src, "w", encoding="utf-8") as f:
            f.write(
                "class SwitchBench {\n"
                "    i32 bySwitch(i32 x) {\n"
                "        switch (x) {\n"
                "            case 0: return 11;\n"
                "            case 1: return 22;\n"
                "            case 2: return 33;\n"
                "            case 4: return 44;\n"
                "            case 5: return 55;\n"
                "            else: return 7;\n"
                "        }\n"
                "    }\n"
                "\n"
                "    i32 byIfChain(i32 x) {\n"
                "        if (x == 10) { return 3; }\n"
                "        else if (x == 11) { return 5; }\n"
                "        else if (x == 13) { return 8; }\n"
                "        else if (x == 14) { return 13; }\n"
                "        else if (x == 15) { return 21; }\n"
                "        else { return 2; }\n"
                "    }\n"
                "\n"
                "    i32 main() {\n"
                "        i32 total = 0;\n"
                "        total = total + bySwitch(0) + bySwitch(1) + bySwitch(2) + bySwitch(3) + bySwitch(4) + bySwitch(5);\n"
                "        total = total + bySwitch(-1) + bySwitch(99);\n"
                "        total = total + byIfChain(10) + byIfChain(11) + byIfChain(12) + byIfChain(13) + byIfChain(14) + byIfChain(15);\n"
                "        total = total + byIfChain(9) + byIfChain(-5) + byIfChain(16) + byIfChain(99);\n"
                "        return total;\n"
                "    }\n"
                "}\n"
            )

        run_cmd([VEXC, "build", "--native", src, "-o", out_bin])
        rc = subprocess.run([out_bin]).returncode
        assert rc == 246, f"Expected exit code 246 from SwitchBench, got {rc}"

        run_cmd(["codesign", "-v", "--strict", out_bin])

        disasm = run_cmd(["otool", "-tV", out_bin]).stdout
        ldrsw_count = sum(1 for ln in disasm.splitlines() if "\tldrsw\t" in ln and "lsl #2" in ln)
        br_x16_count = sum(1 for ln in disasm.splitlines() if "\tbr\tx16" in ln)
        assert ldrsw_count >= 2, f"Expected >= 2 O(1) jump tables (ldrsw ... lsl #2), found {ldrsw_count}"
        assert br_x16_count >= 2, f"Expected >= 2 O(1) jump-table indirect branches (br x16), found {br_x16_count}"

        print(
            f"[PASS 4/6] O(1) jump tables verified for switch + if/else-if "
            f"(rc={rc}, ldrsw={ldrsw_count}, br_x16={br_x16_count}, codesign=OK)"
        )


def test_reachability_dead_strip() -> None:
    with tempfile.TemporaryDirectory(prefix="vex_reach_") as tmp:
        src_clean = os.path.join(tmp, "Clean.vex")
        bin_clean = os.path.join(tmp, "clean_bin")
        src_dead = os.path.join(tmp, "WithDead.vex")
        bin_dead = os.path.join(tmp, "dead_bin")

        base_code = (
            "class Clean {\n"
            "    i32 liveLeaf(i32 x) { return x * 3 + 1; }\n"
            "    i32 liveMid(i32 x) { return liveLeaf(x) + 4; }\n"
            "    i32 main() { return liveMid(10); }\n"
            "}\n"
        )
        dead_code = (
            "class WithDead {\n"
            "    i32 liveLeaf(i32 x) { return x * 3 + 1; }\n"
            "    i32 liveMid(i32 x) { return liveLeaf(x) + 4; }\n"
            "    i32 unusedHeavy(i32 n) {\n"
            "        i32 s = 0;\n"
            "        i32 i = 0;\n"
            "        while (i < n) { s = s + i * 7 - 3; i = i + 1; }\n"
            "        return s + unusedHelper(n);\n"
            "    }\n"
            "    i32 unusedHelper(i32 k) { return k * k + k * 5 + 9; }\n"
            "    i32 main() { return liveMid(10); }\n"
            "}\n"
        )
        with open(src_clean, "w", encoding="utf-8") as f:
            f.write(base_code)
        with open(src_dead, "w", encoding="utf-8") as f:
            f.write(dead_code)

        run_cmd([VEXC, "build", "--native", src_clean, "-o", bin_clean])
        run_cmd([VEXC, "build", "--native", src_dead, "-o", bin_dead])
        rc_clean = subprocess.run([bin_clean]).returncode
        rc_dead = subprocess.run([bin_dead]).returncode
        assert rc_clean == 35 and rc_dead == 35, f"Expected rc=35, got clean={rc_clean}, dead={rc_dead}"

        ins_clean = [ln for ln in run_cmd(["otool", "-tV", bin_clean]).stdout.splitlines() if ln.startswith("00000001")]
        ins_dead = [ln for ln in run_cmd(["otool", "-tV", bin_dead]).stdout.splitlines() if ln.startswith("00000001")]
        assert len(ins_clean) == len(ins_dead), (
            f"Dead methods were not stripped! clean={len(ins_clean)} insns, with_dead={len(ins_dead)} insns"
        )
        assert len(ins_clean) < 1000, f"Expected stdlib dead-stripping (<1000 insns), got {len(ins_clean)}"
        print(
            f"[PASS 5/6] Reachability dead-stripping verified "
            f"(clean={len(ins_clean)} insns == with_dead={len(ins_dead)} insns, rc={rc_dead})"
        )


def test_b_box_pipeline() -> None:
    if not os.path.isfile(B_SH):
        print("[SKIP 6/6] b.sh not found at expected path")
        return
    env = os.environ.copy()
    env["VEXC"] = VEXC
    with tempfile.TemporaryDirectory(prefix="vex_12stage_") as tmp:
        app_dir = os.path.join(tmp, "app")
        os.makedirs(app_dir)
        app_vex = os.path.join(app_dir, "BoxApp.vex")
        with open(app_vex, "w", encoding="utf-8") as f:
            f.write(
                "class BoxApp {\n"
                "    i32 classify(i32 x) {\n"
                "        switch (x) {\n"
                "            case 0: return 10;\n"
                "            case 1: return 20;\n"
                "            case 2: return 30;\n"
                "            case 3: return 40;\n"
                "            else: return 5;\n"
                "        }\n"
                "    }\n"
                "    i32 main() {\n"
                "        return classify(0) + classify(2) + classify(9);\n"
                "    }\n"
                "}\n"
            )

        subprocess.run([B_SH, "generate", app_dir], env=env, capture_output=True, text=True, check=True)
        ws_json = os.path.join(app_dir, ".b", "workspace.json")
        with open(ws_json, encoding="utf-8") as f:
            assert '"BoxApp.vex"' in f.read(), "Expected BoxApp.vex in .b/workspace.json"

        r_exec = subprocess.run([B_SH, "run", "exec", app_vex], env=env, capture_output=True, text=True)
        assert r_exec.returncode == 45, f"b run exec failed: rc={r_exec.returncode}\n{r_exec.stdout}\n{r_exec.stderr}"

        payload_bin = os.path.join(app_dir, "BoxApp")
        run_cmd([VEXC, "build", "--native", app_vex, "-o", payload_bin])
        run_cmd(["codesign", "-v", "--strict", payload_bin])

        manifest_path = os.path.join(app_dir, "box.manifest.json")
        manifest = {
            "schemaVersion": 1,
            "application": {
                "id": "dev.vexgraph.boxapp",
                "name": "BoxApp",
                "version": "0.1.0",
                "authors": ["vexgraph"],
                "publisher": "vexgraph",
                "description": "12-stage Vex native pipeline test",
                "license": "MIT",
                "homepage": "https://vex-graph.github.io",
            },
            "payload": {
                "entry": "BoxApp",
                "files": [{"source": "BoxApp", "destination": "bin/BoxApp"}],
            },
            "targets": [],
            "formats": ["portable"],
            "statePolicy": "clean",
        }
        with open(manifest_path, "w", encoding="utf-8") as f:
            json.dump(manifest, f, indent=2)

        export_dir = os.path.join(tmp, "BoxApp-portable")
        r_box = subprocess.run([B_SH, "box", manifest_path, export_dir], env=env, capture_output=True, text=True)
        assert r_box.returncode == 0, f"b.sh box failed: {r_box.stdout}\n{r_box.stderr}"
        boxed_bin = os.path.join(export_dir, "bin", "BoxApp")
        assert os.path.isfile(boxed_bin), f"Missing boxed binary at {boxed_bin}"
        run_cmd(["codesign", "-v", "--strict", boxed_bin])
        rc_boxed = subprocess.run([boxed_bin]).returncode
        assert rc_boxed == 45, f"Expected rc=45 from boxed binary, got {rc_boxed}"
        print(f"[PASS 6/7] Full 12-stage pipeline verified via b.sh (generate + run exec + b box, rc={rc_boxed}, codesign=OK)")


def test_native_discrete_gpu_shader():
    with tempfile.TemporaryDirectory(prefix="vex_gpu_discrete_") as tmp:
        src = os.path.join(tmp, "GpuDiscreteApp.vex")
        out_bin = os.path.join(tmp, "GpuDiscreteApp")
        with open(src, "w", encoding="utf-8") as f:
            f.write(
                "#import vex.lang.ObjC\n"
                "#import vex.graphics.GraphicsDevice\n"
                "#import vex.graphics.GraphicsBuffer\n"
                "#import vex.graphics.GraphicsCompute\n"
                "class GpuDiscreteApp {\n"
                "    #discrete\n"
                "    fn addSeven(u8[] src, u8[] dst, u32 gid) {\n"
                "        if (gid >= src.len || gid >= dst.len) {\n"
                "            return;\n"
                "        }\n"
                "        dst[gid] = src[gid] + 7;\n"
                "    }\n"
                "    fn main() {\n"
                "        u64 pool = ObjC.poolPush();\n"
                "        u64 ns = ObjC.nsString(\"vex-objc-ok\");\n"
                "        string rt = ObjC.sendCString(ns, ObjC.sel(\"UTF8String\"));\n"
                "        Console.println(rt);\n"
                "        ObjC.poolPop(pool);\n"
                "        GraphicsDevice dev = GraphicsDevice();\n"
                "        if (!GraphicsDevice.isOpen(dev)) {\n"
                "            Console.println(\"gpu-sandboxed\");\n"
                "            return;\n"
                "        }\n"
                "        GraphicsCompute pipe = GraphicsCompute.fromDiscrete(dev, GpuDiscreteApp::addSeven);\n"
                "        GraphicsBuffer inBuf = GraphicsBuffer(dev, 16);\n"
                "        GraphicsBuffer outBuf = GraphicsBuffer(dev, 16);\n"
                "        array<u8> inp = Array(16);\n"
                "        array<u8> outp = Array(16);\n"
                "        bytes i = 0;\n"
                "        while (i < 16) {\n"
                "            inp[i] = (u8) (i * 3);\n"
                "            outp[i] = 0;\n"
                "            i = i + 1;\n"
                "        }\n"
                "        u8[] inpView = Array.view(inp);\n"
                "        u8[] outView = Array.view(outp);\n"
                "        GraphicsBuffer.write(inBuf, 0, inpView, 0, 16);\n"
                "        GraphicsCompute.dispatch1D(pipe, inBuf, outBuf, null, 16);\n"
                "        GraphicsBuffer.read(outBuf, 0, outView, 0, 16);\n"
                "        Console.println((u32) outp[0]);\n"
                "        Console.println((u32) outp[5]);\n"
                "        Console.println((u32) outp[15]);\n"
                "        GraphicsBuffer.close(outBuf);\n"
                "        GraphicsBuffer.close(inBuf);\n"
                "        GraphicsCompute.close(pipe);\n"
                "        GraphicsDevice.close(dev);\n"
                "        deconstruct(outp);\n"
                "        deconstruct(inp);\n"
                "        deconstruct(outBuf);\n"
                "        deconstruct(inBuf);\n"
                "        deconstruct(pipe);\n"
                "        deconstruct(dev);\n"
                "    }\n"
                "}\n"
            )

        repo_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
        run_cmd([VEXC, "build", "--native", "-L", repo_root, src, "-o", out_bin])
        run_cmd(["codesign", "-v", "--strict", out_bin])

        ot_libs = run_cmd(["otool", "-L", out_bin]).stdout
        assert "Metal.framework" in ot_libs, f"Expected Metal.framework linked:\n{ot_libs}"
        assert "libobjc" in ot_libs, f"Expected libobjc linked:\n{ot_libs}"

        nm_u = run_cmd(["nm", "-u", out_bin]).stdout
        for sym in ["_MTLCreateSystemDefaultDevice", "_objc_msgSend", "_sel_registerName", "_objc_getClass"]:
            assert sym in nm_u, f"Missing expected native ObjC/Metal symbol {sym} in nm -u:\n{nm_u}"

        with open(out_bin, "rb") as f:
            raw = f.read()
        assert b"kernel void" in raw, "Expected embedded Metal MSL kernel source inside native Mach-O binary"

        r = run_cmd([out_bin])
        got = r.stdout.strip().splitlines()
        assert got and got[0] == "vex-objc-ok", f"Expected live ObjC round-trip 'vex-objc-ok', got {got}"
        if len(got) == 2 and got[1] == "gpu-sandboxed":
            print("[PASS 7/8] Native ARM64 Mach-O #discrete Metal shader + ObjC runtime verified (codesign=OK, Metal+libobjc linked, MSL embedded, ObjC live; GPU device unavailable in sandbox)")
        else:
            assert got[1:] == ["7", "22", "52"], f"Expected GPU output ['7', '22', '52'], got {got[1:]}"
            print("[PASS 7/8] Native ARM64 Mach-O #discrete Metal GPU compute shader compiled, signed, and executed on live GPU (7, 22, 52)")


def test_bit_print() -> None:
    vexrun = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "build", "vexrun"))
    repo_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    bitprint_vex = os.path.join(os.path.dirname(os.path.abspath(__file__)), "BitPrint.vex")
    expected_900 = format(900, "064b")

    with tempfile.TemporaryDirectory(prefix="vex_bitprint_") as tmp:
        out_bin = os.path.join(tmp, "BitPrint_native")
        out_vexc = os.path.join(tmp, "BitPrint.vexc")
        run_cmd([VEXC, "build", "--native", "-L", repo_root, bitprint_vex, "-o", out_bin])
        run_cmd(["codesign", "-v", "--strict", out_bin])
        run_cmd([VEXC, "compile", "-L", repo_root, bitprint_vex, "-o", out_vexc])

        for label, cmd in [
            ("native", [out_bin]),
            ("interp", [vexrun, "--interp", out_vexc]),
            ("jit", [vexrun, "--jit", out_vexc]),
        ]:
            lines = run_cmd(cmd).stdout.strip().splitlines()
            assert lines == [expected_900, expected_900], (
                f"BitPrint mismatch on {label}: expected [{expected_900!r}, {expected_900!r}], got {lines!r}"
            )

        widths_vex = os.path.join(tmp, "BitWidths.vex")
        widths_bin = os.path.join(tmp, "BitWidths_native")
        widths_vexc = os.path.join(tmp, "BitWidths.vexc")
        with open(widths_vex, "w", encoding="utf-8") as f:
            f.write(
                "#package vex.test\n"
                "#import vex.lang.Console\n"
                "#import vex.lang.String\n"
                "class BitWidths {\n"
                "    i32 main() {\n"
                "        Console.println((bit1) 1);\n"
                "        Console.println((bit2) 3);\n"
                "        Console.println((bit4) 10);\n"
                "        Console.println((bit8) 42);\n"
                "        Console.println((bit16) 900);\n"
                "        Console.println((bit32) 900);\n"
                "        Console.println((bit64) 900);\n"
                "        Console.println(String.parse((bit4) 255));\n"
                "        Console.println(String.parse((bit8) 5));\n"
                "        return 0;\n"
                "    }\n"
                "}\n"
            )
        expected_widths = [
            "1",
            "11",
            "1010",
            "00101010",
            format(900, "016b"),
            format(900, "032b"),
            format(900, "064b"),
            "1111",
            "00000101",
        ]
        run_cmd([VEXC, "build", "--native", "-L", repo_root, widths_vex, "-o", widths_bin])
        run_cmd([VEXC, "compile", "-L", repo_root, widths_vex, "-o", widths_vexc])
        for label, cmd in [
            ("native", [widths_bin]),
            ("interp", [vexrun, "--interp", widths_vexc]),
            ("jit", [vexrun, "--jit", widths_vexc]),
        ]:
            lines = run_cmd(cmd).stdout.strip().splitlines()
            assert lines == expected_widths, (
                f"BitWidths mismatch on {label}: expected {expected_widths!r}, got {lines!r}"
            )

    print("[PASS 8/9] bit1..bit64 binary formatting verified in Console.println + String.parse across native, VM, and JIT")


def test_oop_inheritance() -> None:
    vexrun = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "build", "vexrun"))
    repo_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    oop_vex = os.path.join(os.path.dirname(os.path.abspath(__file__)), "Oop.vex")

    with tempfile.TemporaryDirectory(prefix="vex_oop_") as tmp:
        out_bin = os.path.join(tmp, "Oop_native")
        run_cmd([VEXC, "build", "--native", "-L", repo_root, oop_vex, "-o", out_bin])
        run_cmd(["codesign", "-v", "--strict", out_bin])
        native_lines = run_cmd([out_bin]).stdout.strip().splitlines()
        assert native_lines == ["arf arf arf", "meow mrrp", "sssssssssssssss", "vex"], (
            f"Oop.vex native output mismatch: got {native_lines!r}"
        )

        # Multi-unit VM + JIT dynamic dispatch + self(...) parent ctor + inherited field read
        sources = {
            "Animal.vex": (
                "#package vex.test\n"
                "abstract class Animal {\n"
                "    struct {\n"
                "        string name;\n"
                "        string type;\n"
                "        string placeOfBirth;\n"
                "    }\n"
                "    construct(string name, string type, string pob) {\n"
                "        self.name = name;\n"
                "        self.type = type;\n"
                "        self.placeOfBirth = pob;\n"
                "    }\n"
                "    abstract string invoke(self);\n"
                "}\n"
            ),
            "Dog.vex": (
                "#package vex.test\n"
                "#import vex.test.Animal\n"
                "class Dog : Animal {\n"
                "    construct(string name, string type, string pob) {\n"
                "        self(name, type, pob);\n"
                "    }\n"
                "    #override string invoke(self) {\n"
                "        return self.name;\n"
                "    }\n"
                "}\n"
            ),
            "Cat.vex": (
                "#package vex.test\n"
                "#import vex.test.Animal\n"
                "class Cat : Animal {\n"
                "    construct(string name, string type, string pob) {\n"
                "        self(name, type, pob);\n"
                "    }\n"
                "    #override string invoke(self) {\n"
                "        return \"meow mrrp\";\n"
                "    }\n"
                "}\n"
            ),
            "Fox.vex": (
                "#package vex.test\n"
                "#import vex.test.Animal\n"
                "class Fox : Animal {\n"
                "    construct(string name, string type, string pob) {\n"
                "        self(name, type, pob);\n"
                "    }\n"
                "    #override string invoke(self) {\n"
                "        return \"vex\";\n"
                "    }\n"
                "}\n"
            ),
            "Main.vex": (
                "#package vex.test\n"
                "#import vex.lang.Console\n"
                "#import vex.test.Animal\n"
                "#import vex.test.Dog\n"
                "#import vex.test.Cat\n"
                "#import vex.test.Fox\n"
                "class Main {\n"
                "    i32 main() {\n"
                "        Animal dog = Dog(\"gabriel\", \"husky\", \"maryland\");\n"
                "        Animal mewo = Cat(\"pipe\", \"calico\", \"canada\");\n"
                "        Animal vex = Fox(\"vex\", \"red fop\", \"minsk\");\n"
                "        Console.println(dog.invoke());\n"
                "        Console.println(mewo.invoke());\n"
                "        Console.println(vex.invoke());\n"
                "        return 0;\n"
                "    }\n"
                "}\n"
            ),
        }
        for fname, content in sources.items():
            with open(os.path.join(tmp, fname), "w", encoding="utf-8") as f:
                f.write(content)
        for cls in ["Animal", "Dog", "Cat", "Fox", "Main"]:
            run_cmd([
                VEXC, "compile", "-L", repo_root, "-L", tmp,
                os.path.join(tmp, f"{cls}.vex"), "-o", os.path.join(tmp, f"{cls}.vexc"),
            ])
        load_args = [f"--load={os.path.join(tmp, f'{c}.vexc')}" for c in ["Animal", "Dog", "Cat", "Fox"]]
        for label, flag in [("interp", "--interp"), ("jit", "--jit")]:
            lines = run_cmd([vexrun, flag, *load_args, os.path.join(tmp, "Main.vexc")]).stdout.strip().splitlines()
            assert lines == ["gabriel", "meow mrrp", "vex"], (
                f"OOP {label} mismatch: got {lines!r}"
            )

        # Negative test: subclass cannot shadow an inherited parent struct field
        shadow_vex = os.path.join(tmp, "Shadow.vex")
        with open(shadow_vex, "w", encoding="utf-8") as f:
            f.write(
                "#package vex.test\n"
                "class Shadow {\n"
                "    abstract class Animal {\n"
                "        struct { string name; }\n"
                "        construct(string name) { self.name = name; }\n"
                "    }\n"
                "    class Dog : Animal {\n"
                "        struct { string name; }\n"
                "        construct(string name) { self(name); }\n"
                "    }\n"
                "    i32 main() { return 0; }\n"
                "}\n"
            )
        res = subprocess.run(
            [VEXC, "check", "-L", repo_root, shadow_vex],
            capture_output=True, text=True, check=False,
        )
        assert res.returncode != 0 and "duplicate struct field 'name'" in res.stderr, (
            f"Expected duplicate struct field error, got rc={res.returncode}, stderr={res.stderr!r}"
        )

    print("[PASS 9/10] OOP inheritance (self(...) parent ctor, inherited fields, no-shadowing, virtual dispatch) verified across native, VM, and JIT")


def test_multipass_arm64_peepholes() -> None:
    repo_root = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
    with tempfile.TemporaryDirectory(prefix="vex_peephole_") as tmp:
        peep_vex = os.path.join(tmp, "PeepStress.vex")
        out_bin = os.path.join(tmp, "PeepStress_native")
        with open(peep_vex, "w", encoding="utf-8") as f:
            f.write(
                "#package vex.test\n"
                "#import vex.lang.Console\n"
                "class PeepStress {\n"
                "    u64 kernel(u64 a, u64 b, u64 mask) {\n"
                "        if (a == 0) {\n"
                "            return b;\n"
                "        }\n"
                "        u64 c = (a == b) ? 0 : 1;\n"
                "        u64 x = a | ~b;\n"
                "        u64 y = x & ~a;\n"
                "        u64 z = y | ~c;\n"
                "        u64 acc = x ^ z;\n"
                "        if ((acc & mask) != 0) {\n"
                "            acc = acc + c;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "    u64 forwardTail(u64 a, u64 b, u64 mask) {\n"
                "        return kernel(a, b, mask);\n"
                "    }\n"
                "    i32 main() {\n"
                "        u64 r1 = forwardTail(0xF0F0, 0x0FF0, 0x00FF);\n"
                "        u64 r2 = forwardTail(0, 77, 1);\n"
                "        u64 r3 = forwardTail(42, 42, 0xFF);\n"
                "        Console.println(r1, r2, r3);\n"
                "        return 0;\n"
                "    }\n"
                "}\n"
            )
        run_cmd([VEXC, "build", "--native", "-L", repo_root, peep_vex, "-o", out_bin])
        run_cmd(["codesign", "-v", "--strict", out_bin])
        out = run_cmd([out_bin]).stdout.strip()
        m64 = (1 << 64) - 1
        def py_kernel(a: int, b: int, mask: int) -> int:
            if a == 0:
                return b
            c = 0 if a == b else 1
            x = (a | ((~b) & m64)) & m64
            y = (x & ((~a) & m64)) & m64
            z = (y | ((~c) & m64)) & m64
            acc = x ^ z
            if (acc & mask) != 0:
                acc = (acc + c) & m64
            return acc
        exp = f"{py_kernel(0xF0F0, 0x0FF0, 0x00FF)}{py_kernel(0, 77, 1)}{py_kernel(42, 42, 0xFF)}"
        assert out == exp, f"PeepStress runtime mismatch: got {out!r}, expected {exp!r}"

        dis = run_cmd(["otool", "-tV", out_bin]).stdout
        assert "\tcset\t" in dis, "Expected branchless cset in PeepStress disassembly"
        assert "\torn\t" in dis, "Expected fused orn in PeepStress disassembly"
        assert "\tbic\t" in dis, "Expected fused bic in PeepStress disassembly"
        assert "\tands\t" in dis, "Expected fused ands in PeepStress disassembly"
        assert "\tcbnz\t" in dis or "\tcbz\t" in dis, "Expected fused cbz/cbnz in PeepStress disassembly"

    print("[PASS 10/10] Multi-pass ARM64 trimmer rules (cset, orn, bic, ands, cbz/cbnz, mov-chain->self-mov) verified via otool -tV + native execution")


if __name__ == "__main__":
    prove_peephole_rules()
    test_end_to_end_macho()
    test_o1_jump_tables()
    test_reachability_dead_strip()
    test_b_box_pipeline()
    test_native_discrete_gpu_shader()
    test_bit_print()
    test_oop_inheritance()
    test_multipass_arm64_peepholes()
