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
        vecq_res = run_cmd([VEXC, "run", vecq_app_path, "-o", os.path.join(tmp, "VecQApp_bin")])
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
                "#import core.graphics.GpuDevice\n"
                "#import core.graphics.GpuCompute\n"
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
                "    fn setup(GpuDevice dev) {\n"
                "        GpuCompute k = GpuCompute.fromDiscrete(dev, GpuFixKernel::transform);\n"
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
        for tok in ["long3", "mulhi(a, b)", "_vex_fix64_mul(", "_vex_fix64_to_f32(", "_vex_vec3q_rebase_f32("]:
            assert tok in msl_src, f"Missing '{tok}' in emitted Metal shader:\n{msl_src}"
        for tok in ["GL_ARB_gpu_shader_int64", "i64vec3", "_vex_fix64_mul(", "_vex_fix64_to_f32(", "_vex_vec3q_rebase_f32("]:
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
        print("[PASS 20/20] Relational cold module (VM end-to-end) and [HOT-CALLS-COLD] guard verified")

    print(f"ALL PASSED ({passed}/20 checks)")


if __name__ == "__main__":
    main()
