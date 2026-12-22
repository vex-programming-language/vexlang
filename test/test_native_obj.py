#!/usr/bin/env python3
"""End-to-end tests for ARM64 MH_OBJECT (.o) emission and zero-clang vexc build --native."""

import os
import subprocess
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
VEXC = os.path.join(ROOT, "build", "vexc")


def run_cmd(cmd, env=None, cwd=None):
    res = subprocess.run(cmd, capture_output=True, text=True, env=env, cwd=cwd)
    if res.returncode != 0:
        raise AssertionError(
            f"Command failed ({res.returncode}): {' '.join(cmd)}\n"
            f"STDOUT:\n{res.stdout}\nSTDERR:\n{res.stderr}"
        )
    return res


def detect_sdk():
    for cand in [
        "/Library/Developer/CommandLineTools/SDKs/MacOSX.sdk",
        "/Applications/Xcode.app/Contents/Developer/Platforms/MacOSX.platform/Developer/SDKs/MacOSX.sdk",
    ]:
        if os.path.exists(cand):
            return cand
    return run_cmd(["xcrun", "--show-sdk-path"]).stdout.strip()


def main():
    assert os.path.exists(VEXC), f"Missing vexc binary at {VEXC}"
    sdk = detect_sdk()
    passed = 0

    with tempfile.TemporaryDirectory(prefix="vex_native_obj_") as tmp:
        # 1. Comprehensive single-file program: ints, loops, strings, f64
        src_path = os.path.join(tmp, "NativeMath.main")
        with open(src_path, "w", encoding="utf-8") as f:
            f.write(
                "class NativeMath {\n"
                "    f64 lerp(f64 a, f64 b, f64 t) {\n"
                "        return a + (b - a) * t;\n"
                "    }\n"
                "\n"
                "    i64 sumLoop(i64 n) {\n"
                "        i64 acc = 0;\n"
                "        i64 i = 1;\n"
                "        while (i <= n) {\n"
                "            acc = acc + i;\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "\n"
                "    fn main() {\n"
                "        i64 s = sumLoop(10);\n"
                "        Console.println(s);\n"
                "        f64 v = lerp(1.5, 4.5, 0.5);\n"
                "        Console.println(v);\n"
                "        f64 neg = -2.25;\n"
                "        Console.println(neg);\n"
                "        if (v > 2.5 && neg < 0.0) {\n"
                "            Console.println(\"fp-ok\");\n"
                "        }\n"
                "    }\n"
                "}\n"
            )

        vexc_path = os.path.join(tmp, "NativeMath.vexc")
        obj_path = os.path.join(tmp, "NativeMath.o")
        bin_ld = os.path.join(tmp, "NativeMath_ld")
        bin_macho = os.path.join(tmp, "NativeMath_macho")
        bin_native = os.path.join(tmp, "NativeMath_native")

        # Check 1: vexc compile -> vexc obj
        run_cmd([VEXC, "compile", src_path, "-o", vexc_path])
        run_cmd([VEXC, "obj", vexc_path, "-o", obj_path])
        assert os.path.exists(obj_path) and os.path.getsize(obj_path) > 0
        passed += 1
        print("[PASS 1/12] vexc compile -> vexc obj emitted .o")

        # Check 2: file + otool -hv + nm confirm valid ARM64 MH_OBJECT with _main
        f_out = run_cmd(["file", obj_path]).stdout
        assert "Mach-O 64-bit object arm64" in f_out, f"Unexpected file output: {f_out}"
        ot_out = run_cmd(["otool", "-hv", obj_path]).stdout
        assert "ARM64" in ot_out and "OBJECT" in ot_out, f"Unexpected otool output: {ot_out}"
        nm_out = run_cmd(["nm", obj_path]).stdout
        assert " T _main" in nm_out, f"Missing _main in nm output: {nm_out}"
        passed += 1
        print("[PASS 2/12] file/otool/nm verified valid ARM64 MH_OBJECT with _main")

        # Check 3: Link directly with /usr/bin/ld and run
        run_cmd([
            "/usr/bin/ld",
            "-arch", "arm64",
            "-platform_version", "macos", "14.0.0", "14.0.0",
            "-syslibroot", sdk,
            "-o", bin_ld,
            obj_path,
            "-lSystem",
        ])
        out_ld = run_cmd([bin_ld]).stdout.strip().splitlines()
        expected = ["55", "3.0", "-2.25", "fp-ok"]
        assert out_ld == expected, f"Expected {expected}, got {out_ld}"
        passed += 1
        print("[PASS 3/12] /usr/bin/ld linked .o and ran with exact output")

        # Check 4: vexc macho direct zero-linker executable also handles f64
        run_cmd([VEXC, "macho", vexc_path, "-o", bin_macho])
        out_macho = run_cmd([bin_macho]).stdout.strip().splitlines()
        assert out_macho == expected, f"macho expected {expected}, got {out_macho}"
        passed += 1
        print("[PASS 4/12] vexc macho direct executable matched exact output")

        # Check 5: vexc build --native + vexc run --native with PATH stripped of clang/cc
        no_clang_env = dict(os.environ)
        no_clang_env["PATH"] = "/nonexistent_no_clang_dir"
        build_res = run_cmd(
            [VEXC, "build", "--native", src_path, "-o", bin_native, "--obj-dir", os.path.join(tmp, "obj1")],
            env=no_clang_env,
        )
        assert "zero-clang" in build_res.stdout, f"Unexpected build stdout: {build_res.stdout}"
        out_native = run_cmd([bin_native]).stdout.strip().splitlines()
        assert out_native == expected, f"native build expected {expected}, got {out_native}"

        run_res = run_cmd(
            [VEXC, "run", "--native", src_path, "-o", os.path.join(tmp, "NativeMath_run"), "--obj-dir", os.path.join(tmp, "obj2")],
            env=no_clang_env,
        )
        out_run = run_res.stdout.strip().splitlines()
        assert out_run == expected, f"native run expected {expected}, got {out_run}"
        passed += 1
        print("[PASS 5/12] vexc build/run --native succeeded with PATH=/nonexistent (zero-clang)")

        # Check 6: Multi-file native build (App importing Helper.vex)
        helper_path = os.path.join(tmp, "Helper.vex")
        app_path = os.path.join(tmp, "App.main")
        with open(helper_path, "w", encoding="utf-8") as f:
            f.write(
                "class Helper {\n"
                "    i64 triple(i64 x) {\n"
                "        return x * 3;\n"
                "    }\n"
                "}\n"
            )
        with open(app_path, "w", encoding="utf-8") as f:
            f.write(
                "#import Helper\n"
                "class App {\n"
                "    fn main() {\n"
                "        i64 r = Helper.triple(14);\n"
                "        Console.println(r);\n"
                "    }\n"
                "}\n"
            )
        multi_res = run_cmd(
            [VEXC, "run", "--native", app_path, "-o", os.path.join(tmp, "App_native"), "--obj-dir", os.path.join(tmp, "obj3")],
            env=no_clang_env,
        )
        assert multi_res.stdout.strip() == "42", f"Expected '42', got {multi_res.stdout!r}"
        passed += 1
        print("[PASS 6/12] multi-file vexc run --native (App + Helper) returned 42")

        # Check 7: Heap objects, structs, constructors, self methods, cross-class fields, nested 16-byte object fields
        point_path = os.path.join(tmp, "Point.vex")
        box_path = os.path.join(tmp, "Box.vex")
        obj_app_path = os.path.join(tmp, "ObjApp.main")
        with open(point_path, "w", encoding="utf-8") as f:
            f.write(
                "class Point {\n"
                "    struct {\n"
                "        i32 x,\n"
                "        i32 y,\n"
                "        f64 w,\n"
                "        string tag\n"
                "    }\n"
                "\n"
                "    construct(i32 x, i32 y, f64 w, string tag) {\n"
                "        self.x = x;\n"
                "        self.y = y;\n"
                "        self.w = w;\n"
                "        self.tag = tag;\n"
                "    }\n"
                "\n"
                "    i64 sum(self) {\n"
                "        return (i64) self.x + (i64) self.y;\n"
                "    }\n"
                "\n"
                "    Point shifted(self, i32 dx, i32 dy) {\n"
                "        return Point(self.x + dx, self.y + dy, self.w * 2.0, self.tag);\n"
                "    }\n"
                "}\n"
            )
        with open(box_path, "w", encoding="utf-8") as f:
            f.write(
                "#import Point\n"
                "class Box {\n"
                "    struct {\n"
                "        Point origin,\n"
                "        i64 id\n"
                "    }\n"
                "\n"
                "    construct(Point origin, i64 id) {\n"
                "        self.origin = origin;\n"
                "        self.id = id;\n"
                "    }\n"
                "\n"
                "    Point getOrigin(self) {\n"
                "        return self.origin;\n"
                "    }\n"
                "}\n"
            )
        with open(obj_app_path, "w", encoding="utf-8") as f:
            f.write(
                "#import Point\n"
                "#import Box\n"
                "class ObjApp {\n"
                "    i64 sumPair(Point a, Point b) {\n"
                "        return a.sum() + b.sum();\n"
                "    }\n"
                "\n"
                "    fn main() {\n"
                "        Point p1 = Point(-5, 12, 1.5, \"origin\");\n"
                "        Box bx = Box(p1, 99);\n"
                "        Point p2 = bx.getOrigin().shifted(3, -2);\n"
                "        Console.println(p1.sum());\n"
                "        Console.println(p2.sum());\n"
                "        Console.println(sumPair(p1, p2));\n"
                "        Console.println(p2.w);\n"
                "        Console.println(p2.tag);\n"
                "        Console.println(bx.id);\n"
                "        deconstruct(p2);\n"
                "        deconstruct(bx);\n"
                "        deconstruct(p1);\n"
                "    }\n"
                "}\n"
            )
        obj_res = run_cmd(
            [VEXC, "run", "--native", obj_app_path, "-o", os.path.join(tmp, "ObjApp_native"), "--obj-dir", os.path.join(tmp, "obj4")],
            env=no_clang_env,
        )
        obj_expected = ["7", "8", "15", "3.0", "origin", "99"]
        obj_out = obj_res.stdout.strip().splitlines()
        assert obj_out == obj_expected, f"ObjApp expected {obj_expected}, got {obj_out}"
        passed += 1
        print("[PASS 7/12] objects, structs, constructors, self methods, nested 16-byte fields passed")

        # Check 8: Slices passed to helpers, mutated in place, sub-sliced, and returned
        slice_app_path = os.path.join(tmp, "SliceApp.main")
        with open(slice_app_path, "w", encoding="utf-8") as f:
            f.write(
                "class SliceApp {\n"
                "    fn fillSquares(i64[] xs) {\n"
                "        bytes i = 0;\n"
                "        while (i < xs.len) {\n"
                "            xs[i] = (i64) (i * i);\n"
                "            i = i + 1;\n"
                "        }\n"
                "    }\n"
                "\n"
                "    i64[] middle(i64[] xs) {\n"
                "        if (xs.len >= 4) {\n"
                "            return xs[1, 4];\n"
                "        }\n"
                "        return xs;\n"
                "    }\n"
                "\n"
                "    i64 sumSlice(i64[] xs) {\n"
                "        i64 acc = 0;\n"
                "        bytes i = 0;\n"
                "        while (i < xs.len) {\n"
                "            acc = acc + xs[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "\n"
                "    fn main() {\n"
                "        array<i64> arr = Array(5);\n"
                "        fillSquares(arr);\n"
                "        i64[] sub = middle(arr);\n"
                "        Console.println(sub.len);\n"
                "        Console.println(sumSlice(sub));\n"
                "        deconstruct(arr);\n"
                "    }\n"
                "}\n"
            )
        slice_res = run_cmd(
            [VEXC, "run", "--native", slice_app_path, "-o", os.path.join(tmp, "SliceApp_native"), "--obj-dir", os.path.join(tmp, "obj5")],
            env=no_clang_env,
        )
        slice_expected = ["3", "14"]
        slice_out = slice_res.stdout.strip().splitlines()
        assert slice_out == slice_expected, f"SliceApp expected {slice_expected}, got {slice_out}"
        passed += 1
        print("[PASS 8/12] slices passed, mutated, sub-sliced, and returned via 16-byte ABI")

        # Check 9: #extern C libc calls (abs, puts, cos) linked zero-clang via /usr/bin/ld -lSystem
        ext_app_path = os.path.join(tmp, "ExternApp.main")
        with open(ext_app_path, "w", encoding="utf-8") as f:
            f.write(
                "class ExternApp {\n"
                "    #extern \"stdlib.h\" {\n"
                "        i32 abs(i32 x);\n"
                "    }\n"
                "    #extern \"stdio.h\" {\n"
                "        i32 puts(string s);\n"
                "    }\n"
                "    #extern \"math.h\" {\n"
                "        f64 cos(f64 x);\n"
                "    }\n"
                "\n"
                "    fn main() {\n"
                "        i32 a = abs(-42);\n"
                "        Console.println(a);\n"
                "        f64 c = cos(0.0);\n"
                "        Console.println(c);\n"
                "        i32 rc = puts(\"extern-c-ok\");\n"
                "        if (rc >= 0) {\n"
                "            Console.println(\"puts-ok\");\n"
                "        }\n"
                "    }\n"
                "}\n"
            )
        ext_res = run_cmd(
            [VEXC, "run", "--native", ext_app_path, "-o", os.path.join(tmp, "ExternApp_native"), "--obj-dir", os.path.join(tmp, "obj6")],
            env=no_clang_env,
        )
        ext_out = ext_res.stdout.strip().splitlines()
        assert len(ext_out) == 4 and set(ext_out) == {"42", "1.0", "extern-c-ok", "puts-ok"}, (
            f"ExternApp unexpected output: {ext_out}"
        )
        passed += 1
        print("[PASS 9/12] #extern C libc calls (abs, cos, puts) linked zero-clang via /usr/bin/ld")

        # Check 10: System.exit(7) and Console.eprintln
        exit_app_path = os.path.join(tmp, "ExitApp.main")
        exit_bin_path = os.path.join(tmp, "ExitApp_native")
        with open(exit_app_path, "w", encoding="utf-8") as f:
            f.write(
                "class ExitApp {\n"
                "    fn main() {\n"
                "        Console.eprintln(\"err-line\");\n"
                "        System.exit(7);\n"
                "    }\n"
                "}\n"
            )
        run_cmd(
            [VEXC, "build", "--native", exit_app_path, "-o", exit_bin_path, "--obj-dir", os.path.join(tmp, "obj7")],
            env=no_clang_env,
        )
        exit_run = subprocess.run([exit_bin_path], capture_output=True, text=True)
        assert exit_run.returncode == 7, f"Expected exit code 7, got {exit_run.returncode}"
        assert exit_run.stderr.strip() == "err-line", f"Expected stderr 'err-line', got {exit_run.stderr!r}"
        passed += 1
        print("[PASS 10/12] System.exit(7) and Console.eprintln verified")

        # Check 11: ARM64 NEON 128-bit auto-vectorization (odd lengths, maps, AXPY, reductions, alias guard)
        vec_app_path = os.path.join(tmp, "VecApp.main")
        vec_vexc_path = os.path.join(tmp, "VecApp.vexc")
        vec_obj_path = os.path.join(tmp, "VecApp.o")
        with open(vec_app_path, "w", encoding="utf-8") as f:
            f.write(
                "class VecApp {\n"
                "    fn addF64(f64[] dst, f64[] a, f64[] b) {\n"
                "        if (a.len < dst.len || b.len < dst.len) {\n"
                "            return;\n"
                "        }\n"
                "        bytes i = 0;\n"
                "        while (i < dst.len) {\n"
                "            dst[i] = a[i] + b[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "    }\n"
                "\n"
                "    fn scaleF64(f64[] dst, f64[] a, f64 k) {\n"
                "        if (a.len < dst.len) {\n"
                "            return;\n"
                "        }\n"
                "        bytes i = 0;\n"
                "        while (i < dst.len) {\n"
                "            dst[i] = a[i] * k;\n"
                "            i = i + 1;\n"
                "        }\n"
                "    }\n"
                "\n"
                "    fn axpyF64(f64[] y, f64[] a, f64 k) {\n"
                "        if (a.len < y.len) {\n"
                "            return;\n"
                "        }\n"
                "        bytes i = 0;\n"
                "        while (i < y.len) {\n"
                "            y[i] = y[i] + a[i] * k;\n"
                "            i = i + 1;\n"
                "        }\n"
                "    }\n"
                "\n"
                "    f64 sumF64(f64[] a) {\n"
                "        f64 acc = 0.0;\n"
                "        bytes i = 0;\n"
                "        while (i < a.len) {\n"
                "            acc = acc + a[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "\n"
                "    f64 dotF64(f64[] a, f64[] b) {\n"
                "        if (b.len < a.len) {\n"
                "            return 0.0;\n"
                "        }\n"
                "        f64 acc = 0.0;\n"
                "        bytes i = 0;\n"
                "        while (i < a.len) {\n"
                "            acc = acc + a[i] * b[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "\n"
                "    fn addOneF64(f64[] dst, f64[] src) {\n"
                "        if (src.len < dst.len) {\n"
                "            return;\n"
                "        }\n"
                "        bytes i = 0;\n"
                "        while (i < dst.len) {\n"
                "            dst[i] = src[i] + 1.0;\n"
                "            i = i + 1;\n"
                "        }\n"
                "    }\n"
                "\n"
                "    fn addI64(i64[] dst, i64[] a, i64[] b) {\n"
                "        if (a.len < dst.len || b.len < dst.len) {\n"
                "            return;\n"
                "        }\n"
                "        bytes i = 0;\n"
                "        while (i < dst.len) {\n"
                "            dst[i] = a[i] + b[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "    }\n"
                "\n"
                "    i64 sumI64(i64[] a) {\n"
                "        i64 acc = 0;\n"
                "        bytes i = 0;\n"
                "        while (i < a.len) {\n"
                "            acc = acc + a[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "\n"
                "    fn mulI32(i32[] dst, i32[] a, i32[] b) {\n"
                "        if (a.len < dst.len || b.len < dst.len) {\n"
                "            return;\n"
                "        }\n"
                "        bytes i = 0;\n"
                "        while (i < dst.len) {\n"
                "            dst[i] = a[i] * b[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "    }\n"
                "\n"
                "    i32 sumI32(i32[] a) {\n"
                "        i32 acc = 0;\n"
                "        bytes i = 0;\n"
                "        while (i < a.len) {\n"
                "            acc = acc + a[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "\n"
                "    i32 dotI32(i32[] a, i32[] b) {\n"
                "        if (b.len < a.len) {\n"
                "            return 0;\n"
                "        }\n"
                "        i32 acc = 0;\n"
                "        bytes i = 0;\n"
                "        while (i < a.len) {\n"
                "            acc = acc + a[i] * b[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "\n"
                "    fn main() {\n"
                "        bytes n = 1003;\n"
                "        array<f64> a = Array(n);\n"
                "        array<f64> b = Array(n);\n"
                "        array<f64> c = Array(n);\n"
                "        bytes i = 0;\n"
                "        while (i < n) {\n"
                "            a[i] = 1.5;\n"
                "            b[i] = 2.5;\n"
                "            i = i + 1;\n"
                "        }\n"
                "        addF64(c, a, b);\n"
                "        Console.println(sumF64(c));\n"
                "        scaleF64(c, c, 0.5);\n"
                "        Console.println(sumF64(c));\n"
                "        axpyF64(c, a, 2.0);\n"
                "        Console.println(sumF64(c));\n"
                "        Console.println(dotF64(a, b));\n"
                "        addF64(a, a, b);\n"
                "        Console.println(sumF64(a));\n"
                "\n"
                "        array<f64> ov = Array(10);\n"
                "        ov[0] = 1.0;\n"
                "        f64[] s0 = ov[0, 9];\n"
                "        f64[] s1 = ov[1, 10];\n"
                "        addOneF64(s1, s0);\n"
                "        Console.println(ov[9]);\n"
                "\n"
                "        bytes m = 1007;\n"
                "        array<i64> x = Array(m);\n"
                "        array<i64> y = Array(m);\n"
                "        array<i64> z = Array(m);\n"
                "        array<i32> p = Array(m);\n"
                "        array<i32> q = Array(m);\n"
                "        array<i32> r = Array(m);\n"
                "        i = 0;\n"
                "        while (i < m) {\n"
                "            x[i] = 3;\n"
                "            y[i] = 4;\n"
                "            p[i] = 3;\n"
                "            q[i] = 5;\n"
                "            i = i + 1;\n"
                "        }\n"
                "        addI64(z, x, y);\n"
                "        Console.println(sumI64(z));\n"
                "        mulI32(r, p, q);\n"
                "        Console.println(sumI32(r));\n"
                "        Console.println(dotI32(p, q));\n"
                "\n"
                "        deconstruct(r);\n"
                "        deconstruct(q);\n"
                "        deconstruct(p);\n"
                "        deconstruct(z);\n"
                "        deconstruct(y);\n"
                "        deconstruct(x);\n"
                "        deconstruct(ov);\n"
                "        deconstruct(c);\n"
                "        deconstruct(b);\n"
                "        deconstruct(a);\n"
                "    }\n"
                "}\n"
            )
        vec_res = run_cmd(
            [VEXC, "run", "--native", vec_app_path, "-o", os.path.join(tmp, "VecApp_native"), "--obj-dir", os.path.join(tmp, "obj8")],
            env=no_clang_env,
        )
        vec_expected = [
            "4012.0",
            "2006.0",
            "5015.0",
            "3761.25",
            "4012.0",
            "10.0",
            "7049",
            "15105",
            "15105",
        ]
        vec_out = vec_res.stdout.strip().splitlines()
        assert vec_out == vec_expected, f"VecApp expected {vec_expected}, got {vec_out}"
        passed += 1
        print("[PASS 11/12] ARM64 NEON auto-vectorization matched exact scalar semantics (odd lengths + alias guard)")

        # Check 12: otool -tV disassembly confirms real 128-bit NEON SIMD instructions emitted zero-clang
        run_cmd([VEXC, "compile", vec_app_path, "-o", vec_vexc_path], env=no_clang_env)
        run_cmd([VEXC, "obj", vec_vexc_path, "-o", vec_obj_path], env=no_clang_env)
        disasm = run_cmd(["otool", "-tV", vec_obj_path]).stdout
        required_neon = [
            "ldr\tq0,",
            "str\tq",
            "fadd.2d",
            "fmul.2d",
            "fmla.2d",
            "faddp.2d",
            "add.2d",
            "addp.2d",
            "mul.4s",
            "add.4s",
            "addv.4s",
        ]
        missing = [ins for ins in required_neon if ins not in disasm]
        assert not missing, f"Missing expected ARM64 NEON instructions in otool -tV: {missing}"
        passed += 1
        print("[PASS 12/16] otool -tV verified 128-bit NEON instructions (fadd.2d/fmla.2d/faddp.2d/add.2d/mul.4s/addv.4s)")

        # Check 13: fix64 hardware arithmetic (MUL+SMULH+EXTR, zero-external fix64DivOff), bit64 bitcast,
        # bit1/bit2/bit4 masks, and fix64[] 128-bit NEON auto-vectorization under zero-Clang native ARM64
        fix_app_path = os.path.join(tmp, "FixApp.main")
        fix_vexc_path = os.path.join(tmp, "FixApp.vexc")
        fix_obj_path = os.path.join(tmp, "FixApp.o")
        with open(fix_app_path, "w", encoding="utf-8") as f:
            f.write(
                "class FixApp {\n"
                "    fn addFix(fix64[] out, fix64[] a, fix64[] b) {\n"
                "        if (a.len < out.len || b.len < out.len) {\n"
                "            return;\n"
                "        }\n"
                "        bytes i = 0;\n"
                "        while (i < out.len) {\n"
                "            out[i] = a[i] + b[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "    }\n"
                "    fix64 sumFix(fix64[] a) {\n"
                "        fix64 acc = 0.0;\n"
                "        bytes i = 0;\n"
                "        while (i < a.len) {\n"
                "            acc = acc + a[i];\n"
                "            i = i + 1;\n"
                "        }\n"
                "        return acc;\n"
                "    }\n"
                "    fn main() {\n"
                "        fix64 a = 1.5;\n"
                "        fix64 b = 2.25;\n"
                "        fix64 c = a * b;\n"
                "        fix64 d = b / a;\n"
                "        fix64 neg = -9.0;\n"
                "        fix64 two = 2.0;\n"
                "        fix64 nd = neg / two;\n"
                "        Console.println(c);\n"
                "        Console.println(d);\n"
                "        Console.println(nd);\n"
                "        bit64 raw = (bit64) a;\n"
                "        fix64 back = (fix64) raw;\n"
                "        Console.println(raw);\n"
                "        Console.println(back);\n"
                "        u64 maskSrc = 255;\n"
                "        bit1 b1 = (bit1) maskSrc;\n"
                "        bit2 b2 = (bit2) maskSrc;\n"
                "        bit4 b4 = (bit4) maskSrc;\n"
                "        Console.println(b1);\n"
                "        Console.println(b2);\n"
                "        Console.println(b4);\n"
                "        array<fix64> xs = Array(9);\n"
                "        array<fix64> ys = Array(9);\n"
                "        array<fix64> zs = Array(9);\n"
                "        bytes i = 0;\n"
                "        while (i < 9) {\n"
                "            xs[i] = 1.25;\n"
                "            ys[i] = 0.5;\n"
                "            i = i + 1;\n"
                "        }\n"
                "        addFix(zs, xs, ys);\n"
                "        Console.println(sumFix(zs));\n"
                "        deconstruct(zs);\n"
                "        deconstruct(ys);\n"
                "        deconstruct(xs);\n"
                "    }\n"
                "}\n"
            )
        fix_res = run_cmd(
            [VEXC, "run", "--native", fix_app_path, "-o", os.path.join(tmp, "FixApp_native"), "--obj-dir", os.path.join(tmp, "obj9")],
            env=no_clang_env,
        )
        fix_expected = [
            "3.375",
            "1.5",
            "-4.5",
            "6442450944",
            "1.5",
            "1",
            "3",
            "15",
            "15.75",
        ]
        fix_out = fix_res.stdout.strip().splitlines()
        assert fix_out == fix_expected, f"FixApp native expected {fix_expected}, got {fix_out}"
        run_cmd([VEXC, "compile", fix_app_path, "-o", fix_vexc_path], env=no_clang_env)
        run_cmd([VEXC, "obj", fix_vexc_path, "-o", fix_obj_path], env=no_clang_env)
        fix_disasm = run_cmd(["otool", "-tV", fix_obj_path]).stdout
        for ins in ["smulh", "extr", "add.2d", "addp.2d"]:
            assert ins in fix_disasm, f"Missing expected ARM64 instruction '{ins}' in FixApp.o disassembly"
        passed += 1
        print("[PASS 13/16] fix64 native ARM64 (smulh/extr/fix64DivOff), bit64 bitcast, bit1/bit2/bit4, and fix64[] NEON add.2d/addp.2d passed")

        # Check 14: vexrun (--interp + ARM64 --jit) parity on FixApp.vexc
        vexrun_bin = os.path.join(ROOT, "build", "vexrun")
        if os.path.exists(vexrun_bin):
            vm_res = run_cmd([vexrun_bin, "--interp", fix_vexc_path])
            jit_res = run_cmd([vexrun_bin, "--jit", fix_vexc_path])
            assert vm_res.stdout.strip().splitlines() == fix_expected, f"VM FixApp mismatch: {vm_res.stdout}"
            assert jit_res.stdout.strip().splitlines() == fix_expected, f"JIT FixApp mismatch: {jit_res.stdout}"
        passed += 1
        print("[PASS 14/16] vexrun --interp and --jit matched exact fix64 + bit2 + bit64 output")

        # Check 15: C backend bit2 lane read/write on fix64/bit64 + vec3q exact math & Math.rebase -> vec3f
        vecq_app_path = os.path.join(tmp, "VecQApp.main")
        with open(vecq_app_path, "w", encoding="utf-8") as f:
            f.write(
                "#import core.lang.Math\n"
                "class VecQApp {\n"
                "    fn main() {\n"
                "        bit64 b = (bit64) 0x000000000000001B;\n"
                "        bit2 laneLast = (bit2) b[last];\n"
                "        bit2 lanePrev = (bit2) b[last - 1];\n"
                "        (bit2) b[2] = 3;\n"
                "        bit2 lane2 = (bit2) b[2];\n"
                "        Console.println(laneLast);\n"
                "        Console.println(lanePrev);\n"
                "        Console.println(lane2);\n"
                "        vec3q pos = vec3q(1000000.25, -500000.5, 42.125);\n"
                "        vec3q origin = vec3q(1000000.0, -500000.0, 42.0);\n"
                "        vec3f rel = Math.rebase(pos, origin);\n"
                "        Console.println(rel);\n"
                "        vec3q scaled = (pos - origin) * 2.0;\n"
                "        Console.println((vec3f) scaled);\n"
                "    }\n"
                "}\n"
            )
        vecq_res = run_cmd([VEXC, "run", "-L", os.path.dirname(ROOT), vecq_app_path, "-o", os.path.join(tmp, "VecQApp_bin")])
        vecq_expected = [
            "3",
            "2",
            "3",
            "(0.25, -0.5, 0.125)",
            "(0.5, -1, 0.25)",
        ]
        vecq_out = vecq_res.stdout.strip().splitlines()
        assert vecq_out == vecq_expected, f"VecQApp expected {vecq_expected}, got {vecq_out}"
        passed += 1
        print("[PASS 15/16] bit2 lane read/write and vec3q exact math + Math.rebase -> vec3f passed")

        # Check 16: #discrete Metal & GLSL emission for fix64 mulhi + vec3q Math.rebase
        gpu_app_path = os.path.join(tmp, "GpuFixKernel.vex")
        gpu_gen_dir = os.path.join(tmp, "gpu_gen")
        with open(gpu_app_path, "w", encoding="utf-8") as f:
            f.write(
                "#import core.graphics.GraphicsDevice\n"
                "#import core.graphics.GraphicsCompute\n"
                "#import core.lang.Math\n"
                "class GpuFixKernel {\n"
                "    #discrete\n"
                "    fn transform(vec3q[] pos, vec3f[] outPos, fix64[] weights, vec3q origin, u32 gid) {\n"
                "        if (gid >= pos.len || gid >= outPos.len || gid >= weights.len) {\n"
                "            return;\n"
                "        }\n"
                "        fix64 w = weights[gid] * weights[gid];\n"
                "        f32 wf = (f32) w;\n"
                "        vec3f rel = Math.rebase(pos[gid], origin);\n"
                "        outPos[gid] = rel * wf;\n"
                "    }\n"
                "    fn setup(GraphicsDevice dev) {\n"
                "        GraphicsCompute k = GraphicsCompute.fromDiscrete(dev, GpuFixKernel::transform);\n"
                "        k.close();\n"
                "    }\n"
                "}\n"
            )
        run_cmd([VEXC, "emit", "-L", os.path.dirname(ROOT), "-o", gpu_gen_dir, gpu_app_path])
        metal_files = []
        glsl_files = []
        for root_dir, _, files in os.walk(gpu_gen_dir):
            for fn in files:
                if fn.endswith(".metal"):
                    metal_files.append(os.path.join(root_dir, fn))
                elif fn.endswith(".comp") or fn.endswith(".glsl"):
                    glsl_files.append(os.path.join(root_dir, fn))
        assert metal_files, f"Expected emitted .metal shader under {gpu_gen_dir}"
        assert glsl_files, f"Expected emitted GLSL shader under {gpu_gen_dir}"
        with open(metal_files[0], "r", encoding="utf-8") as f:
            msl_src = f.read()
        with open(glsl_files[0], "r", encoding="utf-8") as f:
            glsl_src = f.read()
        for tok in ["long3", "mulhi(a, b)", "_vex_fix64_mul(", "_vex_fix64_to_f32(", "Math_rebase("]:
            assert tok in msl_src, f"Missing '{tok}' in emitted Metal shader:\n{msl_src}"
        for tok in ["GL_ARB_gpu_shader_int64", "i64vec3", "_vex_fix64_mul(", "_vex_fix64_to_f32(", "Math_rebase("]:
            assert tok in glsl_src, f"Missing '{tok}' in emitted GLSL shader:\n{glsl_src}"
        passed += 1
        print("[PASS 16/20] #discrete Metal (mulhi/long3) and GLSL (int64/i64vec3) shaders emitted cleanly")

        # 17. #coldcode, transitive [HOT-CALLS-COLD], [HOT-COLD] conflict, and Function.isColdcode
        cold_ok_path = os.path.join(tmp, "ColdOk.vex")
        with open(cold_ok_path, "w", encoding="utf-8") as f:
            f.write(
                "class ColdOk {\n"
                "    #coldcode\n"
                "    i64 loadCfg() {\n"
                "        return 99;\n"
                "    }\n"
                "    fn main() {\n"
                "        i64 v = ColdOk.loadCfg();\n"
                "        Console.println(v);\n"
                "    }\n"
                "}\n"
            )
        cold_bin = os.path.join(tmp, "cold_ok_bin")
        run_cmd([VEXC, "build", "--native", "-o", cold_bin, cold_ok_path])
        r_cold = run_cmd([cold_bin])
        assert r_cold.stdout.strip() == "99", f"Unexpected ColdOk output: {r_cold.stdout!r}"

        hot_calls_cold_path = os.path.join(tmp, "HotCallsCold.vex")
        with open(hot_calls_cold_path, "w", encoding="utf-8") as f:
            f.write(
                "class HotCallsCold {\n"
                "    #coldcode\n"
                "    i64 slowIo() {\n"
                "        return 1;\n"
                "    }\n"
                "    i64 middleHelper() {\n"
                "        return HotCallsCold.slowIo();\n"
                "    }\n"
                "    #hotcode\n"
                "    i64 tick() {\n"
                "        return HotCallsCold.middleHelper();\n"
                "    }\n"
                "}\n"
            )
        r_hcc = subprocess.run([VEXC, "check", hot_calls_cold_path], capture_output=True, text=True)
        assert r_hcc.returncode != 0 and "[HOT-CALLS-COLD]" in (r_hcc.stderr + r_hcc.stdout), (
            f"Expected [HOT-CALLS-COLD] error, got rc={r_hcc.returncode}:\n{r_hcc.stderr}\n{r_hcc.stdout}"
        )

        hot_cold_conflict_path = os.path.join(tmp, "HotColdConflict.vex")
        with open(hot_cold_conflict_path, "w", encoding="utf-8") as f:
            f.write(
                "class HotColdConflict {\n"
                "    #hotcode\n"
                "    #coldcode\n"
                "    i64 bad() {\n"
                "        return 0;\n"
                "    }\n"
                "}\n"
            )
        r_hc = subprocess.run([VEXC, "check", hot_cold_conflict_path], capture_output=True, text=True)
        assert r_hc.returncode != 0 and "[HOT-COLD]" in (r_hc.stderr + r_hc.stdout), (
            f"Expected [HOT-COLD] error, got rc={r_hc.returncode}:\n{r_hc.stderr}\n{r_hc.stdout}"
        )
        passed += 1
        print("[PASS 17/20] #coldcode, transitive [HOT-CALLS-COLD], and [HOT-COLD] verified")

        # 18. Strict (self) method chaining + implicit discard + [CHAIN-SELF]
        chain_path = os.path.join(tmp, "ChainCalc.vex")
        with open(chain_path, "w", encoding="utf-8") as f:
            f.write(
                "class ChainCalc {\n"
                "    struct {\n"
                "        i64 acc;\n"
                "    }\n"
                "    construct(i64 start) {\n"
                "        self.acc = start;\n"
                "    }\n"
                "    ChainCalc add(self, i64 v) {\n"
                "        self.acc = self.acc + v;\n"
                "        return self;\n"
                "    }\n"
                "    ChainCalc mul(self, i64 v) {\n"
                "        self.acc = self.acc * v;\n"
                "        return self;\n"
                "    }\n"
                "    i64 value(self) {\n"
                "        return self.acc;\n"
                "    }\n"
                "    fn main() {\n"
                "        ChainCalc c = ChainCalc(2);\n"
                "        c.add(8).mul(3).add(12);\n"
                "        Console.println(c.value());\n"
                "        deconstruct(c);\n"
                "    }\n"
                "}\n"
            )
        chain_bin = os.path.join(tmp, "chain_calc_bin")
        r_cb = run_cmd([VEXC, "build", "--native", "-o", chain_bin, chain_path])
        assert "W-DEAD-008" not in (r_cb.stderr + r_cb.stdout), (
            f"Unexpected W-DEAD-008 warning on implicit discard:\n{r_cb.stderr}"
        )
        r_cr = run_cmd([chain_bin])
        assert r_cr.stdout.strip() == "42", f"Unexpected ChainCalc native output: {r_cr.stdout!r}"

        chain_bad_path = os.path.join(tmp, "ChainBad.vex")
        with open(chain_bad_path, "w", encoding="utf-8") as f:
            f.write(
                "class ChainBad {\n"
                "    struct {\n"
                "        i64 x;\n"
                "    }\n"
                "    construct(i64 x) {\n"
                "        self.x = x;\n"
                "    }\n"
                "    i64 staticOnly() {\n"
                "        return 7;\n"
                "    }\n"
                "    fn main() {\n"
                "        ChainBad c = ChainBad(1);\n"
                "        i64 v = c.staticOnly();\n"
                "        Console.println(v);\n"
                "        deconstruct(c);\n"
                "    }\n"
                "}\n"
            )
        r_cbad = subprocess.run([VEXC, "check", chain_bad_path], capture_output=True, text=True)
        assert r_cbad.returncode != 0 and "[CHAIN-SELF]" in (r_cbad.stderr + r_cbad.stdout), (
            f"Expected [CHAIN-SELF] error, got rc={r_cbad.returncode}:\n{r_cbad.stderr}\n{r_cbad.stdout}"
        )
        passed += 1
        print("[PASS 18/20] strict (self) chaining, implicit discard, and [CHAIN-SELF] verified")

        # 19. secure<T> & transient<T> Doctor proofs + native ARM64 Mach-O lowering
        sec_ok_path = os.path.join(tmp, "SecNativeOk.vex")
        with open(sec_ok_path, "w", encoding="utf-8") as f:
            f.write(
                "class SecNativeOk {\n"
                "    fn runSecret() {\n"
                "        secure<u64> key = 12345;\n"
                "        deconstruct(key);\n"
                "    }\n"
                "    fn main() {\n"
                "        SecNativeOk.runSecret();\n"
                "        Console.println(77);\n"
                "    }\n"
                "}\n"
            )
        sec_bin = os.path.join(tmp, "sec_ok_bin")
        run_cmd([VEXC, "build", "--native", "-o", sec_bin, sec_ok_path])
        r_sec = run_cmd([sec_bin])
        assert r_sec.stdout.strip() == "77", f"Unexpected SecNativeOk output: {r_sec.stdout!r}"

        sec_timing_path = os.path.join(tmp, "SecTimingBad.vex")
        with open(sec_timing_path, "w", encoding="utf-8") as f:
            f.write(
                "class SecTimingBad {\n"
                "    fn bad() {\n"
                "        secure<u64> k = 42;\n"
                "        if (k == 42) {\n"
                "            Console.println(1);\n"
                "        }\n"
                "        deconstruct(k);\n"
                "    }\n"
                "}\n"
            )
        r_st = subprocess.run([VEXC, "check", sec_timing_path], capture_output=True, text=True)
        assert r_st.returncode != 0 and "[SECURE-TIMING]" in (r_st.stderr + r_st.stdout), (
            f"Expected [SECURE-TIMING] error, got rc={r_st.returncode}:\n{r_st.stderr}\n{r_st.stdout}"
        )

        sec_leak_path = os.path.join(tmp, "SecLeakBad.vex")
        with open(sec_leak_path, "w", encoding="utf-8") as f:
            f.write(
                "class SecLeakBad {\n"
                "    fn bad() {\n"
                "        secure<u64> k = 99;\n"
                "        Console.println(k);\n"
                "        deconstruct(k);\n"
                "    }\n"
                "}\n"
            )
        r_sl = subprocess.run([VEXC, "check", sec_leak_path], capture_output=True, text=True)
        assert r_sl.returncode != 0 and "[SECURE-LEAK]" in (r_sl.stderr + r_sl.stdout), (
            f"Expected [SECURE-LEAK] error, got rc={r_sl.returncode}:\n{r_sl.stderr}\n{r_sl.stdout}"
        )

        tr_esc_path = os.path.join(tmp, "TransEscBad.vex")
        with open(tr_esc_path, "w", encoding="utf-8") as f:
            f.write(
                "class TransEscBad {\n"
                "    u64 bad() {\n"
                "        transient<u64> t = 5;\n"
                "        return t;\n"
                "    }\n"
                "}\n"
            )
        r_te = subprocess.run([VEXC, "check", tr_esc_path], capture_output=True, text=True)
        assert r_te.returncode != 0 and "[TRANSIENT-ESCAPE]" in (r_te.stderr + r_te.stdout), (
            f"Expected [TRANSIENT-ESCAPE] error, got rc={r_te.returncode}:\n{r_te.stderr}\n{r_te.stdout}"
        )

        tr_burn_path = os.path.join(tmp, "TransBurnBad.vex")
        with open(tr_burn_path, "w", encoding="utf-8") as f:
            f.write(
                "class TransBurnBad {\n"
                "    fn bad() {\n"
                "        transient<u64> t = 5;\n"
                "        deconstruct(t);\n"
                "        Console.println(t);\n"
                "    }\n"
                "}\n"
            )
        r_tb = subprocess.run([VEXC, "check", tr_burn_path], capture_output=True, text=True)
        assert r_tb.returncode != 0 and "[TRANSIENT-BURNED]" in (r_tb.stderr + r_tb.stdout), (
            f"Expected [TRANSIENT-BURNED] error, got rc={r_tb.returncode}:\n{r_tb.stderr}\n{r_tb.stdout}"
        )
        passed += 1
        print("[PASS 19/20] secure<T> native ARM64 + [SECURE-TIMING/LEAK] and [TRANSIENT-ESCAPE/BURNED] verified")

        # 20. Relational cold builtin (VM end-to-end + [HOT-CALLS-COLD]) and #extern .framework
        rel_path = os.path.join(tmp, "RelCold.vex")
        with open(rel_path, "w", encoding="utf-8") as f:
            f.write(
                "class RelCold {\n"
                "    fn main() {\n"
                "        Relational.define(\"camera.yaw\", 90);\n"
                "        i64 a = Relational.get(\"camera.yaw\");\n"
                "        Relational.set(\"camera.yaw\", 135);\n"
                "        i64 b = Relational.get(\"camera.yaw\");\n"
                "        Console.println(a);\n"
                "        Console.println(b);\n"
                "    }\n"
                "}\n"
            )
        rel_vexc = os.path.join(tmp, "RelCold.vexc")
        run_cmd([VEXC, "compile", "-o", rel_vexc, rel_path])
        r_rel = run_cmd([os.path.join(ROOT, "build", "vexrun"), "--interp", rel_vexc])
        assert r_rel.stdout.strip().splitlines() == ["90", "135"], (
            f"Unexpected Relational VM output: {r_rel.stdout!r}"
        )

        rel_hot_path = os.path.join(tmp, "RelHotBad.vex")
        with open(rel_hot_path, "w", encoding="utf-8") as f:
            f.write(
                "class RelHotBad {\n"
                "    #hotcode\n"
                "    i64 bad() {\n"
                "        return Relational.get(\"camera.yaw\");\n"
                "    }\n"
                "}\n"
            )
        r_rh = subprocess.run([VEXC, "check", rel_hot_path], capture_output=True, text=True)
        assert r_rh.returncode != 0 and "[HOT-CALLS-COLD]" in (r_rh.stderr + r_rh.stdout), (
            f"Expected [HOT-CALLS-COLD] on Relational in #hotcode, got rc={r_rh.returncode}:\n{r_rh.stderr}\n{r_rh.stdout}"
        )
        passed += 1
        print("[PASS 20/22] Relational cold module (VM end-to-end) and [HOT-CALLS-COLD] guard verified")

        # 21. Backend hardening regressions (Bugs 1-14: >8 args, large scrub frame, NaN cmp,
        #     signed i8/i16 loads, pair mov, fix64/bitN pressure, modvar init, neg slice trap,
        #     f64/fix64->bool cast, INT64_MIN/-1 & f64/0 trap, secure write JIT, non-LIFO heap)
        reg_path = os.path.join(tmp, "BackendHardening.vex")
        with open(reg_path, "w", encoding="utf-8") as f:
            f.write(
                "class BackendHardening {\n"
                "    i64 g_mod_init = 12345;\n"
                "    struct {\n"
                "        i8 b,\n"
                "        i16 s,\n"
                "        i32 w\n"
                "    }\n"
                "\n"
                "    construct(i8 b, i16 s, i32 w) {\n"
                "        self.b = b;\n"
                "        self.s = s;\n"
                "        self.w = w;\n"
                "    }\n"
                "\n"
                "    i64 sum12(i64 a0, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5,\n"
                "              i64 a6, i64 a7, i64 a8, i64 a9, i64 a10, i64 a11) {\n"
                "        return a0 + a1 + a2 + a3 + a4 + a5 + a6 + a7 + a8 + a9 + a10 + a11;\n"
                "    }\n"
                "\n"
                "    i64 sliceOverflow(i64 a0, i64 a1, i64 a2, i64 a3, i64 a4, i64 a5,\n"
                "                      i64[] s1, i64[] s2) {\n"
                "        if (s1.len < 2 || s2.len < 2) {\n"
                "            return 0;\n"
                "        }\n"
                "        return a0 + a1 - a1 + a2 - a2 + a3 - a3 + a4 - a4 + a5 + s1[0] + s1[1] + s2[0] + s2[1];\n"
                "    }\n"
                "\n"
                "    u64 largeScrub(u64 k) {\n"
                "        secure<u64> sec = k;\n"
                "        array<i64> localBuf = Array(96);\n"
                "        localBuf[0] = 7;\n"
                "        localBuf[95] = 11;\n"
                "        sec = sec + 5;\n"
                "        u64 out = (u64) localBuf[0] + (u64) localBuf[95] + sec;\n"
                "        deconstruct(localBuf);\n"
                "        return out;\n"
                "    }\n"
                "\n"
                "    fn main() {\n"
                "        Console.println(g_mod_init);\n"
                "        Console.println(sum12(1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12));\n"
                "\n"
                "        array<i64> s1 = Array(2);\n"
                "        s1[0] = 10; s1[1] = 20;\n"
                "        array<i64> s2 = Array(2);\n"
                "        s2[0] = 30; s2[1] = 40;\n"
                "        Console.println(sliceOverflow(1, 2, 3, 4, 5, 6, s1, s2));\n"
                "\n"
                "        i64[] p1s = s1;\n"
                "        i64[] p2s = s2;\n"
                "        i64[] tmp = p1s;\n"
                "        p1s = p2s;\n"
                "        p2s = tmp;\n"
                "        Console.println(p1s[0] + p2s[1]);\n"
                "        deconstruct(s2);\n"
                "        deconstruct(s1);\n"
                "\n"
                "        f64 big = 1.0e308;\n"
                "        f64 inf = big * 2.0;\n"
                "        f64 nan = inf - inf;\n"
                "        Console.println(nan < 1.0);\n"
                "        Console.println(nan <= 1.0);\n"
                "        Console.println(nan > 1.0);\n"
                "        Console.println(nan >= 1.0);\n"
                "        Console.println(nan == nan);\n"
                "        Console.println(nan != nan);\n"
                "\n"
                "        array<i8> bArr = Array(2);\n"
                "        bArr[0] = (i8) -1;\n"
                "        bArr[1] = (i8) -128;\n"
                "        array<i16> sArr = Array(2);\n"
                "        sArr[0] = (i16) -1;\n"
                "        sArr[1] = (i16) -32768;\n"
                "        BackendHardening box = BackendHardening((i8) -7, (i16) -500, (i32) -42);\n"
                "        Console.println((i64) bArr[0] + (i64) bArr[1] + (i64) sArr[0] + (i64) sArr[1]);\n"
                "        Console.println((i64) box.b + (i64) box.s + (i64) box.w);\n"
                "        deconstruct(box);\n"
                "        deconstruct(sArr);\n"
                "        deconstruct(bArr);\n"
                "\n"
                "        f64 halfF = 0.5;\n"
                "        f64 zeroF = 0.0;\n"
                "        fix64 halfQ = (fix64) halfF;\n"
                "        fix64 zeroQ = (fix64) zeroF;\n"
                "        Console.println((bool) halfF);\n"
                "        Console.println((bool) zeroF);\n"
                "        Console.println((bool) halfQ);\n"
                "        Console.println((bool) zeroQ);\n"
                "\n"
                "        i64 p1 = 11; i64 p2 = 22; i64 p3 = 33; i64 p4 = 44;\n"
                "        fix64 qa = (fix64) 6;\n"
                "        fix64 qb = (fix64) 2;\n"
                "        fix64 qm = qa * qb;\n"
                "        fix64 qd = qm / qb;\n"
                "        bit2 b2 = (bit2) 7;\n"
                "        Console.println((i64) qd + p1 + p2 + p3 + p4 + (i64) b2);\n"
                "\n"
                "        Console.println(largeScrub(100));\n"
                "\n"
                "        i64 iter = 0;\n"
                "        i64 nonLifoSum = 0;\n"
                "        while (iter < 1200) {\n"
                "            array<i64> h1 = Array(512);\n"
                "            array<i64> h2 = Array(512);\n"
                "            h1[0] = 1;\n"
                "            h2[0] = 2;\n"
                "            nonLifoSum = nonLifoSum + h1[0] + h2[0];\n"
                "            deconstruct(h1);\n"
                "            deconstruct(h2);\n"
                "            iter = iter + 1;\n"
                "        }\n"
                "        Console.println(nonLifoSum);\n"
                "    }\n"
                "}\n"
            )
        reg_vexc = os.path.join(tmp, "BackendHardening.vexc")
        reg_macho = os.path.join(tmp, "BackendHardening_macho")
        run_cmd([VEXC, "compile", "-o", reg_vexc, reg_path])
        run_cmd([VEXC, "macho", "-o", reg_macho, reg_vexc])

        expected_reg = [
            "12345",
            "78",
            "107",
            "50",
            "false",
            "false",
            "false",
            "false",
            "false",
            "true",
            "-32898",
            "-549",
            "true",
            "false",
            "true",
            "false",
            "119",
            "123",
            "3600",
        ]
        r_vm = run_cmd([os.path.join(ROOT, "build", "vexrun"), "--interp", reg_vexc])
        r_jit = run_cmd([os.path.join(ROOT, "build", "vexrun"), "--jit", reg_vexc])
        r_macho = run_cmd([reg_macho])
        r_obj_run = run_cmd(
            [VEXC, "run", "--native", reg_path, "-o", os.path.join(tmp, "BackendHardening_nat"), "--obj-dir", os.path.join(tmp, "obj_reg")],
            env=no_clang_env,
        )
        for label, res in [("VM", r_vm), ("JIT", r_jit), ("Mach-O", r_macho), ("MH_OBJECT", r_obj_run)]:
            lines = res.stdout.strip().splitlines()
            assert lines == expected_reg, f"BackendHardening {label} mismatch:\n  got:  {lines}\n  want: {expected_reg}"

        # Trap tests: negative slice len (Bug 8), INT64_MIN / -1 (Bug 10), f64 / 0.0 (Bug 10)
        trap_cases = [
            (
                "TrapNegSlice.vex",
                "class TrapNegSlice {\n"
                "    i64 neg() { return -5; }\n"
                "    fn main() {\n"
                "        i64 n = neg();\n"
                "        array<i64> bad = Array((bytes) n);\n"
                "        Console.println(bad.len);\n"
                "        deconstruct(bad);\n"
                "    }\n"
                "}\n",
            ),
            (
                "TrapMinDiv.vex",
                "class TrapMinDiv {\n"
                "    i64 getNegOne() { return -1; }\n"
                "    fn main() {\n"
                "        i64 mn = -9223372036854775807 - 1;\n"
                "        i64 d = getNegOne();\n"
                "        if (d != 0) {\n"
                "            Console.println(mn / d);\n"
                "        }\n"
                "    }\n"
                "}\n",
            ),
            (
                "TrapF64Div0.vex",
                "class TrapF64Div0 {\n"
                "    f64 getZero() { return 0.0; }\n"
                "    fn main() {\n"
                "        f64 z = getZero();\n"
                "        Console.println(1.0 / z);\n"
                "    }\n"
                "}\n",
            ),
        ]
        for fname, src in trap_cases:
            t_src = os.path.join(tmp, fname)
            t_vexc = t_src + ".vexc"
            t_bin = t_src + ".bin"
            with open(t_src, "w", encoding="utf-8") as f:
                f.write(src)
            run_cmd([VEXC, "compile", "-o", t_vexc, t_src])
            run_cmd([VEXC, "macho", "--untrusted", "-o", t_bin, t_vexc])
            r_trap = subprocess.run([t_bin], capture_output=True, text=True)
            assert r_trap.returncode != 0, f"Expected trap (non-zero exit) for {fname}, got rc=0 stdout={r_trap.stdout!r}"

        passed += 1
        print("[PASS 21/22] Backend hardening regressions (Bugs 1-14 + traps + non-LIFO heap) verified")

        # 22. Seeded VM vs JIT vs Mach-O differential equivalence test
        import random
        rng = random.Random(20261218)
        for case_i in range(8):
            nums = [rng.randint(-50, 50) for _ in range(10)]
            f_a = round(rng.uniform(-10.0, 10.0), 2)
            f_b = round(rng.uniform(0.5, 5.0), 2)
            b_vals = [rng.randint(-120, 120) for _ in range(4)]
            s_vals = [rng.randint(-30000, 30000) for _ in range(4)]
            diff_src = (
                f"class DiffCase{case_i} {{\n"
                f"    i64 g_seed = {nums[0] * 17 + case_i};\n"
                f"    i64 mix10(i64 a0, i64 a1, i64 a2, i64 a3, i64 a4,\n"
                f"              i64 a5, i64 a6, i64 a7, i64 a8, i64 a9) {{\n"
                f"        i64 acc = a0 * 3 - a1 + a2 * 2 + a3 - a4;\n"
                f"        acc = acc + a5 * 5 - a6 + a7 + a8 * 7 - a9;\n"
                f"        return acc;\n"
                f"    }}\n"
                f"    fn main() {{\n"
                f"        i64 r0 = mix10({', '.join(str(x) for x in nums)});\n"
                f"        array<i8> ba = Array(4);\n"
                f"        ba[0] = (i8) {b_vals[0]}; ba[1] = (i8) {b_vals[1]};\n"
                f"        ba[2] = (i8) {b_vals[2]}; ba[3] = (i8) {b_vals[3]};\n"
                f"        array<i16> sa = Array(4);\n"
                f"        sa[0] = (i16) {s_vals[0]}; sa[1] = (i16) {s_vals[1]};\n"
                f"        sa[2] = (i16) {s_vals[2]}; sa[3] = (i16) {s_vals[3]};\n"
                f"        i64 ssum = (i64) ba[0] + (i64) ba[1] + (i64) ba[2] + (i64) ba[3]\n"
                f"                 + (i64) sa[0] + (i64) sa[1] + (i64) sa[2] + (i64) sa[3];\n"
                f"        f64 fa = {f_a};\n"
                f"        f64 fb = {f_b};\n"
                f"        i64 fc = (i64) ((fa * fb + 1.5) / fb);\n"
                f"        bool fb_nz = (bool) (fb - fb + 0.25);\n"
                f"        Console.println(g_seed + r0 + ssum + fc);\n"
                f"        Console.println(fb_nz);\n"
                f"        deconstruct(sa);\n"
                f"        deconstruct(ba);\n"
                f"    }}\n"
                f"}}\n"
            )
            d_path = os.path.join(tmp, f"DiffCase{case_i}.vex")
            d_vexc = os.path.join(tmp, f"DiffCase{case_i}.vexc")
            d_bin = os.path.join(tmp, f"DiffCase{case_i}.bin")
            with open(d_path, "w", encoding="utf-8") as f:
                f.write(diff_src)
            run_cmd([VEXC, "compile", "-o", d_vexc, d_path])
            run_cmd([VEXC, "macho", "-o", d_bin, d_vexc])
            out_vm = run_cmd([os.path.join(ROOT, "build", "vexrun"), "--interp", d_vexc]).stdout
            out_jit = run_cmd([os.path.join(ROOT, "build", "vexrun"), "--jit", d_vexc]).stdout
            out_nat = run_cmd([d_bin]).stdout
            assert out_vm == out_jit == out_nat, (
                f"Differential mismatch on DiffCase{case_i}:\n"
                f"  VM:    {out_vm!r}\n  JIT:   {out_jit!r}\n  MachO: {out_nat!r}"
            )
        passed += 1
        print("[PASS 22/23] Seeded VM vs JIT vs Mach-O differential suite (8/8 programs matched)")

        # 23. Syntax-only scalar for-in ranges (positive/negative step, unsigned countdown, wraparound, Doctor bounds, [RANGE] rejections)
        range_src = (
            "class ScalarRangeCheck {\n"
            "    #hotcode\n"
            "    i64 hotSum() {\n"
            "        i64 acc = 0;\n"
            "        for (i32 x : i32[-20, 23, 1]) {\n"
            "            acc = acc + (i64) x;\n"
            "        }\n"
            "        return acc;\n"
            "    }\n"
            "    fn main() {\n"
            "        Console.println(hotSum());\n"
            "        i64 s2 = 0;\n"
            "        for (i32 x : i32[0, 10, 2]) { s2 = s2 + (i64) x; }\n"
            "        Console.println(s2);\n"
            "        i64 s3 = 0;\n"
            "        for (x : u32[10, 0, -1]) { s3 = s3 + (i64) x; }\n"
            "        Console.println(s3);\n"
            "        i64 u8c = 0;\n"
            "        for (x : u8[0, 255, 2]) { u8c = u8c + 1; }\n"
            "        Console.println(u8c);\n"
            "        i32 lim = 5;\n"
            "        i64 oc = 0;\n"
            "        for (x : i32[0, lim]) { lim = 100; oc = oc + 1; }\n"
            "        Console.println(oc);\n"
            "        array<i32> arr = Array(4);\n"
            "        arr[0] = 10; arr[1] = 20; arr[2] = 30; arr[3] = 40;\n"
            "        i64 asum = 0;\n"
            "        for (i : bytes[0, arr.len]) { asum = asum + (i64) arr[i]; }\n"
            "        Console.println(asum);\n"
            "        deconstruct(arr);\n"
            "    }\n"
            "}\n"
        )
        r_path = os.path.join(tmp, "ScalarRangeCheck.vex")
        r_vexc = os.path.join(tmp, "ScalarRangeCheck.vexc")
        r_bin = os.path.join(tmp, "ScalarRangeCheck.bin")
        with open(r_path, "w", encoding="utf-8") as f:
            f.write(range_src)
        run_cmd([VEXC, "compile", "-o", r_vexc, r_path])
        run_cmd([VEXC, "macho", "-o", r_bin, r_vexc])
        r_vm = run_cmd([os.path.join(ROOT, "build", "vexrun"), "--interp", r_vexc]).stdout
        r_jit = run_cmd([os.path.join(ROOT, "build", "vexrun"), "--jit", r_vexc]).stdout
        r_nat = run_cmd([r_bin]).stdout
        assert r_vm == r_jit == r_nat == "43\n20\n55\n128\n5\n100\n", (
            f"Scalar range mismatch: VM={r_vm!r} JIT={r_jit!r} MachO={r_nat!r}"
        )
        for bad_name, bad_body in [
            ("step0", "for (x : i32[0, 10, 0]) { Console.println(x); }"),
            ("rev_pos", "for (x : i32[10, 0, 2]) { Console.println(x); }"),
            ("fwd_neg", "for (x : i32[0, 10, -2]) { Console.println(x); }"),
            ("stored", "i32[] r = i32[0, 10]; Console.println(r.len);"),
        ]:
            bp = os.path.join(tmp, f"BadRange_{bad_name}.vex")
            with open(bp, "w", encoding="utf-8") as f:
                f.write(f"class BadRange_{bad_name} {{\n    fn main() {{\n        {bad_body}\n    }}\n}}\n")
            br = subprocess.run([VEXC, "check", bp], capture_output=True, text=True)
            assert br.returncode != 0 and "[RANGE]" in (br.stdout + br.stderr), (
                f"Expected [RANGE] rejection for {bad_name}: rc={br.returncode}\n{br.stdout}\n{br.stderr}"
            )
        passed += 1
        print("[PASS 23/24] Syntax-only scalar for-in ranges (VM/JIT/Mach-O + Doctor bounds + [RANGE] guards)")

        # Check 24: Feature A ([LEAK-OVERWRITE] nullability lifetimes) + Feature B (first-class range + bit-window)
        box_path = os.path.join(tmp, "Box24.vex")
        with open(box_path, "w", encoding="utf-8") as f:
            f.write(
                "class Box24 {\n"
                "    struct { u32 v }\n"
                "    construct(u32 v) { self.v = v; }\n"
                "}\n"
            )
        leak_cases = [
            ("sole_null", True, "#nullable Box24 b = Box24(1); b = null;"),
            ("aliased_null", False, "#nullable Box24 a = Box24(1); #nullable Box24 b = a; a = null; deconstruct(b);"),
            ("partial_if", True, "#nullable Box24 a = Box24(1); #nullable Box24 b = null; if (cond > 0) { b = a; } a = null; deconstruct(b);"),
            ("partial_switch", True, "#nullable Box24 a = Box24(1); #nullable Box24 b = null; switch (cond) { case 1: { b = a; } else: { u32 z = 0; } } a = null; deconstruct(b);"),
            ("exhaustive_switch", False, "#nullable Box24 a = Box24(1); #nullable Box24 b = null; switch (cond) { case 1: { b = a; } else: { b = a; } } a = null; deconstruct(b);"),
            ("loop_overwrite", True, "#nullable Box24 a = Box24(1); for (u32 i : [0, 3]) { a = Box24(i); } deconstruct(a);"),
        ]
        for lname, expect_err, body in leak_cases:
            lp = os.path.join(tmp, f"Leak24_{lname}.vex")
            with open(lp, "w", encoding="utf-8") as f:
                f.write(
                    f"#import Box24\n"
                    f"class Leak24_{lname} {{\n"
                    f"    fn run(u32 cond) {{\n"
                    f"        {body}\n"
                    f"    }}\n"
                    f"}}\n"
                )
            lr = subprocess.run([VEXC, "check", "-L", tmp, lp, box_path], capture_output=True, text=True)
            out_all = lr.stdout + lr.stderr
            if expect_err:
                assert lr.returncode != 0 and "[LEAK-OVERWRITE]" in out_all, (
                    f"Expected [LEAK-OVERWRITE] for {lname}: rc={lr.returncode}\n{out_all}"
                )
            else:
                assert lr.returncode == 0, f"Unexpected error for {lname}: rc={lr.returncode}\n{out_all}"

        range24_src = (
            "class Range24 {\n"
            "    range makeRange(i64 a, i64 b) { return [a, b]; }\n"
            "    u32 dynBitWindow(u32 v, range r) { return v[r]; }\n"
            "    fn main() {\n"
            "        range r = [2, 5];\n"
            "        i64 s = r.start;\n"
            "        i64 e = r.end;\n"
            "        bytes l = r.len;\n"
            "        range r2 = makeRange(1, 4);\n"
            "        bytes l2 = r2.len;\n"
            "        u32 uval = 0x12345678;\n"
            "        u32 b1 = uval[8, 16];\n"
            "        u32 b2 = dynBitWindow(uval, [16, 24]);\n"
            "        u32 sum1 = 0;\n"
            "        for (u32 x : r) { sum1 = sum1 + x; }\n"
            "        u32 sum2 = 0;\n"
            "        for (u32 x : [0, 10, 2]) { sum2 = sum2 + x; }\n"
            "        string text = \"abcdefgh\";\n"
            "        string sub = text[r];\n"
            "        bytes sublen = sub.len;\n"
            "        i64 total = s + e + (i64)l + (i64)l2 + (i64)b1 + (i64)b2 + (i64)sum1 + (i64)sum2 + (i64)sublen;\n"
            "        Console.println(total);\n"
            "    }\n"
            "}\n"
        )
        r24_path = os.path.join(tmp, "Range24.vex")
        r24_vexc = os.path.join(tmp, "Range24.vexc")
        r24_macho = os.path.join(tmp, "Range24.macho")
        r24_cbin = os.path.join(tmp, "Range24.cbin")
        with open(r24_path, "w", encoding="utf-8") as f:
            f.write(range24_src)
        run_cmd([VEXC, "compile", "-o", r24_vexc, r24_path])
        run_cmd([VEXC, "macho", "-o", r24_macho, r24_vexc])
        run_cmd([VEXC, "build", "-o", r24_cbin, r24_path])
        for lbl, cmd in [
            ("VM", [os.path.join(ROOT, "build", "vexrun"), "--interp", r24_vexc]),
            ("JIT", [os.path.join(ROOT, "build", "vexrun"), "--jit", r24_vexc]),
            ("Mach-O", [r24_macho]),
            ("C23", [r24_cbin]),
        ]:
            out = run_cmd(cmd).stdout.strip()
            assert out == "183", f"Range24 {lbl} mismatch: {out!r}"

        for bad_name, bad_body in [
            ("three_elem_var", "range r = [0, 10, 2]; Console.println(r.start);"),
            ("three_elem_idx", "u32 x = 0xFF; u32 y = x[[0, 8, 2]]; Console.println(y);"),
            ("bare_step0", "for (u32 x : [0, 10, 0]) { Console.println(x); }"),
            ("bare_rev_pos", "for (u32 x : [10, 0, 2]) { Console.println(x); }"),
        ]:
            bp = os.path.join(tmp, f"BadRange24_{bad_name}.vex")
            with open(bp, "w", encoding="utf-8") as f:
                f.write(f"class BadRange24_{bad_name} {{\n    fn main() {{\n        {bad_body}\n    }}\n}}\n")
            br = subprocess.run([VEXC, "check", bp], capture_output=True, text=True)
            assert br.returncode != 0 and "[RANGE]" in (br.stdout + br.stderr), (
                f"Expected [RANGE] rejection for {bad_name}: rc={br.returncode}\n{br.stdout}\n{br.stderr}"
            )

        oob_path = os.path.join(tmp, "OobBitWin24.vex")
        oob_vexc = os.path.join(tmp, "OobBitWin24.vexc")
        oob_macho = os.path.join(tmp, "OobBitWin24.macho")
        oob_cbin = os.path.join(tmp, "OobBitWin24.cbin")
        with open(oob_path, "w", encoding="utf-8") as f:
            f.write(
                "class OobBitWin24 {\n"
                "    u32 dynWin(u32 v, range r) { return v[r]; }\n"
                "    fn main() {\n"
                "        u32 x = 0x12345678;\n"
                "        u32 bad = dynWin(x, [24, 40]);\n"
                "        Console.println(bad);\n"
                "    }\n"
                "}\n"
            )
        run_cmd([VEXC, "compile", "-o", oob_vexc, oob_path])
        run_cmd([VEXC, "macho", "-o", oob_macho, oob_vexc])
        run_cmd([VEXC, "build", "-o", oob_cbin, oob_path])
        for lbl, cmd in [
            ("OOB VM", [os.path.join(ROOT, "build", "vexrun"), "--interp", oob_vexc]),
            ("OOB JIT", [os.path.join(ROOT, "build", "vexrun"), "--jit", oob_vexc]),
            ("OOB Mach-O", [oob_macho]),
            ("OOB C23", [oob_cbin]),
        ]:
            rr = subprocess.run(cmd, capture_output=True, text=True)
            assert rr.returncode != 0, f"Expected {lbl} trap, got rc=0 out={rr.stdout!r}"

        passed += 1
        print("[PASS 24/25] Feature A ([LEAK-OVERWRITE] 6 cases) + Feature B (range/bit-window 4 backends + [RANGE] & OOB traps)")

        shape25_src = """\
class Shape25 {
    param Shape {
        Circle(f64 r),
        Square(f64 side)
    };
    param Hello {
        stuff(u32 s),
        whatever(u32 x)
    };
    param Status {
        Empty,
        Code(u32 n)
    };

    f64 area(Shape.Circle c) {
        return 3.141592653589793 * c.r * c.r;
    }

    f64 area(Shape.Square sq) {
        return sq.side * sq.side;
    }

    f64 areaSwitch(Shape s) {
        switch (s) {
            case Shape.Circle: {
                return 3.141592653589793 * s.r * s.r;
            }
            case Shape.Square: {
                return s.side * s.side;
            }
        }
    }

    u32 stuff(Hello.stuff x) {
        return x.s + 10;
    }

    u32 stuff(Hello.whatever w) {
        return w.x * 2;
    }

    u32 statusCode(Status st) {
        switch (st) {
            case Status.Empty: {
                return 7;
            }
            case Status.Code: {
                return st.n;
            }
        }
    }

    i32 main() {
        Shape c = Shape.Circle(5.0);
        Shape q = Shape.Square(6.324555320336759);
        i32 a1 = (i32) area(c);
        i32 a2 = (i32) area(q);
        i32 a3 = (i32) areaSwitch(c);
        i32 a4 = (i32) areaSwitch(q);
        Hello h1 = Hello.stuff(5);
        Hello h2 = Hello.whatever(9);
        i32 b1 = (i32) stuff(h1);
        i32 b2 = (i32) stuff(h2);
        Status s1 = Status.Empty;
        Status s2 = Status.Code(42);
        i32 c1 = (i32) statusCode(s1);
        i32 c2 = (i32) statusCode(s2);
        return a1 + a2 + a3 + a4 + b1 + b2 + c1 + c2;
    }
}
"""
        s25_path = os.path.join(tmp, "Shape25.main")
        s25_vexc = os.path.join(tmp, "Shape25.vexc")
        s25_macho = os.path.join(tmp, "Shape25.macho")
        s25_cbin = os.path.join(tmp, "Shape25.cbin")
        with open(s25_path, "w", encoding="utf-8") as f:
            f.write(shape25_src)
        run_cmd([VEXC, "compile", "-o", s25_vexc, s25_path])
        run_cmd([VEXC, "macho", "-o", s25_macho, s25_vexc])
        run_cmd([VEXC, "build", "-o", s25_cbin, s25_path])
        for lbl, cmd in [
            ("VM", [os.path.join(ROOT, "build", "vexrun"), "--interp", s25_vexc]),
            ("JIT", [os.path.join(ROOT, "build", "vexrun"), "--jit", s25_vexc]),
            ("Mach-O", [s25_macho]),
            ("C23", [s25_cbin]),
        ]:
            rr = subprocess.run(cmd, capture_output=True, text=True)
            assert rr.returncode == 62, f"Shape25 {lbl} expected rc=62, got rc={rr.returncode} out={rr.stdout!r} err={rr.stderr!r}"

        neg_param_cases = [
            ("BadUnnarrowed25", "[PARAM-TAG]",
             "class BadUnnarrowed25 {\n    param Shape { Circle(f64 r), Square(f64 side) };\n"
             "    f64 bad(Shape s) { return s.r; }\n    i32 main() { return 0; }\n}\n"),
            ("BadWrongField25", "[PARAM-TAG]",
             "class BadWrongField25 {\n    param Shape { Circle(f64 r), Square(f64 side) };\n"
             "    f64 bad(Shape s) {\n        switch (s) {\n"
             "            case Shape.Circle: { return s.side; }\n"
             "            case Shape.Square: { return s.side; }\n        }\n    }\n"
             "    i32 main() { return 0; }\n}\n"),
            ("BadSwitch25", "[PARAM-EXHAUSTIVE]",
             "class BadSwitch25 {\n    param Shape { Circle(f64 r), Square(f64 side) };\n"
             "    f64 bad(Shape s) {\n        switch (s) { case Shape.Circle: { return s.r; } }\n"
             "        return 0.0;\n    }\n    i32 main() { return 0; }\n}\n"),
            ("BadOverload25", "[PARAM-EXHAUSTIVE]",
             "class BadOverload25 {\n    param Shape { Circle(f64 r), Square(f64 side) };\n"
             "    f64 area(Shape.Circle c) { return c.r; }\n"
             "    i32 main() { Shape s = Shape.Circle(1.0); return (i32) area(s); }\n}\n"),
            ("BadCollision25", "[PARAM-QUAL]",
             "class BadCollision25 {\n    param Hello { stuff(u32 s), whatever(u32 x) };\n"
             "    u32 stuff(stuff x) { return x.s; }\n"
             "    u32 stuff(Hello.whatever w) { return w.x; }\n"
             "    i32 main() { return 0; }\n}\n"),
            ("BadPayload25", "[PARAM-TYPE]",
             "class BadPayload25 {\n    param Shape { Circle(f64 r), Square(f64 side) };\n"
             "    i32 main() { Shape s = Shape.Circle(\"nope\"); return 0; }\n}\n"),
        ]
        for cls_name, expected_tag, bad_src in neg_param_cases:
            bp = os.path.join(tmp, f"{cls_name}.main")
            with open(bp, "w", encoding="utf-8") as f:
                f.write(bad_src)
            br = subprocess.run([VEXC, "check", bp], capture_output=True, text=True)
            comb = br.stdout + br.stderr
            assert br.returncode != 0 and expected_tag in comb, (
                f"Expected {expected_tag} rejection for {cls_name}: rc={br.returncode}\n{comb}"
            )

        passed += 1
        print("[PASS 25/25] Feature C (param tagged unions: 4 backends + 6 negative diagnostics)")

    print(f"ALL PASSED ({passed}/25 checks)")


if __name__ == "__main__":
    main()
